#include "klina/daemon/DaemonService.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/protocol/TaskProtocol.h"

namespace klina::daemon
{

namespace
{

client::ClientEvent MakeEvent(const domain::AgentTask& task,
                              client::ClientEventKind kind, std::string text)
{
    client::ClientEvent event;
    event.event_id = domain::EventId(common::Uuid::Generate());
    event.kind = kind;
    event.turn_id = task.turn_id;
    event.task_id = task.task_id;
    event.text = std::move(text);
    event.occurred_at = task.updated_at;
    return event;
}

bool IsTerminalClientEvent(const client::ClientEvent& event)
{
    return event.kind == client::ClientEventKind::TurnCompleted
        || event.kind == client::ClientEventKind::TurnFailed
        || event.kind == client::ClientEventKind::TurnCancelled;
}

bool IsTerminalTaskEvent(const domain::TaskEvent& event)
{
    return event.kind == domain::TaskEventKind::Completed
        || event.kind == domain::TaskEventKind::Failed
        || event.kind == domain::TaskEventKind::Cancelled;
}

// A terminal task whose events never reached the store still owes the client
// a terminal event. The reply text is the runtime's final answer, not a
// second execution attempt.
std::vector<client::ClientEvent> TerminalEventsFor(
    const domain::AgentTask& task)
{
    switch (task.status)
    {
    case domain::TaskStatus::Completed:
        return {MakeEvent(task, client::ClientEventKind::TurnReply,
                          task.reply),
                MakeEvent(task, client::ClientEventKind::TurnCompleted,
                          "")};
    case domain::TaskStatus::Cancelled:
        return {MakeEvent(task, client::ClientEventKind::TurnCancelled,
                          task.reply.empty() ? "已取消。" : task.reply)};
    case domain::TaskStatus::Failed:
    case domain::TaskStatus::RecoveryRequired:
        return {MakeEvent(
            task, client::ClientEventKind::TurnFailed,
            task.error.message.empty() ? task.reply : task.error.message)};
    case domain::TaskStatus::Queued:
    case domain::TaskStatus::Planning:
    case domain::TaskStatus::Running:
    case domain::TaskStatus::WaitingForConfirmation:
        return {};
    }
    return {};
}

domain::ExecutionError WorkerFailure(const std::string& message)
{
    domain::ExecutionError failure;
    failure.kind = domain::ExecutionErrorKind::Internal;
    failure.code = common::ErrorCode::Internal;
    failure.message = message;
    failure.retryable = false;
    return failure;
}

} // namespace

DaemonService::DaemonService(Dependencies dependencies)
    : m_Runtime(dependencies.runtime)
    , m_Store(dependencies.store)
    , m_Principal(std::move(dependencies.principal))
    , m_MaxQueuedEvents(dependencies.max_queued_events)
    , m_TurnRecorder(std::move(dependencies.turn_recorder))
    , m_CancelRemote(std::move(dependencies.cancel_remote))
    , m_WorkerCount(dependencies.worker_count)
    , m_MaxQueuedTurns(dependencies.max_queued_turns)
    , m_ShutdownGrace(dependencies.shutdown_grace)
    , m_StreamHub(std::move(dependencies.stream_hub))
    , m_SessionRenamer(std::move(dependencies.session_renamer))
{
}

common::Result<void> DaemonService::RenameSession(
    const std::string& session_id, const std::string& title)
{
    if (!m_SessionRenamer)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "session rename is not configured on this daemon"));
    }
    common::Uuid uuid;
    if (!common::Uuid::TryParse(session_id, uuid))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "session id is malformed"));
    }
    if (title.empty() || title.size() > 120)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "session title must be 1..120 UTF-8 bytes"));
    }
    return m_SessionRenamer(domain::SessionId(uuid), title);
}

DaemonService::~DaemonService()
{
    bool stopped = false;
    try
    {
        stopped = Stop();
    }
    catch (...)
    {
    }
    if (!stopped)
    {
        // A worker is still blocked in a tool or model call. The composition
        // root is expected to hard-exit with its watchdog; detaching here only
        // avoids std::terminate when a caller ignores the Stop() result.
        for (std::thread& worker : m_Workers)
        {
            if (worker.joinable())
            {
                worker.detach();
            }
        }
    }
}

common::Result<void> DaemonService::Start()
{
    std::vector<std::thread> created;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Started)
        {
            return common::Result<void>::Ok();
        }
        if (m_Stopping)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Unavailable, "daemon is stopping"));
        }
        if (m_WorkerCount > 8)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "worker_count must be between 0 and 8"));
        }
        if (m_WorkerCount == 0)
        {
            m_Started = true;
            return common::Result<void>::Ok();
        }
    }

    for (std::size_t index = 0; index < m_WorkerCount; ++index)
    {
        try
        {
            created.emplace_back([this] { WorkerLoop(); });
        }
        catch (...)
        {
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Stopping = true;
            }
            m_WorkReady.notify_all();
            for (std::thread& worker : created)
            {
                if (worker.joinable())
                {
                    worker.join();
                }
            }
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Internal,
                "cannot start daemon worker threads"));
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Workers = std::move(created);
        m_Started = true;
    }
    return common::Result<void>::Ok();
}

bool DaemonService::Stop()
{
    return Stop(m_ShutdownGrace);
}

bool DaemonService::Stop(std::chrono::milliseconds grace)
{
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Stopping = true;
    }
    m_WorkReady.notify_all();
    if (m_WorkerCount == 0)
    {
        return true;
    }

    // Queued jobs stay persisted as Queued; only tasks a worker already
    // claimed are asked to cancel. Cancel() is cooperative for running work.
    std::vector<domain::TaskId> active;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        active.assign(m_Active.begin(), m_Active.end());
    }
    for (const domain::TaskId& task_id : active)
    {
        try
        {
            m_Runtime.Cancel(task_id);
        }
        catch (...)
        {
        }
    }

    {
        std::unique_lock<std::mutex> lock(m_Mutex);
        const bool idle = m_WorkReady.wait_for(
            lock, grace, [this] { return m_Active.empty(); });
        if (!idle)
        {
            return false;
        }
    }

    for (std::thread& worker : m_Workers)
    {
        if (worker.joinable())
        {
            worker.join();
        }
    }
    m_Workers.clear();
    return true;
}

void DaemonService::SetError(common::ErrorCode code, std::string message)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_LastError = client::ClientError{code, std::move(message)};
}

void DaemonService::EnqueueLocked(
    std::vector<client::ClientEvent> events)
{
    if (events.empty())
    {
        return;
    }
    if (m_MaxQueuedEvents == 0)
    {
        m_LastError = client::ClientError{
            common::ErrorCode::Unavailable, "client event queue is disabled"};
        return;
    }

    bool dropped = false;
    bool dropped_terminal = false;
    const auto evict = [this]() -> bool {
        // Prefer the oldest non-terminal event; a terminal event is only
        // dropped when the queue holds nothing else.
        for (auto it = m_Events.begin(); it != m_Events.end(); ++it)
        {
            if (!IsTerminalClientEvent(*it))
            {
                m_Events.erase(it);
                return false;
            }
        }
        if (!m_Events.empty())
        {
            m_Events.pop_front();
            return true;
        }
        return false;
    };

    for (client::ClientEvent& event : events)
    {
        while (m_Events.size() >= m_MaxQueuedEvents)
        {
            if (evict())
            {
                dropped_terminal = true;
            }
            dropped = true;
        }
        m_Events.push_back(std::move(event));
    }
    if (dropped)
    {
        m_LastError = client::ClientError{
            common::ErrorCode::Unavailable,
            dropped_terminal
                ? "client event queue overflowed; a terminal event was dropped"
                : "client event queue overflowed; oldest non-terminal events "
                  "were dropped"};
    }
}

void DaemonService::Enqueue(std::vector<client::ClientEvent> events)
{
    if (events.empty())
    {
        return;
    }
    std::lock_guard<std::mutex> lock(m_Mutex);
    EnqueueLocked(std::move(events));
}

void DaemonService::DrainTask(const domain::TaskId& task_id)
{
    std::lock_guard<std::mutex> drain(m_DrainMutex);
    const std::optional<domain::AgentTask> task = m_Runtime.Get(task_id);
    if (!task.has_value())
    {
        return;
    }

    std::uint64_t cursor = 0;
    bool already_terminal = false;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Cursors.find(task_id);
        if (it != m_Cursors.end())
        {
            cursor = it->second;
        }
        already_terminal = m_TerminalEnqueued.count(task_id) != 0;
    }

    std::uint64_t max_seen = cursor;
    bool terminal_mapped = false;
    std::vector<client::ClientEvent> mapped;
    for (const domain::TaskEvent& event : m_Store.ListEvents(task_id))
    {
        if (IsTerminalTaskEvent(event))
        {
            terminal_mapped = true;
        }
        if (event.sequence <= cursor)
        {
            continue;
        }
        max_seen = std::max(max_seen, event.sequence);
        for (client::ClientEvent& converted :
             protocol::ToClientEvents(*task, event))
        {
            mapped.push_back(std::move(converted));
        }
    }

    // A terminal task without a durable terminal event owes the client one.
    // This also covers a SaveTask failure after earlier events were stored.
    bool synthesized = false;
    if (domain::IsTerminalTaskStatus(task->status) && !terminal_mapped
        && !already_terminal)
    {
        for (client::ClientEvent& terminal : TerminalEventsFor(*task))
        {
            mapped.push_back(std::move(terminal));
        }
        synthesized = true;
    }

    Enqueue(std::move(mapped));
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (max_seen > cursor)
        {
            m_Cursors[task_id] = max_seen;
        }
        if (terminal_mapped || synthesized)
        {
            m_TerminalEnqueued.insert(task_id);
        }
    }
}

void DaemonService::RecordOnce(const domain::AgentTask& task)
{
    if (!domain::IsTerminalTaskStatus(task.status))
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Recorded.insert(task.task_id).second)
        {
            return;
        }
    }
    if (!m_TurnRecorder)
    {
        return;
    }
    // Conversation persistence is best effort; it never affects the task
    // outcome and must not throw into the daemon.
    std::lock_guard<std::mutex> record(m_RecordMutex);
    try
    {
        m_TurnRecorder(task);
    }
    catch (...)
    {
    }
}

void DaemonService::ReleaseReservedSlot()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_ReservedSlots > 0)
    {
        --m_ReservedSlots;
    }
}

bool DaemonService::IsKnownSubmission(
    const client::SubmitTurnRequest& request)
{
    if (!request.task_id.has_value() || !request.turn_id.has_value())
    {
        return false;
    }
    const std::optional<domain::AgentTask> existing =
        m_Runtime.Get(*request.task_id);
    return existing.has_value()
        && existing->session_id == request.session_id
        && existing->turn_id == *request.turn_id
        && existing->correlation_id == request.correlation_id
        && existing->request_text == request.utterance;
}

common::Result<client::TurnHandle> DaemonService::AdmissionFailed(
    const agents::AdmitResult& admitted)
{
    std::vector<client::ClientEvent> events;
    events.push_back(
        MakeEvent(admitted.task, client::ClientEventKind::TurnAccepted, ""));
    for (client::ClientEvent& terminal : TerminalEventsFor(admitted.task))
    {
        events.push_back(std::move(terminal));
    }
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_TerminalEnqueued.insert(admitted.task.task_id);
        EnqueueLocked(std::move(events));
    }
    RecordOnce(admitted.task);
    return common::Result<client::TurnHandle>::Ok(
        client::TurnHandle{admitted.task.turn_id, admitted.task.task_id});
}

void DaemonService::RequeueOrphan(const domain::TaskId& task_id)
{
    const std::optional<domain::AgentTask> task = m_Runtime.Get(task_id);
    if (!task.has_value() || task->status != domain::TaskStatus::Queued)
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Stopping || !m_Started || m_WorkerCount == 0)
        {
            return;
        }
        if (m_Active.count(task_id) != 0)
        {
            return;
        }
        for (const Job& job : m_Jobs)
        {
            if (job.task_id == task_id)
            {
                return;
            }
        }
        m_Jobs.push_back(Job{task_id, m_Principal});
    }
    m_WorkReady.notify_one();
}

void DaemonService::WorkerLoop()
{
    for (;;)
    {
        Job job;
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            m_WorkReady.wait(lock, [this] {
                return m_Stopping || !m_Jobs.empty();
            });
            if (m_Stopping)
            {
                return;
            }
            job = std::move(m_Jobs.front());
            m_Jobs.pop_front();
            m_Active.insert(job.task_id);
        }

        try
        {
            const domain::AgentTask result =
                m_Runtime.Run(job.task_id, job.principal);
            DrainTask(job.task_id);
            RecordOnce(result);
        }
        catch (const std::exception& error)
        {
            try
            {
                const domain::AgentTask failed = m_Runtime.FailOnce(
                    job.task_id,
                    WorkerFailure(std::string("worker failed: ")
                                  + error.what()));
                DrainTask(job.task_id);
                RecordOnce(failed);
            }
            catch (...)
            {
            }
        }
        catch (...)
        {
            try
            {
                const domain::AgentTask failed = m_Runtime.FailOnce(
                    job.task_id,
                    WorkerFailure("worker failed with an unknown exception"));
                DrainTask(job.task_id);
                RecordOnce(failed);
            }
            catch (...)
            {
            }
        }

        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Active.erase(job.task_id);
        }
        m_WorkReady.notify_all();
    }
}

common::Result<client::TurnHandle> DaemonService::SubmitTurn(
    const client::SubmitTurnRequest& request)
{
    if (!m_Principal.IsValid())
    {
        SetError(common::ErrorCode::PermissionDenied,
                 "daemon has no authenticated principal");
        return common::Result<client::TurnHandle>::Err(common::MakeError(
            common::ErrorCode::PermissionDenied,
            "daemon has no authenticated principal"));
    }
    if (request.session_id.IsNil() || request.correlation_id.IsNil())
    {
        SetError(common::ErrorCode::InvalidArgument,
                 "turn requires session and correlation ids");
        return common::Result<client::TurnHandle>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "turn requires session and correlation ids"));
    }
    if (request.utterance.empty())
    {
        SetError(common::ErrorCode::InvalidArgument,
                 "turn requires a non-empty utterance");
        return common::Result<client::TurnHandle>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "turn requires a non-empty utterance"));
    }
    if (request.turn_id.has_value() != request.task_id.has_value()
        || (request.turn_id.has_value() && request.turn_id->IsNil())
        || (request.task_id.has_value() && request.task_id->IsNil()))
    {
        SetError(common::ErrorCode::InvalidArgument,
                 "caller-supplied turn and task ids must both be valid");
        return common::Result<client::TurnHandle>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "caller-supplied turn and task ids must both be valid"));
    }

    const bool async = m_WorkerCount != 0;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_RecoveryDone)
        {
            m_LastError = client::ClientError{
                common::ErrorCode::Unavailable,
                "daemon startup recovery has not completed"};
            return common::Result<client::TurnHandle>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "daemon startup recovery has not completed"));
        }
        if (m_Stopping)
        {
            m_LastError = client::ClientError{
                common::ErrorCode::Unavailable, "daemon is stopping"};
            return common::Result<client::TurnHandle>::Err(common::MakeError(
                common::ErrorCode::Unavailable, "daemon is stopping"));
        }
        if (async && !m_Started)
        {
            m_LastError = client::ClientError{
                common::ErrorCode::Unavailable,
                "daemon workers are not running"};
            return common::Result<client::TurnHandle>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "daemon workers are not running"));
        }
    }

    domain::AgentTask task;
    task.task_id = request.task_id.has_value()
        ? *request.task_id
        : domain::TaskId(common::Uuid::Generate());
    task.turn_id = request.turn_id.has_value()
        ? *request.turn_id
        : domain::TurnId(common::Uuid::Generate());
    task.session_id = request.session_id;
    task.correlation_id = request.correlation_id;
    task.request_text = request.utterance;
    task.created_at = common::Now();
    task.updated_at = task.created_at;

    // A retry of an already admitted submission must not be refused because
    // the queue happens to be full; Admit still makes the final decision.
    const bool known_retry = IsKnownSubmission(request);
    bool reserved = false;
    if (async && !known_retry)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Jobs.size() + m_ReservedSlots >= m_MaxQueuedTurns)
        {
            m_LastError = client::ClientError{
                common::ErrorCode::Unavailable, "turn queue is full"};
            return common::Result<client::TurnHandle>::Err(common::MakeError(
                common::ErrorCode::Unavailable, "turn queue is full"));
        }
        ++m_ReservedSlots;
        reserved = true;
    }

    agents::AdmitResult admitted =
        m_Runtime.Admit(std::move(task), m_Principal);
    if (!admitted.admitted)
    {
        if (reserved)
        {
            ReleaseReservedSlot();
        }
        const common::ErrorCode code = admitted.error.code;
        if (code == common::ErrorCode::Conflict
            || code == common::ErrorCode::InvalidArgument
            || code == common::ErrorCode::PermissionDenied)
        {
            SetError(code, admitted.error.message);
            return common::Result<client::TurnHandle>::Err(admitted.error);
        }
        return AdmissionFailed(admitted);
    }

    const client::TurnHandle handle{admitted.task.turn_id,
                                    admitted.task.task_id};
    if (!admitted.created)
    {
        // Idempotent retry: do not set a new cursor or re-deliver Accepted.
        if (reserved)
        {
            ReleaseReservedSlot();
        }
        if (async)
        {
            RequeueOrphan(admitted.task.task_id);
        }
        DrainTask(admitted.task.task_id);
        if (domain::IsTerminalTaskStatus(admitted.task.status))
        {
            RecordOnce(admitted.task);
        }
        else
        {
            const std::optional<domain::AgentTask> current =
                m_Runtime.Get(admitted.task.task_id);
            if (current.has_value())
            {
                RecordOnce(*current);
            }
        }
        return common::Result<client::TurnHandle>::Ok(handle);
    }

    if (!async)
    {
        // Compatibility mode: admit, announce, then run inline. Callers that
        // relied on SubmitTurn returning after the terminal state keep working.
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Cursors[admitted.task.task_id] = admitted.accepted.sequence;
            EnqueueLocked(
                protocol::ToClientEvents(admitted.task, admitted.accepted));
        }
        domain::AgentTask finished = admitted.task;
        try
        {
            finished =
                m_Runtime.Run(admitted.task.task_id, m_Principal);
        }
        catch (const std::exception& error)
        {
            finished = m_Runtime.FailOnce(
                admitted.task.task_id,
                WorkerFailure(std::string("turn failed: ") + error.what()));
        }
        catch (...)
        {
            finished = m_Runtime.FailOnce(
                admitted.task.task_id,
                WorkerFailure("turn failed with an unknown exception"));
        }
        DrainTask(admitted.task.task_id);
        RecordOnce(finished);
        return common::Result<client::TurnHandle>::Ok(handle);
    }

    // Async: set the cursor, announce Accepted and enqueue the job in one
    // critical section. A worker cannot pop the job before the cursor exists,
    // so DrainTask never repeats the accepted event.
    try
    {
        std::vector<client::ClientEvent> accepted_events =
            protocol::ToClientEvents(admitted.task, admitted.accepted);
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            EnqueueLocked(std::move(accepted_events));
            m_Jobs.push_back(Job{admitted.task.task_id, m_Principal});
            m_Cursors[admitted.task.task_id] = admitted.accepted.sequence;
            if (m_ReservedSlots > 0)
            {
                --m_ReservedSlots;
            }
            reserved = false;
        }
        m_WorkReady.notify_one();
    }
    catch (...)
    {
        // Never leave a durable Queued task with no job: write a failure
        // terminal (or fall back to the next startup's recovery).
        if (reserved)
        {
            ReleaseReservedSlot();
        }
        domain::AgentTask failed = admitted.task;
        try
        {
            failed = m_Runtime.FailOnce(
                admitted.task.task_id,
                WorkerFailure("turn could not be queued"));
        }
        catch (...)
        {
            failed.status = domain::TaskStatus::Failed;
            failed.error =
                WorkerFailure("turn could not be queued");
        }
        DrainTask(admitted.task.task_id);
        RecordOnce(failed);
    }

    return common::Result<client::TurnHandle>::Ok(handle);
}

common::Result<void> DaemonService::CancelTask(domain::TaskId task_id)
{
    if (task_id.IsNil())
    {
        SetError(common::ErrorCode::InvalidArgument, "task id is required");
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "task id is required"));
    }
    const std::optional<domain::AgentTask> before_cancel =
        m_Runtime.Get(task_id);
    const bool claimed = before_cancel.has_value()
        && (before_cancel->status == domain::TaskStatus::Planning
            || before_cancel->status == domain::TaskStatus::Running);
    const common::Result<void> cancelled = m_Runtime.Cancel(task_id);
    if (!cancelled.ok())
    {
        SetError(cancelled.GetError().code, cancelled.GetError().message);
        return cancelled;
    }
    // The local flag is set first: a cooperative turn observes it before its
    // next tool call. A claimed turn may also own a child process group in the
    // executor, so ask there too. The hook is bounded (3 s).
    bool remote_confirmed = true;
    if (claimed && m_CancelRemote)
    {
        try
        {
            remote_confirmed =
                m_CancelRemote(*before_cancel, "user cancelled");
        }
        catch (...)
        {
            remote_confirmed = false;
        }
    }
    if (claimed && !remote_confirmed)
    {
        // The process group could not be confirmed stopped. Do not report a
        // clean cancellation: claim the terminal write as RecoveryRequired so
        // an unconfirmed process can never look successfully reclaimed while
        // still running. The per-task cancel flag stays set, so a late worker
        // cannot append running events after this terminal state.
        domain::ExecutionError error;
        error.kind = domain::ExecutionErrorKind::Cancelled;
        error.code = common::ErrorCode::RecoveryRequired;
        error.message =
            "cancellation was requested but the agent process could not be "
            "confirmed stopped";
        error.retryable = false;
        m_Runtime.FinishOnce(
            *before_cancel, domain::TaskStatus::RecoveryRequired,
            "取消请求已发出，但无法确认 Agent 进程已停止。", error,
            protocol::ErrorPayload(error));
        SetError(common::ErrorCode::RecoveryRequired, error.message);
    }
    // A queued task is cancelled immediately; drop its job so no worker waits
    // on it. A worker that already popped it will observe the cancel flag in
    // Run and never execute it.
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Jobs.erase(
            std::remove_if(m_Jobs.begin(), m_Jobs.end(),
                           [&task_id](const Job& job) {
                               return job.task_id == task_id;
                           }),
            m_Jobs.end());
    }
    DrainTask(task_id);
    const std::optional<domain::AgentTask> task = m_Runtime.Get(task_id);
    if (task.has_value()
        && domain::IsTerminalTaskStatus(task->status))
    {
        RecordOnce(*task);
    }
    return common::Result<void>::Ok();
}

void DaemonService::PollEvents(const client::EventBatchSink& sink,
                               std::size_t max_events) const
{
    if (!sink)
    {
        return;
    }
    std::vector<client::ClientEvent> batch;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        while (!m_Events.empty() && batch.size() < max_events)
        {
            batch.push_back(std::move(m_Events.front()));
            m_Events.pop_front();
        }
    }
    for (const client::ClientEvent& event : batch)
    {
        sink(event);
    }
}

void DaemonService::PollStreamEvents(const client::StreamEventSink& sink,
                                     const std::string& turn_id,
                                     std::size_t max_events) const
{
    if (!sink || m_StreamHub == nullptr)
    {
        return;
    }
    std::vector<client::ClientStreamEvent> batch =
        m_StreamHub->Poll(turn_id, max_events);
    for (const client::ClientStreamEvent& event : batch)
    {
        try
        {
            sink(event);
        }
        catch (...)
        {
            // A consumer must not break the stream plane.
        }
    }
}

std::optional<client::TaskSnapshot> DaemonService::GetTaskSnapshot(
    domain::TaskId task_id) const
{
    const std::optional<domain::AgentTask> task = m_Runtime.Get(task_id);
    if (!task.has_value())
    {
        return std::nullopt;
    }
    return protocol::SnapshotForTask(*task);
}

client::ConnectionState DaemonService::Connection() const
{
    return m_Principal.IsValid() ? client::ConnectionState::Connected
                                 : client::ConnectionState::Failed;
}

std::optional<client::ClientError> DaemonService::LastError() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_LastError;
}

void DaemonService::OnTaskCommitted(const domain::TaskId& task_id) noexcept
{
    try
    {
        DrainTask(task_id);
    }
    catch (...)
    {
        // The observer is a notification seam, never part of the outcome.
    }
}

std::vector<domain::AgentTask> DaemonService::RecoverUnfinished(
    std::vector<domain::AgentTask>* persistence_failures)
{
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_RecoveryStarted)
        {
            return {};
        }
        m_RecoveryStarted = true;
    }
    std::vector<domain::AgentTask> recovered;
    try
    {
        recovered = m_Runtime.RecoverUnfinished(persistence_failures);
    }
    catch (...)
    {
        // A store failure keeps the tasks unfinished; the next startup tries
        // again. Starting the daemon is still safe, and writes stay closed.
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_RecoveryDone = true;
        return {};
    }
    for (const domain::AgentTask& task : recovered)
    {
        DrainTask(task.task_id);
    }
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_RecoveryDone = true;
    }
    return recovered;
}

} // namespace klina::daemon
