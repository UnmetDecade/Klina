#include "doctest.h"

#include <string>

#include "klina/domain/AgentTask.h"

using klina::domain::IsTerminalTaskStatus;
using klina::domain::TaskEventKind;
using klina::domain::TaskEventKindName;
using klina::domain::TaskStatus;
using klina::domain::TaskStatusName;

TEST_CASE("Task status names are the persisted wire values")
{
    CHECK(std::string(TaskStatusName(TaskStatus::Queued)) == "queued");
    CHECK(std::string(TaskStatusName(TaskStatus::Planning)) == "planning");
    CHECK(std::string(TaskStatusName(TaskStatus::Running)) == "running");
    CHECK(std::string(TaskStatusName(TaskStatus::WaitingForConfirmation))
          == "waiting_for_confirmation");
    CHECK(std::string(TaskStatusName(TaskStatus::Completed)) == "completed");
    CHECK(std::string(TaskStatusName(TaskStatus::Failed)) == "failed");
    CHECK(std::string(TaskStatusName(TaskStatus::Cancelled)) == "cancelled");
    CHECK(std::string(TaskStatusName(TaskStatus::RecoveryRequired))
          == "recovery_required");
}

TEST_CASE("Only terminal task statuses are terminal")
{
    CHECK_FALSE(IsTerminalTaskStatus(TaskStatus::Queued));
    CHECK_FALSE(IsTerminalTaskStatus(TaskStatus::Planning));
    CHECK_FALSE(IsTerminalTaskStatus(TaskStatus::Running));
    CHECK_FALSE(IsTerminalTaskStatus(TaskStatus::WaitingForConfirmation));
    CHECK(IsTerminalTaskStatus(TaskStatus::Completed));
    CHECK(IsTerminalTaskStatus(TaskStatus::Failed));
    CHECK(IsTerminalTaskStatus(TaskStatus::Cancelled));
    CHECK(IsTerminalTaskStatus(TaskStatus::RecoveryRequired));
}

TEST_CASE("Existing task event names remain stable")
{
    CHECK(std::string(TaskEventKindName(TaskEventKind::Accepted)) == "accepted");
    CHECK(std::string(TaskEventKindName(TaskEventKind::StatusChanged))
          == "status_changed");
    CHECK(std::string(TaskEventKindName(TaskEventKind::ToolResult))
          == "tool_result");
    CHECK(std::string(TaskEventKindName(TaskEventKind::Completed))
          == "completed");
    CHECK(std::string(TaskEventKindName(TaskEventKind::Failed)) == "failed");
    CHECK(std::string(TaskEventKindName(TaskEventKind::Cancelled))
          == "cancelled");
    CHECK(std::string(TaskEventKindName(TaskEventKind::ToolCallStarted))
          == "tool_call_started");
    CHECK(std::string(TaskEventKindName(TaskEventKind::ToolCallProgress))
          == "tool_call_progress");
    CHECK(std::string(TaskEventKindName(TaskEventKind::ToolCallFinished))
          == "tool_call_finished");
    CHECK(std::string(TaskEventKindName(TaskEventKind::AgentProcessStarted))
          == "agent_process_started");
    CHECK(std::string(TaskEventKindName(TaskEventKind::AgentProcessExited))
          == "agent_process_exited");
    CHECK(std::string(TaskEventKindName(TaskEventKind::AgentProcessCrashed))
          == "agent_process_crashed");
}
