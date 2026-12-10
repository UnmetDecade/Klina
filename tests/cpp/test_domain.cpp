#include "doctest.h"

#include <chrono>
#include <string>

#include "klina/domain/AgentTask.h"
#include "klina/domain/Cancellation.h"

using klina::domain::CancellationToken;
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

TEST_CASE("Cancellation tokens stop polling without claiming a rollback")
{
    CancellationToken token;
    CHECK_FALSE(token.IsCancellationRequested());
    CHECK_FALSE(token.StopRequested());
    CHECK_FALSE(token.SleepFor(std::chrono::milliseconds(10)));

    token.Request();
    CHECK(token.IsCancellationRequested());
    CHECK(token.StopRequested());
    // An already-cancelled token never sleeps the full interval.
    const auto started = std::chrono::steady_clock::now();
    CHECK(token.SleepFor(std::chrono::seconds(5)));
    CHECK(std::chrono::steady_clock::now() - started
          < std::chrono::seconds(1));

    // A deadline is an independent stop signal derived from the clock.
    CancellationToken limited;
    CHECK_FALSE(limited.HasDeadline());
    limited.SetDeadline(std::chrono::steady_clock::now()
                        - std::chrono::milliseconds(1));
    CHECK(limited.HasDeadline());
    CHECK(limited.IsDeadlineExceeded());
    CHECK(limited.StopRequested());
    CHECK_FALSE(limited.IsCancellationRequested());
}
