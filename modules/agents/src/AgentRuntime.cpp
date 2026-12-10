#include "klina/agents/AgentRuntime.h"

#include <algorithm>
#include <set>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/protocol/TaskProtocol.h"

namespace klina::agents
{

namespace
{

domain::ExecutionError Failure(domain::ExecutionErrorKind kind,
                               const common::Error& error, bool retryable)
{
    domain::ExecutionError failure;
    failure.kind = kind;
    failure.code = error.code;
    failure.message = error.message;
    failure.retryable = retryable;
    return failure;
}

domain::ExecutionError ToolFailure(domain::ExecutionErrorKind kind,
                                   const domain::ToolResult& result)
{
    domain::ExecutionError failure;
    failure.kind = kind;
    failure.code = kind == domain::ExecutionErrorKind::ToolUnknownOutcome
            || kind == domain::ExecutionErrorKind::ToolRecoveryRequired
        ? common::ErrorCode::RecoveryRequired
        : common::ErrorCode::Internal;
    failure.message = result.message.empty()
        ? std::string("tool result: ")
            + domain::ToolStatusName(result.status)
        : result.message;
    failure.retryable = false;
    return failure;
}

// Admit is idempotent for one submission: the same ids and request text mean
// the caller is retrying. Any other reuse of a task id is a conflict.
bool SameSubmission(const domain::AgentTask& existing,
                    const domain::AgentTask& incoming)
{
    return existing.task_id == incoming.task_id
        && existing.session_id == incoming.session_id
        && existing.turn_id == incoming.turn_id
        && existing.correlation_id == incoming.correlation_id
        && existing.request_text == incoming.request_text;
}

} // namespace

AgentRuntime::AgentRuntime(const AgentRegistry& registry,
                           const AgentScheduler& scheduler,
                           domain::IToolInvoker& tools,
                           std::vector<domain::ToolDefinition> tool_definitions,
                           domain::IAgentStore* store,
                           AgentRuntimeConfig config)
    : m_Registry(registry)
    , m_Scheduler(scheduler)
    , m_Tools(tools)
    , m_ToolDefinitions(std::move(tool_definitions))
    , m_Store(store)
    , m_Config(std::move(config))
{
}

std::shared_ptr<AgentRuntime::TaskState> AgentRuntime::EnsureTaskState(
    const domain::TaskId& task_id)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    std::shared_ptr<TaskState>& state = m_TaskStates[task_id];
    if (state == nullptr)
    {
        state = std::make_shared<TaskState>();
    }
    return state;
}

void AgentRuntime::Remember(const domain::AgentTask& task)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    RememberLocked(task);
}

void AgentRuntime::RememberLocked(const domain::AgentTask& task)
{
    m_Tasks[task.task_id] = task;
}

void AgentRuntime::NotifyCommitted(const domain::TaskId& task_id) const
{
    if (!m_Config.post_commit_observer)
    {
        return;
    }
    try
    {
        m_Config.post_commit_observer(task_id);
    }
    catch (...)
    {
        // The observer is a notification seam, never part of the outcome.
    }
}

bool AgentRuntime::IsCancelled(const domain::TaskId& task_id) const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Cancelled.count(task_id) != 0;
}

void AgentRuntime::InitializeSequenceLocked(TaskState& state,
                                            const domain::TaskId& task_id)
{
    if (state.sequence_initialized)
    {
        return;
    }
    std::uint64_t last_sequence = 0;
    if (m_Store != nullptr)
    {
        for (const domain::TaskEvent& event : m_Store->ListEvents(task_id))
        {
            last_sequence = std::max(last_sequence, event.sequence);
        }
    }
    state.sequence = last_sequence;
    state.sequence_initialized = true;
}

domain::TaskEvent AgentRuntime::MakeEventLocked(TaskState& state,
                                                const domain::AgentTask& task,
                                                domain::TaskEventKind kind,
                                                std::string payload)
{
    InitializeSequenceLocked(state, task.task_id);
    domain::TaskEvent event;
    event.event_id = domain::EventId(common::Uuid::Generate());
    event.task_id = task.task_id;
    event.turn_id = task.turn_id;
    event.kind = kind;
    event.payload_json = std::move(payload);
    event.created_at = common::Now();
    event.sequence = ++state.sequence;
    return event;
}

bool AgentRuntime::SaveWithEvent(domain::AgentTask& task,
                                 domain::TaskEventKind kind,
                                 std::string payload)
{
    const std::shared_ptr<TaskState> state = EnsureTaskState(task.task_id);
    bool committed = false;
    {
        std::lock_guard<std::mutex> task_lock(state->mutex);
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            const auto it = m_Tasks.find(task.task_id);
            if (state->terminal_claimed
                || (it != m_Tasks.end()
                    && domain::IsTerminalTaskStatus(it->second.status)))
            {
                state->terminal_claimed = true;
                return false;
            }
        }

        const domain::TaskEvent event =
            MakeEventLocked(*state, task, kind, std::move(payload));
        task.updated_at = event.created_at;
        Remember(task);
        if (m_Store == nullptr)
        {
            return true;
        }
        const common::Result<void> saved = m_Store->SaveTask(task, event);
        if (!saved.ok())
        {
            task.status = domain::TaskStatus::Failed;
            task.error = Failure(domain::ExecutionErrorKind::StoreFailed,
                                 saved.GetError(), false);
            task.updated_at = common::Now();
            Remember(task);
            return false;
        }
        committed = true;
    }
    if (committed)
    {
        NotifyCommitted(task.task_id);
    }
    return true;
}

bool AgentRuntime::Transition(domain::AgentTask& task,
                              domain::TaskStatus status, std::string payload)
{
    task.status = status;
    return SaveWithEvent(task, domain::TaskEventKind::StatusChanged,
                         std::move(payload));
}

domain::AgentTask AgentRuntime::FinishOnce(domain::AgentTask task,
                                           domain::TaskStatus status,
                                           std::string reply,
                                           domain::ExecutionError error,
                                           std::string payload)
{
    const std::shared_ptr<TaskState> state = EnsureTaskState(task.task_id);
    bool committed = false;
    {
        std::lock_guard<std::mutex> task_lock(state->mutex);
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            const auto it = m_Tasks.find(task.task_id);
            if (state->terminal_claimed)
            {
                return it != m_Tasks.end() ? it->second : task;
            }
            if (it != m_Tasks.end()
                && domain::IsTerminalTaskStatus(it->second.status))
            {
                // A recovered or store-failed task is already terminal even
                // though no live writer claimed it.
                state->terminal_claimed = true;
                return it->second;
            }
            state->terminal_claimed = true;
        }

        task.status = status;
        if (!reply.empty())
        {
            task.reply = std::move(reply);
        }
        task.error = std::move(error);
        if (payload.empty())
        {
            payload = status == domain::TaskStatus::Completed
                ? protocol::CompletedPayload(task.reply)
                : protocol::ErrorPayload(task.error);
        }
        const domain::TaskEventKind kind =
            status == domain::TaskStatus::Completed
            ? domain::TaskEventKind::Completed
            : status == domain::TaskStatus::Cancelled
            ? domain::TaskEventKind::Cancelled
            : domain::TaskEventKind::Failed;
        const domain::TaskEvent event =
            MakeEventLocked(*state, task, kind, std::move(payload));
        task.updated_at = event.created_at;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            RememberLocked(task);
            m_Running.erase(task.task_id);
        }
        if (m_Store != nullptr)
        {
            const common::Result<void> saved = m_Store->SaveTask(task, event);
            if (!saved.ok() && status != domain::TaskStatus::Failed)
            {
                task.status = domain::TaskStatus::Failed;
                task.reply.clear();
                task.error = Failure(domain::ExecutionErrorKind::StoreFailed,
                                     saved.GetError(), false);
                task.updated_at = common::Now();
                Remember(task);
            }
            else if (saved.ok())
            {
                committed = true;
            }
        }
    }
    if (committed)
    {
        NotifyCommitted(task.task_id);
    }
    return task;
}

domain::AgentTask AgentRuntime::FailOnce(const domain::TaskId& task_id,
                                         domain::ExecutionError error)
{
    std::optional<domain::AgentTask> task;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tasks.find(task_id);
        if (it != m_Tasks.end())
        {
            task = it->second;
        }
    }
    if (!task.has_value() && m_Store != nullptr)
    {
        task = m_Store->FindTask(task_id);
        if (task.has_value())
        {
            Remember(*task);
        }
    }
    if (!task.has_value())
    {
        domain::AgentTask missing;
        missing.task_id = task_id;
        missing.status = domain::TaskStatus::Failed;
        missing.error = std::move(error);
        missing.updated_at = common::Now();
        return missing;
    }
    return FinishOnce(std::move(*task), domain::TaskStatus::Failed, "",
                      std::move(error), "");
}

AdmitResult AgentRuntime::Admit(domain::AgentTask task,
                                const domain::Principal& /*principal*/)
{
    AdmitResult result;
    if (task.task_id.IsNil() || task.session_id.IsNil()
        || task.turn_id.IsNil() || task.correlation_id.IsNil())
    {
        const common::Error error = common::MakeError(
            common::ErrorCode::InvalidArgument,
            "task identifiers are required");
        task.status = domain::TaskStatus::Failed;
        task.error = Failure(domain::ExecutionErrorKind::Internal, error,
                             false);
        task.updated_at = common::Now();
        result.task = std::move(task);
        result.error = error;
        return result;
    }

    task.status = domain::TaskStatus::Queued;
    task.agent_id.clear();
    task.selection_explanation.clear();
    task.reply.clear();
    task.error = {};
    task.attempts = 0;
    task.created_at = common::UnixMillis(task.created_at) == 0
        ? common::Now()
        : task.created_at;
    task.updated_at = task.created_at;

    const std::shared_ptr<TaskState> state =
        EnsureTaskState(task.task_id);
    std::lock_guard<std::mutex> task_lock(state->mutex);

    // Idempotency: a retry of the same submission returns the existing task.
    // The per-task lock makes the lookup and the CreateTask below atomic with
    // respect to another Admit or a cancel terminal write.
    std::optional<domain::AgentTask> existing;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tasks.find(task.task_id);
        if (it != m_Tasks.end())
        {
            existing = it->second;
        }
    }
    if (!existing.has_value() && m_Store != nullptr)
    {
        existing = m_Store->FindTask(task.task_id);
    }

    const auto finish_existing = [&](const domain::AgentTask& current)
        -> AdmitResult {
        AdmitResult resumed;
        std::uint64_t last_sequence = 0;
        std::optional<domain::TaskEvent> accepted_event;
        if (m_Store != nullptr)
        {
            for (const domain::TaskEvent& event :
                 m_Store->ListEvents(current.task_id))
            {
                last_sequence = std::max(last_sequence, event.sequence);
                if (!accepted_event.has_value()
                    && event.kind == domain::TaskEventKind::Accepted)
                {
                    accepted_event = event;
                }
            }
        }
        if (!SameSubmission(current, task))
        {
            const common::Error conflict = common::MakeError(
                common::ErrorCode::Conflict,
                "task id was already used for a different submission");
            task.status = domain::TaskStatus::Failed;
            task.error = Failure(domain::ExecutionErrorKind::Internal,
                                 conflict, false);
            task.updated_at = common::Now();
            resumed.task = std::move(task);
            resumed.error = conflict;
            return resumed;
        }

        state->sequence = last_sequence == 0 ? 1 : last_sequence;
        state->sequence_initialized = true;
        state->terminal_claimed =
            domain::IsTerminalTaskStatus(current.status);
        Remember(current);

        resumed.task = current;
        resumed.admitted = true;
        resumed.created = false;
        resumed.accepted_persisted = m_Store != nullptr;
        if (accepted_event.has_value())
        {
            resumed.accepted = *accepted_event;
        }
        else
        {
            domain::TaskEvent accepted;
            accepted.event_id = domain::EventId(common::Uuid::Generate());
            accepted.task_id = current.task_id;
            accepted.turn_id = current.turn_id;
            accepted.sequence =
                last_sequence == 0 ? 1 : last_sequence + 1;
            accepted.kind = domain::TaskEventKind::Accepted;
            accepted.payload_json = protocol::StatusPayload(
                domain::TaskStatus::Queued, "", "");
            accepted.created_at = current.created_at;
            resumed.accepted = std::move(accepted);
        }
        return resumed;
    };

    if (existing.has_value())
    {
        return finish_existing(*existing);
    }

    state->sequence = 0;
    state->sequence_initialized = true;
    state->terminal_claimed = false;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Cancelled.erase(task.task_id);
        RememberLocked(task);
    }

    const domain::TaskEvent accepted = MakeEventLocked(
        *state, task, domain::TaskEventKind::Accepted,
        protocol::StatusPayload(domain::TaskStatus::Queued, "", ""));
    if (m_Store != nullptr)
    {
        const common::Result<void> created =
            m_Store->CreateTask(task, accepted);
        if (!created.ok())
        {
            if (created.GetError().code == common::ErrorCode::Conflict)
            {
                const std::optional<domain::AgentTask> raced =
                    m_Store->FindTask(task.task_id);
                if (raced.has_value())
                {
                    return finish_existing(*raced);
                }
            }
            const common::Error store_error = created.GetError();
            task.status = domain::TaskStatus::Failed;
            task.error = Failure(domain::ExecutionErrorKind::StoreFailed,
                                 store_error, false);
            task.updated_at = common::Now();
            Remember(task);
            result.task = std::move(task);
            result.accepted = accepted;
            result.error = store_error;
            return result;
        }
    }

    result.task = task;
    result.accepted = accepted;
    result.admitted = true;
    result.accepted_persisted = m_Store != nullptr;
    result.created = true;
    return result;
}

domain::AgentTask AgentRuntime::Submit(domain::AgentTask task,
                                       const domain::Principal& principal)
{
    const AdmitResult admitted = Admit(std::move(task), principal);
    if (!admitted.admitted)
    {
        return admitted.task;
    }
    return Run(admitted.task.task_id, principal);
}

domain::AgentTask AgentRuntime::Run(const domain::TaskId& task_id,
                                    const domain::Principal& principal)
{
    std::optional<domain::AgentTask> task;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tasks.find(task_id);
        if (it != m_Tasks.end())
        {
            task = it->second;
        }
    }
    if (!task.has_value() && m_Store != nullptr)
    {
        task = m_Store->FindTask(task_id);
        if (task.has_value())
        {
            Remember(*task);
        }
    }
    if (!task.has_value())
    {
        domain::AgentTask missing;
        missing.task_id = task_id;
        missing.status = domain::TaskStatus::Failed;
        missing.error = Failure(
            domain::ExecutionErrorKind::Internal,
            common::MakeError(common::ErrorCode::NotFound, "unknown task"),
            false);
        missing.updated_at = common::Now();
        return missing;
    }

    // Claim execution under the per-task lock and the runtime lock. The
    // per-task lock is released before Execute so the execution path can take
    // it again for every event write.
    const std::shared_ptr<TaskState> state = EnsureTaskState(task_id);
    {
        std::lock_guard<std::mutex> task_lock(state->mutex);
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tasks.find(task_id);
        const domain::AgentTask current =
            it != m_Tasks.end() ? it->second : *task;
        // Claim is atomic and exclusive: a task can only be executed from the
        // Queued state, by exactly one worker. A duplicate job left by an
        // orphan requeue or an idempotent retry observes a terminal/claimed
        // task or a second claimant and returns without touching side
        // effects. The in-memory claim complements the durable state; the
        // worker never trusts its queue entry alone.
        if (domain::IsTerminalTaskStatus(current.status)
            || current.status != domain::TaskStatus::Queued
            || state->terminal_claimed
            || m_Cancelled.count(task_id) != 0
            || !m_Running.insert(task_id).second)
        {
            return current;
        }
        task = current;
    }

    domain::AgentTask result = Execute(std::move(*task), principal);

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Running.erase(task_id);
        const auto it = m_Tasks.find(task_id);
        if (it != m_Tasks.end())
        {
            result = it->second;
        }
    }
    return result;
}

domain::AgentTask AgentRuntime::Execute(domain::AgentTask task,
                                        const domain::Principal& principal)
{
    // The same token instance is handed to every tool handler for this task.
    // Cancel() requests it, so an in-flight network poll can stop before the
    // next attempt without waiting for the handler to return.
    const std::shared_ptr<TaskState> task_state =
        EnsureTaskState(task.task_id);
    if (IsCancelled(task.task_id))
    {
        return FinishOnce(task, domain::TaskStatus::Cancelled, "已取消。",
                          Failure(domain::ExecutionErrorKind::Cancelled,
                                  common::MakeError(
                                      common::ErrorCode::Internal,
                                      "task was cancelled"),
                                  false),
                          protocol::StatusPayload(
                              domain::TaskStatus::Cancelled,
                              task.agent_id, "cancelled"));
    }

    const common::Result<AgentSelection> selection =
        m_Scheduler.Select(task, m_ToolDefinitions);
    if (!selection.ok())
    {
        return FinishOnce(task, domain::TaskStatus::Failed, "",
                          Failure(domain::ExecutionErrorKind::NoAgent,
                                  selection.GetError(), true),
                          protocol::ErrorPayload(
                              Failure(domain::ExecutionErrorKind::NoAgent,
                                      selection.GetError(), true)));
    }
    task.agent_id = selection.Value().agent_id;
    task.selection_explanation = selection.Value().explanation;
    if (!Transition(task, domain::TaskStatus::Planning,
                    protocol::StatusPayload(domain::TaskStatus::Planning,
                                            task.agent_id,
                                            task.selection_explanation)))
    {
        return task;
    }

    const std::shared_ptr<domain::IAgent> agent = m_Registry.Find(task.agent_id);
    if (agent == nullptr)
    {
        const common::Error error = common::MakeError(
            common::ErrorCode::NotFound, "selected agent disappeared");
        return FinishOnce(task, domain::TaskStatus::Failed, "",
                          Failure(domain::ExecutionErrorKind::Internal, error,
                                  false),
                          protocol::ErrorPayload(
                              Failure(domain::ExecutionErrorKind::Internal,
                                      error, false)));
    }

    const common::Result<domain::AgentPlan> planned =
        agent->Plan(task, m_ToolDefinitions);
    if (!planned.ok())
    {
        // A per-task cancel can end a blocking full-agent call by stopping its
        // process group. That surfaces here as an executor error, but the
        // user's outcome is cancellation, not a planner failure.
        if (IsCancelled(task.task_id))
        {
            return FinishOnce(
                task, domain::TaskStatus::Cancelled, "已取消。",
                Failure(domain::ExecutionErrorKind::Cancelled,
                        common::MakeError(common::ErrorCode::Internal,
                                          "task was cancelled"),
                        false),
                protocol::StatusPayload(domain::TaskStatus::Cancelled,
                                        task.agent_id, "cancelled"));
        }
        const domain::ExecutionError error = Failure(
            domain::ExecutionErrorKind::PlannerFailed, planned.GetError(),
            true);
        return FinishOnce(task, domain::TaskStatus::Failed, "", error,
                          protocol::ErrorPayload(error));
    }
    const domain::AgentPlan plan = planned.Value();
    // Persist executor-observed lifecycle evidence through the single
    // sequence authority. A rejected draft is a diagnostic, not a turn
    // failure: the reply and its side effects are already established.
    for (const domain::TaskEventDraft& draft : plan.events)
    {
        const common::Result<domain::TaskEvent> appended =
            AppendEvent(task.task_id, draft.kind, draft.payload_json);
        (void)appended;
    }
    if (!plan.agent_id.empty() && plan.agent_id != task.agent_id)
    {
        const common::Error error = common::MakeError(
            common::ErrorCode::Internal,
            "agent produced a plan for a different agent");
        const domain::ExecutionError failure =
            Failure(domain::ExecutionErrorKind::Internal, error, false);
        return FinishOnce(task, domain::TaskStatus::Failed, "", failure,
                          protocol::ErrorPayload(failure));
    }

    if (plan.calls.size() > m_Config.max_steps)
    {
        const common::Error error = common::MakeError(
            common::ErrorCode::InvalidArgument,
            "plan exceeds the configured step limit");
        const domain::ExecutionError failure =
            Failure(domain::ExecutionErrorKind::PlannerFailed, error, true);
        return FinishOnce(task, domain::TaskStatus::Failed, "", failure,
                          protocol::ErrorPayload(failure));
    }

    const domain::AgentDescriptor descriptor = agent->Describe();
    std::set<std::string> catalog;
    for (const domain::ToolDefinition& definition : m_ToolDefinitions)
    {
        catalog.insert(definition.tool_id);
    }
    for (const domain::PlannedToolCall& call : plan.calls)
    {
        if (call.tool_id.empty() || catalog.count(call.tool_id) == 0
            || (!descriptor.tool_ids.empty()
                && descriptor.tool_ids.count(call.tool_id) == 0))
        {
            const common::Error error = common::MakeError(
                common::ErrorCode::PermissionDenied,
                "plan proposed a tool outside the agent's contract: "
                    + call.tool_id);
            const domain::ExecutionError failure = Failure(
                domain::ExecutionErrorKind::PlannerFailed, error, false);
            return FinishOnce(task, domain::TaskStatus::Failed, "", failure,
                              protocol::ErrorPayload(failure));
        }
    }

    if (plan.calls.empty())
    {
        std::string reply = plan.reply;
        if (reply.empty())
        {
            reply = agent->Compose(task, plan, {});
        }
        if (reply.empty())
        {
            reply = "任务已完成。";
        }
        // Carry the brain's optional presentation hint on
        // the Completed payload. It is opaque here and validated by the
        // renderer's seam; a missing or malformed hint changes nothing.
        std::string payload = protocol::CompletedPayload(
            reply, plan.presentation, plan.audit, plan.display);
        return FinishOnce(task, domain::TaskStatus::Completed,
                          std::move(reply), {}, std::move(payload));
    }

    if (IsCancelled(task.task_id))
    {
        return FinishOnce(task, domain::TaskStatus::Cancelled, "已取消。",
                          Failure(domain::ExecutionErrorKind::Cancelled,
                                  common::MakeError(
                                      common::ErrorCode::Internal,
                                      "task was cancelled"),
                                  false),
                          protocol::StatusPayload(
                              domain::TaskStatus::Cancelled, task.agent_id,
                              "cancelled"));
    }
    if (!Transition(task, domain::TaskStatus::Running,
                    protocol::StatusPayload(domain::TaskStatus::Running,
                                            task.agent_id,
                                            task.selection_explanation)))
    {
        return task;
    }

    std::vector<domain::ToolResult> results;
    for (const domain::PlannedToolCall& planned_call : plan.calls)
    {
        if (IsCancelled(task.task_id))
        {
            return FinishOnce(task, domain::TaskStatus::Cancelled,
                              "已取消。",
                              Failure(domain::ExecutionErrorKind::Cancelled,
                                      common::MakeError(
                                          common::ErrorCode::Internal,
                                          "task was cancelled"),
                                      false),
                              protocol::StatusPayload(
                                  domain::TaskStatus::Cancelled,
                                  task.agent_id,
                                  "cancelled before the next tool call"));
        }

        domain::ToolCall call;
        call.tool_call_id = domain::ToolCallId(common::Uuid::Generate());
        call.idempotency_key =
            domain::IdempotencyKey(common::Uuid::Generate());
        call.submission_id = domain::SubmissionId(common::Uuid::Generate());
        call.task_id = task.task_id;
        call.turn_id = task.turn_id;
        call.session_id = task.session_id;
        call.correlation_id = task.correlation_id;
        call.tool_id = planned_call.tool_id;
        call.arguments = planned_call.arguments;

        domain::ToolSubmitRequest request;
        request.principal = principal;
        request.context.session_id = task.session_id;
        request.context.task_id = task.task_id;
        request.context.turn_id = task.turn_id;
        request.context.correlation_id = task.correlation_id;
        request.context.cancellation = task_state->cancellation;
        request.call = std::move(call);

        const common::Result<domain::ToolCallReceipt> receipt =
            m_Tools.Submit(request);
        if (!receipt.ok())
        {
            // The executor proved the command never left the process (no
            // permit, no handler). This is a real cancellation, not a tool
            // failure; a command that may have been sent is never reported
            // this way and stays UnknownOutcome instead.
            if (receipt.GetError().code == common::ErrorCode::Cancelled)
            {
                return FinishOnce(
                    task, domain::TaskStatus::Cancelled, "已取消。",
                    Failure(domain::ExecutionErrorKind::Cancelled,
                            receipt.GetError(), false),
                    protocol::StatusPayload(domain::TaskStatus::Cancelled,
                                            task.agent_id,
                                            "cancelled before the next tool call"));
            }
            const domain::ExecutionError failure = Failure(
                domain::ExecutionErrorKind::ToolRejected,
                receipt.GetError(), false);
            return FinishOnce(task, domain::TaskStatus::Failed, "", failure,
                              protocol::ErrorPayload(failure));
        }

        domain::ToolResult result;
        result.tool_call_id = receipt.Value().tool_call_id;
        result.status = receipt.Value().status;
        result.message = receipt.Value().message;
        result.detail = receipt.Value().message;
        results.push_back(result);

        if (!SaveWithEvent(
                task, domain::TaskEventKind::ToolResult,
                protocol::ToolResultPayload(
                    planned_call.tool_id,
                    domain::ToolStatusName(receipt.Value().status),
                    receipt.Value().message)))
        {
            return task;
        }

        if (receipt.Value().status == domain::ToolStatus::Confirmed)
        {
            continue;
        }
        if (receipt.Value().status == domain::ToolStatus::Failed)
        {
            const domain::ExecutionError failure = ToolFailure(
                domain::ExecutionErrorKind::ToolFailed, result);
            return FinishOnce(task, domain::TaskStatus::Failed, "", failure,
                              protocol::ErrorPayload(failure));
        }
        if (receipt.Value().status == domain::ToolStatus::UnknownOutcome)
        {
            const domain::ExecutionError failure = ToolFailure(
                domain::ExecutionErrorKind::ToolUnknownOutcome, result);
            return FinishOnce(task, domain::TaskStatus::RecoveryRequired, "",
                              failure, protocol::ErrorPayload(failure));
        }
        // Prepared/Dispatched/RecoveryRequired must not be followed by more
        // writes: the previous outcome is not settled.
        const domain::ExecutionError failure = ToolFailure(
            domain::ExecutionErrorKind::ToolRecoveryRequired, result);
        return FinishOnce(task, domain::TaskStatus::RecoveryRequired, "",
                          failure, protocol::ErrorPayload(failure));
    }

    if (IsCancelled(task.task_id))
    {
        return FinishOnce(task, domain::TaskStatus::Cancelled, "已取消。",
                          Failure(domain::ExecutionErrorKind::Cancelled,
                                  common::MakeError(
                                      common::ErrorCode::Internal,
                                      "task was cancelled"),
                                  false),
                          protocol::StatusPayload(
                              domain::TaskStatus::Cancelled,
                              task.agent_id,
                              "cancelled before composing"));
    }

    std::string reply = agent->Compose(task, plan, results);
    if (reply.empty())
    {
        reply = plan.reply;
    }
    if (reply.empty())
    {
        reply = "任务已完成。";
    }
    std::string payload = protocol::CompletedPayload(
        reply, plan.presentation, plan.audit, plan.display);
    return FinishOnce(task, domain::TaskStatus::Completed, std::move(reply),
                      {}, std::move(payload));
}

common::Result<domain::TaskEvent> AgentRuntime::AppendEvent(
    const domain::TaskId& task_id, domain::TaskEventKind kind,
    std::string payload)
{
    if (task_id.IsNil())
    {
        return common::Result<domain::TaskEvent>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "task id is required"));
    }
    common::JsonValue value;
    if (!common::JsonValue::TryParse(payload, value) || !value.IsObject())
    {
        return common::Result<domain::TaskEvent>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "task event payload is not a JSON object"));
    }
    constexpr std::size_t kMaxAppendedPayload = 8 * 1024;
    if (payload.size() > kMaxAppendedPayload)
    {
        return common::Result<domain::TaskEvent>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "task event payload is too large"));
    }

    std::optional<domain::AgentTask> task;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tasks.find(task_id);
        if (it != m_Tasks.end())
        {
            task = it->second;
        }
    }
    if (!task.has_value() && m_Store != nullptr)
    {
        task = m_Store->FindTask(task_id);
        if (task.has_value())
        {
            Remember(*task);
        }
    }
    if (!task.has_value())
    {
        return common::Result<domain::TaskEvent>::Err(common::MakeError(
            common::ErrorCode::NotFound, "unknown task"));
    }

    const std::shared_ptr<TaskState> state = EnsureTaskState(task_id);
    bool committed = false;
    domain::TaskEvent event;
    {
        std::lock_guard<std::mutex> task_lock(state->mutex);
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (state->terminal_claimed
                || domain::IsTerminalTaskStatus(task->status))
            {
                state->terminal_claimed = true;
                return common::Result<domain::TaskEvent>::Err(
                    common::MakeError(
                        common::ErrorCode::Conflict,
                        "cannot append an event after the terminal event"));
            }
        }

        // MakeEventLocked may initialize from ListEvents on first use, then
        // increments. Remember the value so a failed store append does not
        // leave a permanent hole in the task-local sequence.
        InitializeSequenceLocked(*state, task_id);
        const std::uint64_t previous_sequence = state->sequence;
        event = MakeEventLocked(*state, *task, kind, std::move(payload));
        if (m_Store == nullptr)
        {
            return common::Result<domain::TaskEvent>::Ok(std::move(event));
        }
        const common::Result<void> saved = m_Store->AppendEvent(event);
        if (!saved.ok())
        {
            state->sequence = previous_sequence;
            return common::Result<domain::TaskEvent>::Err(
                saved.GetError());
        }
        committed = true;
    }
    if (committed)
    {
        NotifyCommitted(task_id);
    }
    return common::Result<domain::TaskEvent>::Ok(std::move(event));
}

common::Result<void> AgentRuntime::Cancel(const domain::TaskId& task_id)
{
    std::optional<domain::AgentTask> task;
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tasks.find(task_id);
        if (it != m_Tasks.end())
        {
            if (domain::IsTerminalTaskStatus(it->second.status))
            {
                return common::Result<void>::Err(common::MakeError(
                    common::ErrorCode::Conflict,
                    "task already reached a terminal state"));
            }
            task = it->second;
            running = m_Running.count(task_id) != 0;
        }
        m_Cancelled.insert(task_id);
        // Wake a handler that is polling between read-back attempts. The
        // token is a stop hint only; a request that may already be in flight
        // keeps its UnknownOutcome semantics in the executor.
        const auto state_it = m_TaskStates.find(task_id);
        if (state_it != m_TaskStates.end() && state_it->second != nullptr)
        {
            state_it->second->cancellation->Request();
        }
    }

    if (running)
    {
        // Execute observes the flag before its next tool call and claims the
        // single terminal write itself.
        return common::Result<void>::Ok();
    }
    if (!task.has_value() && m_Store != nullptr)
    {
        task = m_Store->FindTask(task_id);
    }
    if (!task.has_value())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::NotFound, "unknown task"));
    }
    if (domain::IsTerminalTaskStatus(task->status))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Conflict,
            "task already reached a terminal state"));
    }
    // Not running: the cancel caller owns the unstarted cancellation. Run
    // refuses to execute because the flag is already set, and FinishOnce
    // makes this the only terminal write.
    FinishOnce(std::move(*task), domain::TaskStatus::Cancelled, "已取消。",
               Failure(domain::ExecutionErrorKind::Cancelled,
                       common::MakeError(common::ErrorCode::Internal,
                                         "task was cancelled"),
                       false),
               protocol::StatusPayload(domain::TaskStatus::Cancelled, "", ""));
    return common::Result<void>::Ok();
}

std::optional<domain::AgentTask> AgentRuntime::Get(
    const domain::TaskId& task_id) const
{
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tasks.find(task_id);
        if (it != m_Tasks.end())
        {
            return it->second;
        }
    }
    if (m_Store != nullptr)
    {
        return m_Store->FindTask(task_id);
    }
    return std::nullopt;
}

std::vector<domain::AgentTask> AgentRuntime::RecoverUnfinished(
    std::vector<domain::AgentTask>* persistence_failures)
{
    std::vector<domain::AgentTask> recovered;
    if (m_Store == nullptr)
    {
        return recovered;
    }
    const std::vector<domain::AgentTask> unfinished =
        m_Store->ListUnfinished(100);
    for (domain::AgentTask task : unfinished)
    {
        if (domain::IsTerminalTaskStatus(task.status))
        {
            continue;
        }
        std::uint64_t last_sequence = 0;
        for (const domain::TaskEvent& event : m_Store->ListEvents(task.task_id))
        {
            last_sequence = std::max(last_sequence, event.sequence);
        }
        const std::shared_ptr<TaskState> state =
            EnsureTaskState(task.task_id);
        std::lock_guard<std::mutex> task_lock(state->mutex);
        state->sequence = last_sequence;
        state->sequence_initialized = true;
        state->terminal_claimed = true;

        task.status = domain::TaskStatus::RecoveryRequired;
        task.reply.clear();
        task.error = Failure(
            domain::ExecutionErrorKind::ToolRecoveryRequired,
            common::MakeError(
                common::ErrorCode::RecoveryRequired,
                "task was interrupted before reaching a terminal state; it "
                "will not be retried automatically"),
            false);
        const domain::TaskEvent event = MakeEventLocked(
            *state, task, domain::TaskEventKind::Failed,
            protocol::ErrorPayload(task.error));
        task.updated_at = event.created_at;
        Remember(task);
        const common::Result<void> saved = m_Store->SaveTask(task, event);
        if (!saved.ok())
        {
            task.error.message +=
                "; recovery state could not be persisted: "
                + saved.GetError().message;
            Remember(task);
            if (persistence_failures != nullptr)
            {
                persistence_failures->push_back(task);
            }
        }
        recovered.push_back(std::move(task));
    }
    return recovered;
}

} // namespace klina::agents
