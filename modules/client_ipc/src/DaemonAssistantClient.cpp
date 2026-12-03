#include "klina/client_ipc/DaemonAssistantClient.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "klina/common/Log.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/ipc/IpcClient.h"
#include "klina/protocol/IpcProtocol.h"

namespace klina::client_ipc
{

namespace
{

constexpr auto kPollBudget = std::chrono::milliseconds(2);
constexpr std::size_t kPollBatch = 64;
constexpr std::size_t kResyncBatch = 64;

bool IsBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

bool IsTerminalClientEvent(const client::ClientEvent& event)
{
    return event.kind == client::ClientEventKind::TurnCompleted
        || event.kind == client::ClientEventKind::TurnFailed
        || event.kind == client::ClientEventKind::TurnCancelled;
}

domain::EventId NewEventId()
{
    return domain::EventId(common::Uuid::Generate());
}

} // namespace

struct DaemonAssistantClient::Impl
{
    struct Pending
    {
        enum class Kind
        {
            Submit,
            Cancel,
        };

        Kind kind = Kind::Submit;
        client::TurnHandle handle;
        domain::SessionId session_id;
        domain::CorrelationId correlation_id;
        std::string utterance;
        domain::TaskId task_id;
    };

    explicit Impl(DaemonClientOptions options_in)
        : options(std::move(options_in))
    {
    }

    ~Impl()
    {
        stopping.store(true);
        wake.notify_all();
        if (worker.joinable())
        {
            worker.join();
        }
        transport.Disconnect();
    }

    void NotifyStateLocked(client::ConnectionState next)
    {
        state = next;
        state_cv.notify_all();
    }

    void NoteError(const common::Error& error)
    {
        std::lock_guard<std::mutex> lock(mutex);
        last_error = client::ClientError{error.code, error.message};
        if (!transport.Connected())
        {
            NotifyStateLocked(error.code == common::ErrorCode::PermissionDenied
                                  ? client::ConnectionState::Failed
                                  : client::ConnectionState::Disconnected);
        }
    }

    void EnqueueLocked(client::ClientEvent event, bool deliver)
    {
        if (terminal_tasks.count(event.task_id) != 0)
        {
            return;
        }
        if (!seen_events.insert(event.event_id).second)
        {
            return;
        }

        const auto snapshot_it = snapshots.find(event.task_id);
        client::TaskSnapshot& snapshot =
            snapshot_it == snapshots.end()
            ? snapshots
                  .emplace(event.task_id,
                           client::TaskSnapshot{
                               client::TurnHandle{event.turn_id, event.task_id},
                               client::TaskPhase::Accepted,
                               {},
                               {},
                               event.occurred_at})
                  .first->second
            : snapshot_it->second;

        switch (event.kind)
        {
        case client::ClientEventKind::TurnAccepted:
            if (locally_accepted.count(event.task_id) != 0)
            {
                // The client already delivered its own Accepted event before
                // the daemon saw the request; do not deliver it twice.
                deliver = false;
            }
            snapshot.phase = client::TaskPhase::Accepted;
            break;
        case client::ClientEventKind::TurnProgress:
            snapshot.phase = client::TaskPhase::Running;
            break;
        case client::ClientEventKind::TurnReply:
            snapshot.phase = client::TaskPhase::Running;
            snapshot.last_reply = event.text;
            break;
        case client::ClientEventKind::TurnCompleted:
            snapshot.phase = client::TaskPhase::Completed;
            terminal_tasks.insert(event.task_id);
            break;
        case client::ClientEventKind::TurnFailed:
            snapshot.phase = client::TaskPhase::Failed;
            snapshot.error = event.text;
            terminal_tasks.insert(event.task_id);
            break;
        case client::ClientEventKind::TurnCancelled:
            snapshot.phase = client::TaskPhase::Cancelled;
            terminal_tasks.insert(event.task_id);
            break;
        }
        if (event.occurred_at == common::Timestamp{})
        {
            snapshot.updated_at = common::Now();
        }
        else
        {
            snapshot.updated_at = event.occurred_at;
        }

        if (!deliver)
        {
            return;
        }
        if (options.max_queued_events == 0)
        {
            last_error = client::ClientError{
                common::ErrorCode::Unavailable,
                "daemon client event queue is disabled"};
            return;
        }
        while (events.size() >= options.max_queued_events)
        {
            events.pop_front();
            last_error = client::ClientError{
                common::ErrorCode::Unavailable,
                "daemon client event queue overflowed; oldest events were dropped"};
        }
        events.push_back(std::move(event));
    }

    client::ClientEvent MakeEvent(client::ClientEventKind kind,
                                  const client::TurnHandle& handle,
                                  std::string text) const
    {
        client::ClientEvent event;
        event.event_id = NewEventId();
        event.kind = kind;
        event.turn_id = handle.turn_id;
        event.task_id = handle.task_id;
        event.text = std::move(text);
        event.occurred_at = common::Now();
        return event;
    }

    // Records a failure that happened before the daemon accepted the turn.
    void FailLocallyLocked(const Pending& work, common::Error error)
    {
        last_error = client::ClientError{error.code, error.message};
        const std::string text = error.message.empty()
            ? "the daemon did not accept the turn"
            : error.message;
        EnqueueLocked(
            MakeEvent(client::ClientEventKind::TurnFailed, work.handle, text),
            true);
    }

    bool TryConnect()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state != client::ConnectionState::Connecting)
            {
                NotifyStateLocked(client::ConnectionState::Connecting);
            }
        }

        const common::Result<std::string> token =
            ipc::ReadAccessToken(options.paths.token_path);
        if (!token.ok())
        {
            NoteError(common::MakeError(
                common::ErrorCode::Unavailable,
                "daemon access token is unavailable; start the daemon first"));
            return false;
        }
        const common::Result<void> connected = transport.Connect(
            options.paths.socket_path, token.Value(), options.request_timeout);
        if (!connected.ok())
        {
            transport.Disconnect();
            // Report an outage once instead of every reconnect delay.
            if (!reported_outage.exchange(true))
            {
                LOG_WARN("IPC: reconnect failed: "
                         << connected.GetError().message);
            }
            NoteError(connected.GetError());
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            last_error.reset();
            NotifyStateLocked(client::ConnectionState::Connected);
        }
        LOG_INFO("IPC: connected to daemon at " << options.paths.socket_path);
        reported_outage.store(false);
        if (!connected_once.exchange(true))
        {
            DiscardBacklog();
        }
        // The stream plane is deliberately not replayable. After a reconnect
        // its backlog is stale and could show text from a turn this window
        // never adopted; the durable reply remains authoritative.
        {
            std::lock_guard<std::mutex> lock(mutex);
            stream_events.clear();
            stream_seq.clear();
        }
        // Submits whose reply was lost go first: they may not exist on the
        // daemon at all, while Resync only advances snapshots that do.
        ReconcileUnknownSubmits();
        Resync();
        return true;
    }

    // The daemon event queue is shared by every front end and is not tied to
    // a connection. Most of whatever accumulated before this client attached
    // is old history: dropping it keeps the desktop from replaying and
    // speaking replies from earlier console commands. A turn that is still
    // running is the exception. It may have been submitted by the console a
    // few seconds before this window opened, and its accepted/progress events
    // are the only signal that would put the window into Thinking. Dropping
    // them left the window idle until the terminal reply arrived.
    void DiscardBacklog()
    {
        constexpr std::size_t kBatch = 256;
        constexpr int kMaxBatches = 16;
        std::vector<client::ClientEvent> drained;
        for (int batch = 0; batch < kMaxBatches; ++batch)
        {
            const auto response = transport.Request(
                protocol::IpcKind::PollEvents, protocol::EncodePollPayload(kBatch),
                options.request_timeout);
            if (!response.ok())
            {
                NoteError(response.GetError());
                break;
            }
            const auto events = protocol::DecodeClientEventsPayload(
                response.Value().payload_json);
            if (!events.ok())
            {
                break;
            }
            for (const client::ClientEvent& event : events.Value())
            {
                drained.push_back(event);
            }
            if (events.Value().size() < kBatch)
            {
                break;
            }
        }

        // Keep only the newest non-terminal event of each task that the
        // daemon still reports as unfinished. Finished tasks and their
        // earlier events stay dropped, so the old "never replay console
        // history" rule still holds.
        std::unordered_map<std::string, std::size_t> newest;
        std::unordered_set<std::string> finished;
        for (std::size_t index = 0; index < drained.size(); ++index)
        {
            const std::string task_id =
                drained[index].task_id.Value().ToString();
            if (IsTerminalClientEvent(drained[index]))
            {
                finished.insert(task_id);
                newest.erase(task_id);
                continue;
            }
            if (finished.count(task_id) == 0)
            {
                newest[task_id] = index;
            }
        }

        std::vector<client::ClientEvent> adopt;
        constexpr auto kActiveTurnMaxAge = std::chrono::minutes(5);
        const common::Timestamp now = common::Now();
        for (const auto& entry : newest)
        {
            const client::ClientEvent& event = drained[entry.second];
            if (event.occurred_at != common::Timestamp{}
                && now - event.occurred_at > kActiveTurnMaxAge)
            {
                continue;
            }
            const common::Result<std::string> payload =
                protocol::EncodeTaskIdPayload(event.task_id);
            if (!payload.ok())
            {
                continue;
            }
            const auto response = transport.Request(
                protocol::IpcKind::GetTaskSnapshot, payload.Value(),
                options.request_timeout);
            if (!response.ok())
            {
                continue;
            }
            const auto snapshot =
                protocol::DecodeSnapshotPayload(response.Value().payload_json);
            if (!snapshot.ok() || !snapshot.Value().has_value())
            {
                continue;
            }
            if (client::IsTerminal(snapshot.Value()->phase))
            {
                continue;
            }
            adopt.push_back(event);
        }

        std::sort(adopt.begin(), adopt.end(),
                  [](const client::ClientEvent& left,
                     const client::ClientEvent& right) {
                      return left.occurred_at < right.occurred_at;
                  });
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (client::ClientEvent& event : adopt)
            {
                EnqueueLocked(std::move(event), true);
            }
        }
    }

    // After a reconnect, unfinished tasks are reconciled from durable
    // snapshots. A task that finished while the desktop was away still owes a
    // terminal event, so one is synthesized locally.
    void Resync()
    {
        Reconcile(false);
    }

    // Reads durable snapshots for locally non-terminal tasks. With
    // `owned_only` the pass is limited to tasks this client submitted, which
    // is the periodic cadence used while connected: the daemon event queue is
    // shared, so another front end may have consumed the terminal event this
    // client is still waiting for. Bounded by kResyncBatch per pass; tasks that
    // do not fit are picked up by a later pass.
    void Reconcile(bool owned_only)
    {
        std::vector<client::TaskSnapshot> open;
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto& entry : snapshots)
            {
                if (client::IsTerminal(entry.second.phase))
                {
                    continue;
                }
                if (owned_only && owned_tasks.count(entry.first) == 0)
                {
                    continue;
                }
                open.push_back(entry.second);
                if (open.size() >= kResyncBatch)
                {
                    break;
                }
            }
        }

        for (const client::TaskSnapshot& known : open)
        {
            const common::Result<std::string> payload =
                protocol::EncodeTaskIdPayload(known.handle.task_id);
            if (!payload.ok())
            {
                continue;
            }
            const auto response = transport.Request(
                protocol::IpcKind::GetTaskSnapshot, payload.Value(),
                options.request_timeout);
            if (!response.ok())
            {
                NoteError(response.GetError());
                if (!transport.Connected())
                {
                    return;
                }
                continue;
            }
            const auto decoded =
                protocol::DecodeSnapshotPayload(response.Value().payload_json);
            if (!decoded.ok() || !decoded.Value().has_value())
            {
                continue;
            }
            ApplyRemoteSnapshot(*decoded.Value());
        }
    }

    void ApplyRemoteSnapshot(const client::TaskSnapshot& remote)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = snapshots.find(remote.handle.task_id);
        if (it == snapshots.end())
        {
            return;
        }
        client::TaskSnapshot& snapshot = it->second;
        if (client::IsTerminal(snapshot.phase))
        {
            return;
        }
        // Only ever move forward. Timestamps are compared at millisecond
        // resolution in storage, so a phase advance wins over a tie or an
        // apparently older stamp; an equal/older phase never regresses.
        const bool advances =
            static_cast<int>(remote.phase) > static_cast<int>(snapshot.phase);
        if (!advances && remote.updated_at < snapshot.updated_at)
        {
            return;
        }
        snapshot = remote;
        if (!client::IsTerminal(remote.phase))
        {
            return;
        }
        switch (remote.phase)
        {
        case client::TaskPhase::Completed:
            if (!remote.last_reply.empty())
            {
                EnqueueLocked(
                    MakeEvent(client::ClientEventKind::TurnReply, remote.handle,
                              remote.last_reply),
                    true);
            }
            EnqueueLocked(
                MakeEvent(client::ClientEventKind::TurnCompleted, remote.handle,
                          ""),
                true);
            break;
        case client::TaskPhase::Failed:
            EnqueueLocked(
                MakeEvent(client::ClientEventKind::TurnFailed, remote.handle,
                          remote.error.empty()
                              ? "the turn failed while the desktop was away"
                              : remote.error),
                true);
            break;
        case client::TaskPhase::Cancelled:
            EnqueueLocked(
                MakeEvent(client::ClientEventKind::TurnCancelled, remote.handle,
                          ""),
                true);
            break;
        case client::TaskPhase::Accepted:
        case client::TaskPhase::Running:
            break;
        }
    }

    void PollOnce()
    {
        const auto response = transport.Request(
            protocol::IpcKind::PollEvents,
            protocol::EncodePollPayload(kPollBatch), options.request_timeout);
        if (!response.ok())
        {
            LOG_WARN("IPC: event poll failed: "
                     << response.GetError().message);
            NoteError(response.GetError());
            return;
        }
        const auto events = protocol::DecodeClientEventsPayload(
            response.Value().payload_json);
        if (!events.ok())
        {
            LOG_WARN("IPC: event poll decode failed: "
                     << events.GetError().message);
            NoteError(events.GetError());
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        for (const client::ClientEvent& event : events.Value())
        {
            EnqueueLocked(event, true);
        }
    }

    void PollStreamOnce()
    {
        if (options.stream_poll_interval
            <= std::chrono::milliseconds::zero())
        {
            return;
        }
        protocol::StreamPollRequest request;
        request.max_events = kPollBatch;
        const auto response = transport.Request(
            protocol::IpcKind::PollStreamEvents,
            protocol::EncodeStreamPollPayload(request),
            options.request_timeout);
        if (!response.ok())
        {
            // Stream polling is best effort; the durable path still reports
            // connection failures. Do not surface a stream-only error.
            return;
        }
        const auto events = protocol::DecodeClientStreamEventsPayload(
            response.Value().payload_json);
        if (!events.ok())
        {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        for (const client::ClientStreamEvent& event : events.Value())
        {
            if (event.turn_id.empty())
            {
                continue;
            }
            const auto seen = stream_seq.find(event.turn_id);
            if (seen != stream_seq.end() && event.seq <= seen->second)
            {
                continue;
            }
            stream_seq[event.turn_id] = event.seq;
            stream_events.push_back(event);
            while (stream_events.size() > options.max_queued_stream_events)
            {
                stream_events.pop_front();
            }
        }
    }

    void ProcessSubmit(const Pending& work)
    {
        client::SubmitTurnRequest request;
        request.session_id = work.session_id;
        request.utterance = work.utterance;
        request.correlation_id = work.correlation_id;
        request.turn_id = work.handle.turn_id;
        request.task_id = work.handle.task_id;

        const common::Result<std::string> payload =
            protocol::EncodeSubmitTurnPayload(request);
        if (!payload.ok())
        {
            std::lock_guard<std::mutex> lock(mutex);
            FailLocallyLocked(work, payload.GetError());
            return;
        }
        // The daemon only admits the turn and answers right away; the turn
        // itself runs on its worker pool. The normal 2 s control timeout is
        // therefore enough for SubmitTurn and failures still mean "the daemon
        // is unreachable", not "a remote model is slow".
        const auto response = transport.Request(
            protocol::IpcKind::SubmitTurn, payload.Value(),
            options.request_timeout);
        if (!response.ok())
        {
            if (!transport.Connected())
            {
                // The request may have reached the daemon before the socket
                // died, so this is not a rejection. Keep the task pending and
                // let the next connection reconcile it from a snapshot before
                // any terminal event is emitted.
                std::lock_guard<std::mutex> lock(mutex);
                last_error = client::ClientError{
                    response.GetError().code, response.GetError().message};
                unknown_submits[work.handle.task_id] = work;
            }
            else
            {
                // The daemon answered with an application error (for example
                // PolicyDenied) and the connection is still usable.
                std::lock_guard<std::mutex> lock(mutex);
                FailLocallyLocked(work, response.GetError());
            }
            return;
        }

        const auto handle =
            protocol::DecodeTurnHandlePayload(response.Value().payload_json);
        if (!handle.ok() || handle.Value().turn_id != work.handle.turn_id
            || handle.Value().task_id != work.handle.task_id)
        {
            std::lock_guard<std::mutex> lock(mutex);
            FailLocallyLocked(
                work, common::MakeError(
                          common::ErrorCode::Internal,
                          "daemon returned a mismatched turn handle"));
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        last_error.reset();
        unknown_submits.erase(work.handle.task_id);
    }

    // A submit whose reply was lost may or may not have been admitted. After
    // reconnecting, ask for the preallocated task id: a snapshot adopts the
    // daemon state and the normal reconcile continues polling it; NotFound
    // proves the submit never landed, so the same handle is resubmitted.
    // Admit is idempotent per task id, so a reply lost after admission also
    // resolves to the existing task instead of a duplicate.
    void ReconcileUnknownSubmits()
    {
        std::vector<Pending> unknown;
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto& entry : unknown_submits)
            {
                unknown.push_back(entry.second);
                if (unknown.size() >= kResyncBatch)
                {
                    break;
                }
            }
        }

        for (const Pending& work : unknown)
        {
            const common::Result<std::string> payload =
                protocol::EncodeTaskIdPayload(work.handle.task_id);
            if (!payload.ok())
            {
                std::lock_guard<std::mutex> lock(mutex);
                unknown_submits.erase(work.handle.task_id);
                FailLocallyLocked(work, payload.GetError());
                continue;
            }
            const auto response = transport.Request(
                protocol::IpcKind::GetTaskSnapshot, payload.Value(),
                options.request_timeout);
            if (!response.ok())
            {
                NoteError(response.GetError());
                if (!transport.Connected())
                {
                    return;
                }
                continue;
            }
            const auto decoded =
                protocol::DecodeSnapshotPayload(response.Value().payload_json);
            if (!decoded.ok())
            {
                NoteError(decoded.GetError());
                continue;
            }
            if (decoded.Value().has_value())
            {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    unknown_submits.erase(work.handle.task_id);
                }
                ApplyRemoteSnapshot(*decoded.Value());
                continue;
            }
            ProcessSubmit(work);
            if (!transport.Connected())
            {
                return;
            }
        }
    }

    void ProcessCancel(const Pending& work)
    {
        const common::Result<std::string> payload =
            protocol::EncodeTaskIdPayload(work.task_id);
        if (!payload.ok())
        {
            return;
        }
        const auto response = transport.Request(
            protocol::IpcKind::CancelTask, payload.Value(),
            options.request_timeout);
        if (!response.ok())
        {
            NoteError(response.GetError());
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        last_error.reset();
    }

    void PingOnce()
    {
        const auto response = transport.Request(
            protocol::IpcKind::Ping, "{}", options.request_timeout);
        if (!response.ok())
        {
            NoteError(response.GetError());
        }
    }

    void Run()
    {
        auto last_poll = std::chrono::steady_clock::now();
        auto last_stream_poll = last_poll;
        auto last_ping = last_poll;
        auto last_reconcile = last_poll;
        while (!stopping.load())
        {
            if (!transport.Connected() && !TryConnect())
            {
                Wait(options.reconnect_delay);
                continue;
            }
            bool has_work = false;
            Pending work;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!pending.empty())
                {
                    work = std::move(pending.front());
                    pending.pop_front();
                    has_work = true;
                }
            }
            if (has_work)
            {
                if (work.kind == Pending::Kind::Submit)
                {
                    ProcessSubmit(work);
                }
                else
                {
                    ProcessCancel(work);
                }
                continue;
            }

            const auto now = std::chrono::steady_clock::now();
            if (options.reconcile_interval > std::chrono::milliseconds::zero()
                && now - last_reconcile >= options.reconcile_interval)
            {
                last_reconcile = now;
                Reconcile(true);
                continue;
            }
            if (now - last_poll >= options.poll_interval)
            {
                last_poll = now;
                last_ping = now;
                PollOnce();
                if (options.stream_poll_interval > std::chrono::milliseconds::zero()
                    && now - last_stream_poll >= options.stream_poll_interval)
                {
                    last_stream_poll = now;
                    PollStreamOnce();
                }
                continue;
            }
            if (now - last_ping >= options.ping_interval)
            {
                last_ping = now;
                PingOnce();
                continue;
            }
            const auto poll_remaining =
                options.poll_interval - (now - last_poll);
            const auto ping_remaining =
                options.ping_interval - (now - last_ping);
            auto slice = poll_remaining < ping_remaining ? poll_remaining
                                                         : ping_remaining;
            const auto cap = std::chrono::milliseconds(50);
            if (slice > cap)
            {
                slice = cap;
            }
            if (slice <= std::chrono::steady_clock::duration::zero())
            {
                continue;
            }
            Wait(std::chrono::duration_cast<std::chrono::milliseconds>(slice));
        }
    }

    void Wait(std::chrono::milliseconds duration)
    {
        std::unique_lock<std::mutex> lock(mutex);
        wake.wait_for(lock, duration, [this] { return stopping.load(); });
    }

    DaemonClientOptions options;
    ipc::IpcClient transport;

    mutable std::mutex mutex;
    std::condition_variable wake;
    mutable std::condition_variable state_cv;
    std::atomic<bool> stopping{false};
    std::atomic<bool> connected_once{false};
    std::atomic<bool> reported_outage{false};
    std::thread worker;

    std::deque<Pending> pending;
    std::deque<client::ClientEvent> events;
    std::deque<client::ClientStreamEvent> stream_events;
    std::unordered_map<std::string, std::uint64_t> stream_seq;
    std::unordered_set<domain::EventId> seen_events;
    std::unordered_set<domain::TaskId> terminal_tasks;
    std::unordered_set<domain::TaskId> locally_accepted;
    // Tasks this client submitted; the periodic snapshot pass only covers
    // these because other front ends own their own work.
    std::unordered_set<domain::TaskId> owned_tasks;
    // Submits whose reply was lost with the connection. Keyed by task id so a
    // reconnect can probe the daemon before deciding anything.
    std::unordered_map<domain::TaskId, Pending> unknown_submits;
    std::unordered_map<domain::TaskId, client::TaskSnapshot> snapshots;
    client::ConnectionState state = client::ConnectionState::Disconnected;
    std::optional<client::ClientError> last_error;
};

DaemonAssistantClient::DaemonAssistantClient(DaemonClientOptions options)
    : m_Impl(std::make_unique<Impl>(std::move(options)))
{
    m_Impl->worker = std::thread([impl = m_Impl.get()] { impl->Run(); });
}

DaemonAssistantClient::~DaemonAssistantClient() = default;

common::Result<client::TurnHandle> DaemonAssistantClient::SubmitTurn(
    const client::SubmitTurnRequest& request)
{
    if (IsBlank(request.utterance))
    {
        {
            std::lock_guard<std::mutex> lock(m_Impl->mutex);
            m_Impl->last_error = client::ClientError{
                common::ErrorCode::InvalidArgument, "utterance must not be empty"};
        }
        return common::Result<client::TurnHandle>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "utterance must not be empty"));
    }
    if (request.turn_id.has_value() != request.task_id.has_value()
        || (request.turn_id.has_value() && request.turn_id->IsNil())
        || (request.task_id.has_value() && request.task_id->IsNil()))
    {
        {
            std::lock_guard<std::mutex> lock(m_Impl->mutex);
            m_Impl->last_error = client::ClientError{
                common::ErrorCode::InvalidArgument,
                "caller-supplied turn and task ids must both be valid"};
        }
        return common::Result<client::TurnHandle>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "caller-supplied turn and task ids must both be valid"));
    }

    const client::TurnHandle handle{
        request.turn_id.value_or(domain::TurnId(common::Uuid::Generate())),
        request.task_id.value_or(domain::TaskId(common::Uuid::Generate()))};

    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    m_Impl->last_error.reset();

    client::TaskSnapshot snapshot;
    snapshot.handle = handle;
    snapshot.phase = client::TaskPhase::Accepted;
    snapshot.updated_at = common::Now();
    m_Impl->snapshots[handle.task_id] = snapshot;
    m_Impl->owned_tasks.insert(handle.task_id);
    m_Impl->EnqueueLocked(
        m_Impl->MakeEvent(client::ClientEventKind::TurnAccepted, handle, ""),
        true);
    // Marked only after the local Accepted event is queued: the daemon's own
    // Accepted event for this task is redundant from now on.
    m_Impl->locally_accepted.insert(handle.task_id);

    Impl::Pending work;
    work.kind = Impl::Pending::Kind::Submit;
    work.handle = handle;
    work.session_id = request.session_id;
    work.correlation_id = request.correlation_id;
    work.utterance = request.utterance;
    work.task_id = handle.task_id;
    m_Impl->pending.push_back(std::move(work));
    m_Impl->wake.notify_one();
    return common::Result<client::TurnHandle>::Ok(handle);
}

common::Result<void> DaemonAssistantClient::CancelTask(domain::TaskId task_id)
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    const auto it = m_Impl->snapshots.find(task_id);
    if (it == m_Impl->snapshots.end())
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::NotFound, "unknown task"));
    }
    if (client::IsTerminal(it->second.phase))
    {
        // The terminal event is already queued; never emit a second one.
        return common::Result<void>::Ok();
    }

    Impl::Pending work;
    work.kind = Impl::Pending::Kind::Cancel;
    work.task_id = task_id;
    m_Impl->pending.push_back(std::move(work));
    m_Impl->wake.notify_one();
    return common::Result<void>::Ok();
}

void DaemonAssistantClient::PollEvents(const client::EventBatchSink& sink,
                                       std::size_t max_events) const
{
    if (!sink || max_events == 0)
    {
        return;
    }

    std::vector<client::ClientEvent> batch;
    {
        std::lock_guard<std::mutex> lock(m_Impl->mutex);
        const std::size_t count = std::min(max_events, m_Impl->events.size());
        batch.reserve(count);
        for (std::size_t index = 0; index < count; ++index)
        {
            batch.push_back(std::move(m_Impl->events.front()));
            m_Impl->events.pop_front();
        }
    }

    const auto start = std::chrono::steady_clock::now();
    std::size_t delivered = 0;
    for (; delivered < batch.size(); ++delivered)
    {
        try
        {
            sink(batch[delivered]);
        }
        catch (...)
        {
            // A consumer must not break the client's event stream.
        }
        if (std::chrono::steady_clock::now() - start >= kPollBudget)
        {
            ++delivered;
            break;
        }
    }

    if (delivered < batch.size())
    {
        std::lock_guard<std::mutex> lock(m_Impl->mutex);
        for (std::size_t index = batch.size(); index > delivered; --index)
        {
            m_Impl->events.push_front(std::move(batch[index - 1]));
        }
    }
}

void DaemonAssistantClient::PollStreamEvents(
    const client::StreamEventSink& sink, const std::string& turn_id,
    std::size_t max_events) const
{
    if (!sink || max_events == 0)
    {
        return;
    }
    std::vector<client::ClientStreamEvent> batch;
    {
        std::lock_guard<std::mutex> lock(m_Impl->mutex);
        auto it = m_Impl->stream_events.begin();
        while (it != m_Impl->stream_events.end() && batch.size() < max_events)
        {
            if (!turn_id.empty() && it->turn_id != turn_id)
            {
                ++it;
                continue;
            }
            batch.push_back(std::move(*it));
            it = m_Impl->stream_events.erase(it);
        }
    }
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

std::optional<client::TaskSnapshot> DaemonAssistantClient::GetTaskSnapshot(
    domain::TaskId task_id) const
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    const auto it = m_Impl->snapshots.find(task_id);
    if (it == m_Impl->snapshots.end())
    {
        return std::nullopt;
    }
    return it->second;
}

client::ConnectionState DaemonAssistantClient::Connection() const
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    return m_Impl->state;
}

std::optional<client::ClientError> DaemonAssistantClient::LastError() const
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    return m_Impl->last_error;
}

bool DaemonAssistantClient::WaitForConnection(
    std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(m_Impl->mutex);
    return m_Impl->state_cv.wait_for(lock, timeout, [this] {
        return m_Impl->state == client::ConnectionState::Connected
            || m_Impl->state == client::ConnectionState::Failed
            || m_Impl->stopping.load();
    }) && m_Impl->state == client::ConnectionState::Connected;
}

} // namespace klina::client_ipc
