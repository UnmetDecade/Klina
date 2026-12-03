#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "klina/common/Error.h"
#include "klina/common/Time.h"
#include "klina/domain/ids.h"

namespace klina::domain
{

// Lifecycle of one agent task. The numeric values are persisted in
// agent_tasks.status, so they must not be reordered.
enum class TaskStatus
{
    Queued = 0,
    Planning,
    Running,
    WaitingForConfirmation,
    Completed,
    Failed,
    Cancelled,
    RecoveryRequired,
};

inline const char* TaskStatusName(TaskStatus status)
{
    switch (status)
    {
    case TaskStatus::Queued:
        return "queued";
    case TaskStatus::Planning:
        return "planning";
    case TaskStatus::Running:
        return "running";
    case TaskStatus::WaitingForConfirmation:
        return "waiting_for_confirmation";
    case TaskStatus::Completed:
        return "completed";
    case TaskStatus::Failed:
        return "failed";
    case TaskStatus::Cancelled:
        return "cancelled";
    case TaskStatus::RecoveryRequired:
        return "recovery_required";
    }
    return "unknown";
}

inline bool IsTerminalTaskStatus(TaskStatus status)
{
    return status == TaskStatus::Completed || status == TaskStatus::Failed
        || status == TaskStatus::Cancelled
        || status == TaskStatus::RecoveryRequired;
}

enum class ExecutionErrorKind
{
    None = 0,
    NoAgent,
    PlannerFailed,
    ToolRejected,
    ToolFailed,
    ToolUnknownOutcome,
    ToolRecoveryRequired,
    Cancelled,
    StoreFailed,
    Internal,
};

inline const char* ExecutionErrorKindName(ExecutionErrorKind kind)
{
    switch (kind)
    {
    case ExecutionErrorKind::None:
        return "none";
    case ExecutionErrorKind::NoAgent:
        return "no_agent";
    case ExecutionErrorKind::PlannerFailed:
        return "planner_failed";
    case ExecutionErrorKind::ToolRejected:
        return "tool_rejected";
    case ExecutionErrorKind::ToolFailed:
        return "tool_failed";
    case ExecutionErrorKind::ToolUnknownOutcome:
        return "tool_unknown_outcome";
    case ExecutionErrorKind::ToolRecoveryRequired:
        return "tool_recovery_required";
    case ExecutionErrorKind::Cancelled:
        return "cancelled";
    case ExecutionErrorKind::StoreFailed:
        return "store_failed";
    case ExecutionErrorKind::Internal:
        return "internal";
    }
    return "unknown";
}

struct ExecutionError
{
    ExecutionErrorKind kind = ExecutionErrorKind::None;
    common::ErrorCode code = common::ErrorCode::Unknown;
    std::string message;
    // True only for failures known to be safely retryable (for example a
    // planner rejection before any tool call). Unknown tool outcomes are never
    // retryable.
    bool retryable = false;

    bool ok() const { return kind == ExecutionErrorKind::None; }
};

struct AgentTask
{
    TaskId task_id;
    SessionId session_id;
    TurnId turn_id;
    CorrelationId correlation_id;
    std::string request_text;
    // Empty until the scheduler selects an agent.
    std::string agent_id;
    std::string selection_explanation;
    TaskStatus status = TaskStatus::Queued;
    std::uint32_t attempts = 0;
    std::string reply;
    ExecutionError error;
    common::Timestamp created_at{};
    common::Timestamp updated_at{};
};

struct AgentResult
{
    TaskId task_id;
    TaskStatus status = TaskStatus::Failed;
    std::string reply;
    ExecutionError error;

    bool ok() const { return status == TaskStatus::Completed; }
};

// Durable task events. payload_json is a bounded JSON object whose shape is
// owned by the protocol module; the store treats it as opaque text.
enum class TaskEventKind
{
    Accepted = 0,
    StatusChanged,
    ToolResult,
    Completed,
    Failed,
    Cancelled,
    // Additive M2 lifecycle events. Existing values and names must not change.
    ToolCallStarted,
    ToolCallProgress,
    ToolCallFinished,
    AgentProcessStarted,
    AgentProcessExited,
    AgentProcessCrashed,
};

inline const char* TaskEventKindName(TaskEventKind kind)
{
    switch (kind)
    {
    case TaskEventKind::Accepted:
        return "accepted";
    case TaskEventKind::StatusChanged:
        return "status_changed";
    case TaskEventKind::ToolResult:
        return "tool_result";
    case TaskEventKind::Completed:
        return "completed";
    case TaskEventKind::Failed:
        return "failed";
    case TaskEventKind::Cancelled:
        return "cancelled";
    case TaskEventKind::ToolCallStarted:
        return "tool_call_started";
    case TaskEventKind::ToolCallProgress:
        return "tool_call_progress";
    case TaskEventKind::ToolCallFinished:
        return "tool_call_finished";
    case TaskEventKind::AgentProcessStarted:
        return "agent_process_started";
    case TaskEventKind::AgentProcessExited:
        return "agent_process_exited";
    case TaskEventKind::AgentProcessCrashed:
        return "agent_process_crashed";
    }
    return "unknown";
}

// Inverse of TaskEventKindName. The stable wire strings are also persisted in
// agent_events.kind, so this mapping is the single parsing point for the
// domain, storage, protocol and our own agent backends.
inline bool TryParseTaskEventKind(std::string_view text, TaskEventKind& kind)
{
    if (text == "accepted")
    {
        kind = TaskEventKind::Accepted;
    }
    else if (text == "status_changed")
    {
        kind = TaskEventKind::StatusChanged;
    }
    else if (text == "tool_result")
    {
        kind = TaskEventKind::ToolResult;
    }
    else if (text == "completed")
    {
        kind = TaskEventKind::Completed;
    }
    else if (text == "failed")
    {
        kind = TaskEventKind::Failed;
    }
    else if (text == "cancelled")
    {
        kind = TaskEventKind::Cancelled;
    }
    else if (text == "tool_call_started")
    {
        kind = TaskEventKind::ToolCallStarted;
    }
    else if (text == "tool_call_progress")
    {
        kind = TaskEventKind::ToolCallProgress;
    }
    else if (text == "tool_call_finished")
    {
        kind = TaskEventKind::ToolCallFinished;
    }
    else if (text == "agent_process_started")
    {
        kind = TaskEventKind::AgentProcessStarted;
    }
    else if (text == "agent_process_exited")
    {
        kind = TaskEventKind::AgentProcessExited;
    }
    else if (text == "agent_process_crashed")
    {
        kind = TaskEventKind::AgentProcessCrashed;
    }
    else
    {
        return false;
    }
    return true;
}

struct TaskEvent
{
    EventId event_id;
    TaskId task_id;
    TurnId turn_id;
    std::uint64_t sequence = 0;
    TaskEventKind kind = TaskEventKind::StatusChanged;
    std::string payload_json = "{}";
    common::Timestamp created_at{};
};

// A lifecycle fact reported by an executor (for example the bridge) that the
// runtime must still turn into a sequenced durable task event. The reporter
// never chooses the sequence.
struct TaskEventDraft
{
    TaskEventKind kind = TaskEventKind::ToolCallProgress;
    std::string payload_json = "{}";
};

} // namespace klina::domain
