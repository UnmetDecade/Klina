#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "klina/agents/Agents.h"
#include "klina/common/Result.h"
#include "klina/domain/AgentStore.h"
#include "klina/domain/Cancellation.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/ToolInvoker.h"

namespace klina::agents
{

struct AgentRuntimeConfig
{
    // Upper bound on tool calls in one plan. A plan above the bound is
    // rejected before any call is submitted.
    std::size_t max_steps = 8;

    // Called after a SaveTask transaction commits, outside the runtime and
    // per-task locks. Admit's CreateTask does not notify: the caller owns
    // delivering the accepted event. The callback must not throw; exceptions
    // are swallowed so an observer failure can never change the task result.
    std::function<void(const domain::TaskId&)> post_commit_observer;
};

// Result of admitting a task. Admit creates the durable task row and its
// Accepted event but never executes anything; Run is the only execution path.
struct AdmitResult
{
    domain::AgentTask task;
    domain::TaskEvent accepted;
    bool admitted = false;
    // True when the Accepted event was committed by CreateTask.
    bool accepted_persisted = false;
    // False when an existing task with the same submission was returned.
    bool created = false;
    // Failure detail when admitted is false (InvalidArgument, Conflict or
    // StoreFailed).
    common::Error error;
};

// Runs one task synchronously: select agent -> plan -> submit every planned
// call through IToolInvoker -> compose reply. No tool is ever executed here;
// the executor remains the only write path.
//
// Ownership protocol:
//   * Admit persists the task and its Accepted event, without executing;
//   * Run claims execution for one caller; a terminal, claimed or cancelled
//     task is returned unchanged and is never replayed;
//   * FinishOnce claims the single terminal write for a task; later terminal
//     requests return the existing terminal state and write nothing;
//   * every non-terminal event checks the same per-task claim, so no event can
//     follow a terminal one;
//   * Submit is Admit followed by Run and keeps the synchronous behaviour
//     existing callers rely on.
//
// Failure rules:
//   * a tool that reports UnknownOutcome or RecoveryRequired stops the plan;
//     no later call is submitted;
//   * a tool Err result is reported as a rejection and stops the plan;
//   * a persisted task that was not finished at startup is marked
//     RecoveryRequired, never replayed.
class AgentRuntime
{
public:
    AgentRuntime(const AgentRegistry& registry, const AgentScheduler& scheduler,
                 domain::IToolInvoker& tools,
                 std::vector<domain::ToolDefinition> tool_definitions,
                 domain::IAgentStore* store = nullptr,
                 AgentRuntimeConfig config = {});

    // Creates the task record (when a store is configured) and runs it.
    domain::AgentTask Submit(domain::AgentTask task,
                             const domain::Principal& principal);

    // Persists the task and its Accepted event without executing it. Repeating
    // the same submission (same task/session/turn/correlation ids and request
    // text) returns the existing task; reusing a task id for different content
    // returns Conflict without touching the stored task.
    AdmitResult Admit(domain::AgentTask task,
                      const domain::Principal& principal);

    // Claims execution and runs the task. A terminal, already-claimed or
    // cancelled task is returned unchanged and Execute is not called.
    domain::AgentTask Run(const domain::TaskId& task_id,
                          const domain::Principal& principal);

    // Writes the single terminal state for a task. The second call returns the
    // existing terminal state and produces no event or sequence.
    domain::AgentTask FinishOnce(domain::AgentTask task,
                                 domain::TaskStatus status,
                                 std::string reply,
                                 domain::ExecutionError error,
                                 std::string payload);

    // Failure terminal used when a worker catches an exception.
    domain::AgentTask FailOnce(const domain::TaskId& task_id,
                               domain::ExecutionError error);

    // Appends a durable tool/process event without changing the task row.
    // This is the single sequence allocator: external bridge events must be
    // routed here rather than writing agent_events directly. Returns the
    // persisted event (including its sequence) on success.
    common::Result<domain::TaskEvent> AppendEvent(
        const domain::TaskId& task_id, domain::TaskEventKind kind,
        std::string payload);

    // Requests cancellation. A running task stops before its next tool call;
    // a queued task is marked cancelled immediately.
    common::Result<void> Cancel(const domain::TaskId& task_id);

    std::optional<domain::AgentTask> Get(const domain::TaskId& task_id) const;

    // Startup reconciliation. Marks every unfinished persisted task
    // RecoveryRequired and emits an event for each. Call once at startup,
    // before accepting new work. Tasks whose recovery state could not be
    // persisted are appended to `persistence_failures` when provided; they are
    // still returned because their in-memory terminal event is valid, but the
    // caller must report that the durable state lags behind.
    std::vector<domain::AgentTask> RecoverUnfinished(
        std::vector<domain::AgentTask>* persistence_failures = nullptr);

private:
    // Per-task write state. The mutex serializes event construction,
    // sequence allocation and the terminal claim for one task, and covers at
    // most one store transaction. It is never held while notifying observers.
    struct TaskState
    {
        std::mutex mutex;
        std::uint64_t sequence = 0;
        bool sequence_initialized = false;
        bool terminal_claimed = false;
        // Handed to every tool handler for this task. Cancel() requests it;
        // it only stops future steps and never claims a side effect was
        // undone.
        std::shared_ptr<domain::CancellationToken> cancellation =
            std::make_shared<domain::CancellationToken>();
    };

    domain::AgentTask Execute(domain::AgentTask task,
                              const domain::Principal& principal);
    bool Transition(domain::AgentTask& task, domain::TaskStatus status,
                    std::string payload);
    bool SaveWithEvent(domain::AgentTask& task, domain::TaskEventKind kind,
                       std::string payload);
    domain::TaskEvent MakeEventLocked(TaskState& state,
                                      const domain::AgentTask& task,
                                      domain::TaskEventKind kind,
                                      std::string payload);
    void InitializeSequenceLocked(TaskState& state,
                                  const domain::TaskId& task_id);
    std::shared_ptr<TaskState> EnsureTaskState(
        const domain::TaskId& task_id);
    void Remember(const domain::AgentTask& task);
    void RememberLocked(const domain::AgentTask& task);
    void NotifyCommitted(const domain::TaskId& task_id) const;
    bool IsCancelled(const domain::TaskId& task_id) const;

    const AgentRegistry& m_Registry;
    const AgentScheduler& m_Scheduler;
    domain::IToolInvoker& m_Tools;
    std::vector<domain::ToolDefinition> m_ToolDefinitions;
    domain::IAgentStore* m_Store = nullptr;
    AgentRuntimeConfig m_Config;

    mutable std::mutex m_Mutex;
    std::map<domain::TaskId, domain::AgentTask> m_Tasks;
    std::map<domain::TaskId, std::shared_ptr<TaskState>> m_TaskStates;
    std::set<domain::TaskId> m_Cancelled;
    std::set<domain::TaskId> m_Running;
};

} // namespace klina::agents
