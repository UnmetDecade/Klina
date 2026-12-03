#include "doctest.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/domain/AgentTask.h"
#include "klina/storage/Migrations.h"
#include "klina/storage/SqliteStores.h"

using klina::common::ErrorCode;
using klina::common::Now;
using klina::common::Uuid;
using klina::domain::AgentTask;
using klina::domain::CorrelationId;
using klina::domain::EventId;
using klina::domain::SessionId;
using klina::domain::TaskEvent;
using klina::domain::TaskEventKind;
using klina::domain::TaskId;
using klina::domain::TaskStatus;
using klina::domain::TurnId;
using klina::storage::SqliteStores;

namespace
{

AgentTask MakeTask()
{
    AgentTask task;
    task.task_id = TaskId(Uuid::Generate());
    task.session_id = SessionId(Uuid::Generate());
    task.turn_id = TurnId(Uuid::Generate());
    task.correlation_id = CorrelationId(Uuid::Generate());
    task.request_text = "turn on the living room light";
    task.status = TaskStatus::Queued;
    task.created_at = Now();
    task.updated_at = task.created_at;
    return task;
}

TaskEvent MakeEvent(const AgentTask& task, std::uint64_t sequence,
                    TaskEventKind kind)
{
    TaskEvent event;
    event.event_id = EventId(Uuid::Generate());
    event.task_id = task.task_id;
    event.turn_id = task.turn_id;
    event.sequence = sequence;
    event.kind = kind;
    event.payload_json = "{}";
    event.created_at = Now();
    return event;
}

} // namespace

TEST_CASE("A fresh database migrates to the current schema version")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    CHECK(stores.Value()->Database()->UserVersion()
          == klina::storage::kSchemaVersion);
}

TEST_CASE("CreateTask writes the task and its accepted event atomically")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    const AgentTask task = MakeTask();
    const TaskEvent accepted =
        MakeEvent(task, 1, TaskEventKind::Accepted);
    REQUIRE(stores.Value()->CreateTask(task, accepted).ok());

    const auto loaded = stores.Value()->FindTask(task.task_id);
    REQUIRE(loaded.has_value());
    CHECK(loaded->status == TaskStatus::Queued);
    CHECK(loaded->request_text == task.request_text);

    const std::vector<TaskEvent> events =
        stores.Value()->ListEvents(task.task_id);
    REQUIRE(events.size() == 1);
    CHECK(events[0].sequence == 1);
    CHECK(events[0].kind == TaskEventKind::Accepted);
}

TEST_CASE("SaveTask appends ordered events and updates the task row")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    AgentTask task = MakeTask();
    REQUIRE(stores.Value()
                ->CreateTask(task, MakeEvent(task, 1, TaskEventKind::Accepted))
                .ok());

    task.status = TaskStatus::Running;
    task.updated_at = Now();
    REQUIRE(stores.Value()
                ->SaveTask(task,
                           MakeEvent(task, 2, TaskEventKind::StatusChanged))
                .ok());

    const auto loaded = stores.Value()->FindTask(task.task_id);
    REQUIRE(loaded.has_value());
    CHECK(loaded->status == TaskStatus::Running);

    const std::vector<TaskEvent> events =
        stores.Value()->ListEvents(task.task_id);
    REQUIRE(events.size() == 2);
    CHECK(events[0].sequence == 1);
    CHECK(events[1].sequence == 2);
    CHECK(events[1].kind == TaskEventKind::StatusChanged);
}

TEST_CASE("Duplicate sequences and duplicate terminal events are rejected")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    AgentTask task = MakeTask();
    REQUIRE(stores.Value()
                ->CreateTask(task, MakeEvent(task, 1, TaskEventKind::Accepted))
                .ok());

    // Sequence 1 is already used by the accepted event.
    const auto duplicate_sequence =
        stores.Value()->SaveTask(task, MakeEvent(task, 1,
                                                 TaskEventKind::StatusChanged));
    CHECK_FALSE(duplicate_sequence.ok());
    CHECK(duplicate_sequence.GetError().code == ErrorCode::Conflict);

    task.status = TaskStatus::Completed;
    task.updated_at = Now();
    REQUIRE(stores.Value()
                ->SaveTask(task, MakeEvent(task, 2, TaskEventKind::Completed))
                .ok());

    // The v5 partial unique index allows only one terminal event per task.
    task.status = TaskStatus::Failed;
    const auto second_terminal =
        stores.Value()->SaveTask(task, MakeEvent(task, 3, TaskEventKind::Failed));
    CHECK_FALSE(second_terminal.ok());
    CHECK(second_terminal.GetError().code == ErrorCode::Conflict);
}

TEST_CASE("ListUnfinished excludes terminal tasks")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    AgentTask running = MakeTask();
    REQUIRE(stores.Value()
                ->CreateTask(running,
                             MakeEvent(running, 1, TaskEventKind::Accepted))
                .ok());
    running.status = TaskStatus::Running;
    REQUIRE(stores.Value()
                ->SaveTask(running,
                           MakeEvent(running, 2, TaskEventKind::StatusChanged))
                .ok());

    AgentTask done = MakeTask();
    done.status = TaskStatus::Completed;
    REQUIRE(stores.Value()
                ->CreateTask(done, MakeEvent(done, 1, TaskEventKind::Accepted))
                .ok());

    const std::vector<AgentTask> unfinished = stores.Value()->ListUnfinished(10);
    REQUIRE(unfinished.size() == 1);
    CHECK(unfinished[0].task_id == running.task_id);
}

TEST_CASE("AppendEvent adds an event without updating the task row")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    AgentTask task = MakeTask();
    REQUIRE(stores.Value()
                ->CreateTask(task, MakeEvent(task, 1, TaskEventKind::Accepted))
                .ok());

    TaskEvent progress = MakeEvent(task, 2, TaskEventKind::ToolResult);
    progress.payload_json = R"({"tool_id":"light","status":"confirmed"})";
    REQUIRE(stores.Value()->AppendEvent(progress).ok());

    const auto loaded = stores.Value()->FindTask(task.task_id);
    REQUIRE(loaded.has_value());
    CHECK(loaded->status == TaskStatus::Queued);

    const std::vector<TaskEvent> events =
        stores.Value()->ListEvents(task.task_id);
    REQUIRE(events.size() == 2);
    CHECK(events[1].sequence == 2);
    CHECK(events[1].kind == TaskEventKind::ToolResult);

    // The same sequence is rejected, not overwritten.
    const auto duplicate = stores.Value()->AppendEvent(progress);
    CHECK_FALSE(duplicate.ok());
    CHECK(duplicate.GetError().code == ErrorCode::Conflict);
}

TEST_CASE("AppendEvent validates payload, task and terminal state")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    AgentTask task = MakeTask();
    REQUIRE(stores.Value()
                ->CreateTask(task, MakeEvent(task, 1, TaskEventKind::Accepted))
                .ok());

    TaskEvent non_object = MakeEvent(task, 2, TaskEventKind::ToolResult);
    non_object.payload_json = "[]";
    const auto invalid = stores.Value()->AppendEvent(non_object);
    CHECK_FALSE(invalid.ok());
    CHECK(invalid.GetError().code == ErrorCode::InvalidArgument);

    TaskEvent oversized = MakeEvent(task, 2, TaskEventKind::ToolResult);
    oversized.payload_json =
        std::string("{\"v\":\"") + std::string(9 * 1024, 'x') + "\"}";
    const auto too_large = stores.Value()->AppendEvent(oversized);
    CHECK_FALSE(too_large.ok());
    CHECK(too_large.GetError().code == ErrorCode::InvalidArgument);

    AgentTask missing = MakeTask();
    const auto unknown =
        stores.Value()->AppendEvent(MakeEvent(missing, 1,
                                              TaskEventKind::ToolResult));
    CHECK_FALSE(unknown.ok());
    CHECK(unknown.GetError().code == ErrorCode::NotFound);

    task.status = TaskStatus::Completed;
    task.updated_at = Now();
    REQUIRE(stores.Value()
                ->SaveTask(task, MakeEvent(task, 2, TaskEventKind::Completed))
                .ok());
    const auto after_terminal =
        stores.Value()->AppendEvent(MakeEvent(task, 3,
                                              TaskEventKind::ToolResult));
    CHECK_FALSE(after_terminal.ok());
    CHECK(after_terminal.GetError().code == ErrorCode::Conflict);
}

TEST_CASE("A file-backed store survives reopen")
{
    const std::filesystem::path path =
        std::filesystem::temp_directory_path()
        / ("klina-test-" + Uuid::Generate().ToString() + ".db");
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + "-wal");
    std::filesystem::remove(path.string() + "-shm");

    AgentTask task = MakeTask();
    {
        auto stores = SqliteStores::Open(path.string());
        REQUIRE(stores.ok());
        REQUIRE(stores.Value()
                    ->CreateTask(task,
                                 MakeEvent(task, 1, TaskEventKind::Accepted))
                    .ok());
    }
    {
        auto stores = SqliteStores::Open(path.string());
        REQUIRE(stores.ok());
        const auto loaded = stores.Value()->FindTask(task.task_id);
        REQUIRE(loaded.has_value());
        CHECK(loaded->request_text == task.request_text);
        CHECK(stores.Value()->Database()->UserVersion()
              == klina::storage::kSchemaVersion);
    }

    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + "-wal");
    std::filesystem::remove(path.string() + "-shm");
}

TEST_CASE("A v5 memory table migrates to v6 without losing history")
{
    const Uuid owner = Uuid::Generate();
    const Uuid approved_id = Uuid::Generate();
    const Uuid pending_id = Uuid::Generate();
    const auto path = std::filesystem::temp_directory_path()
        / ("klina-v5-" + Uuid::Generate().ToString() + ".db");

    {
        auto legacy = klina::storage::SqliteDatabase::Open(path.string());
        REQUIRE(legacy.ok());
        REQUIRE(legacy.Value()
                    ->Exec(R"sql(
CREATE TABLE memory_records (
    memory_id TEXT PRIMARY KEY NOT NULL,
    owner_id TEXT NOT NULL,
    kind INTEGER NOT NULL,
    key TEXT NOT NULL,
    value TEXT NOT NULL,
    user_approved INTEGER NOT NULL,
    created_at INTEGER NOT NULL,
    expires_at INTEGER NOT NULL
);
CREATE INDEX memory_by_owner ON memory_records (owner_id, created_at);
-- v7 keyset indexes touch these tables, so a v5 fixture that claims to be a
-- full database must at least provide the indexed columns. No rows are read.
CREATE TABLE audit_logs (audit_id TEXT, created_at INTEGER);
CREATE TABLE command_records (id TEXT, created_at INTEGER);
CREATE TABLE agent_tasks (task_id TEXT, created_at INTEGER);
CREATE TABLE agent_events (event_id TEXT, kind TEXT, created_at INTEGER);
)sql")
                    .ok());
        REQUIRE(legacy.Value()
                    ->Exec("INSERT INTO memory_records VALUES ('"
                           + approved_id.ToString() + "', '"
                           + owner.ToString()
                           + "', 0, 'light.brightness', '40', 1, 1000, 0);")
                    .ok());
        REQUIRE(legacy.Value()
                    ->Exec("INSERT INTO memory_records VALUES ('"
                           + pending_id.ToString() + "', '"
                           + owner.ToString()
                           + "', 1, 'draft.idea', 'later', 0, 2000, 0);")
                    .ok());
        REQUIRE(legacy.Value()->SetUserVersion(5).ok());
    }

    auto stores = SqliteStores::Open(path.string());
    REQUIRE(stores.ok());
    CHECK(stores.Value()->Database()->UserVersion()
          == klina::storage::kSchemaVersion);

    const auto rows = stores.Value()->ListByOwner(
        klina::domain::PrincipalId(owner), 10);
    REQUIRE(rows.size() == 2);

    std::optional<klina::domain::MemoryRecord> approved;
    std::optional<klina::domain::MemoryRecord> pending;
    for (const auto& row : rows)
    {
        if (row.memory_id.Value() == approved_id)
        {
            approved = row;
        }
        if (row.memory_id.Value() == pending_id)
        {
            pending = row;
        }
    }
    REQUIRE(approved.has_value());
    REQUIRE(pending.has_value());
    CHECK(approved->key == "light.brightness");
    CHECK(approved->value == "40");
    CHECK(approved->user_approved);
    CHECK(approved->validation_status
          == klina::domain::MemoryValidation::Verified);
    CHECK(approved->source_type == klina::domain::MemorySource::UserExplicit);
    CHECK(approved->updated_at == approved->created_at);
    CHECK(approved->version == 1);
    CHECK(approved->supersedes.IsNil());
    CHECK(approved->legacy);
    CHECK(pending->validation_status
          == klina::domain::MemoryValidation::Unverified);
    CHECK(pending->legacy);

    // The new identity index exists; opening the same file twice proves the
    // migration is idempotent rather than destructive.
    auto again = SqliteStores::Open(path.string());
    REQUIRE(again.ok());
    CHECK(again.Value()->Database()->UserVersion()
          == klina::storage::kSchemaVersion);
    CHECK(again.Value()->ListByOwner(klina::domain::PrincipalId(owner), 10)
              .size()
          == 2);

    std::filesystem::remove(path);
}
