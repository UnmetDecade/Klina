#include "doctest.h"

#include <sqlite3.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <unistd.h>

#include "klina/common/Health.h"
#include "klina/common/Json.h"
#include "klina/common/Uuid.h"
#include "klina/console/ConsoleQueries.h"
#include "klina/domain/AgentTask.h"
#include "klina/storage/SqliteStores.h"

using klina::common::HealthComponent;
using klina::common::HealthSnapshot;
using klina::common::HealthStatus;
using klina::common::JsonValue;
using klina::common::Timestamp;
using klina::common::Uuid;
using klina::console::ConsoleEnvironment;
using klina::console::ConsoleQueries;
using klina::storage::SqliteStores;

namespace
{

struct Fixture
{
    std::filesystem::path root;
    std::string database_path;
    std::string runtime_dir;
    std::shared_ptr<SqliteStores> store;
    std::shared_ptr<ConsoleQueries> queries;

    Fixture()
    {
        root = std::filesystem::temp_directory_path()
            / ("klina-console-health-" + Uuid::Generate().ToString());
        std::filesystem::create_directories(root / "runtime");
        database_path = (root / "klina.db").string();
        runtime_dir = (root / "runtime").string();
        auto opened = SqliteStores::Open(database_path);
        REQUIRE(opened.ok());
        store = opened.Value();
        auto read_only = ConsoleQueries::OpenReadOnly(database_path);
        REQUIRE(read_only.ok());
        queries = read_only.Value();
    }

    ~Fixture()
    {
        queries.reset();
        store.reset();
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }

    ConsoleEnvironment Environment() const
    {
        ConsoleEnvironment environment;
        environment.database_path = database_path;
        environment.runtime_dir = runtime_dir;
        return environment;
    }

    // Fixture rows are inserted through a short-lived writable connection so
    // the tests exercise the same schema the daemon migrates.
    void Exec(const std::string& sql) const
    {
        sqlite3* database = nullptr;
        REQUIRE(sqlite3_open(database_path.c_str(), &database) == SQLITE_OK);
        char* message = nullptr;
        const int rc = sqlite3_exec(database, sql.c_str(), nullptr, nullptr,
                                    &message);
        const std::string detail = message == nullptr ? "" : message;
        sqlite3_free(message);
        sqlite3_close(database);
        INFO(detail);
        REQUIRE(rc == SQLITE_OK);
    }

    JsonValue Health() const
    {
        const auto document = queries->Health(Environment());
        REQUIRE(document.ok());
        JsonValue parsed;
        REQUIRE(JsonValue::TryParse(document.Value(), parsed));
        REQUIRE(parsed.IsObject());
        return parsed;
    }

    void WriteSnapshot(HealthStatus status, Timestamp checked_at) const
    {
        HealthSnapshot snapshot;
        snapshot.process = "daemon";
        snapshot.pid = static_cast<int>(::getpid());
        snapshot.started_at = checked_at - std::chrono::minutes(1);
        snapshot.checked_at = checked_at;
        snapshot.last_success_at = checked_at;
        snapshot.status = status;
        snapshot.source = "unit-test";
        snapshot.ttl_seconds = 15;
        HealthComponent component;
        component.name = "storage";
        component.status = status;
        component.checked_at = checked_at;
        snapshot.components.push_back(component);
        REQUIRE(klina::common::WriteHealthSnapshot(runtime_dir, snapshot).ok());
    }
};

const JsonValue& Process(const JsonValue& health, const char* name)
{
    const JsonValue* processes = health.Find("processes");
    REQUIRE(processes != nullptr);
    const JsonValue* process = processes->Find(name);
    REQUIRE(process != nullptr);
    return *process;
}

} // namespace

TEST_CASE("Health reports every process as unknown without snapshots")
{
    Fixture fixture;
    const JsonValue health = fixture.Health();

    CHECK(health.StringOr("status", "") == "unknown");
    for (const char* name : {"daemon", "desktop", "bridge", "tts"})
    {
        const JsonValue& process = Process(health, name);
        CHECK(process.StringOr("status", "") == "unknown");
        CHECK_FALSE(process.BoolOr("trusted", true));
        CHECK(process.StringOr("reason", "") == "missing");
    }
    const JsonValue* database = health.Find("database");
    REQUIRE(database != nullptr);
    CHECK(database->StringOr("status", "") == "healthy");
    CHECK(database->IntOr("schema_version", -1) >= 6);
    const JsonValue* memory = health.Find("memory");
    REQUIRE(memory != nullptr);
    CHECK(memory->StringOr("status", "") == "healthy");
}

TEST_CASE("A fresh process snapshot is trusted but other processes stay unknown")
{
    Fixture fixture;
    fixture.WriteSnapshot(HealthStatus::Healthy, klina::common::Now());
    const JsonValue health = fixture.Health();

    const JsonValue& daemon = Process(health, "daemon");
    CHECK(daemon.StringOr("status", "") == "healthy");
    CHECK(daemon.BoolOr("trusted", false));
    CHECK(daemon.IntOr("pid", 0) == static_cast<int>(::getpid()));
    const JsonValue* components = daemon.Find("components");
    REQUIRE(components != nullptr);
    REQUIRE(components->IsArray());
    REQUIRE(components->Items().size() == 1);
    CHECK(components->Items()[0].StringOr("name", "") == "storage");

    // A healthy daemon does not make the whole runtime healthy: the desktop
    // and bridge have not reported anything, so they remain unknown.
    CHECK(health.StringOr("status", "") == "unknown");
    CHECK(Process(health, "desktop").StringOr("status", "") == "unknown");
}

TEST_CASE("A stale snapshot is unknown and never reuses its healthy status")
{
    Fixture fixture;
    fixture.WriteSnapshot(HealthStatus::Healthy,
                          klina::common::Now()
                              - std::chrono::minutes(5));
    const JsonValue health = fixture.Health();

    const JsonValue& daemon = Process(health, "daemon");
    CHECK(daemon.StringOr("status", "") == "unknown");
    CHECK_FALSE(daemon.BoolOr("trusted", true));
    CHECK(daemon.StringOr("reason", "") == "expired");
    CHECK(daemon.Find("components") != nullptr);
    REQUIRE(daemon.Find("components")->IsArray());
    CHECK(daemon.Find("components")->Items().empty());
    CHECK(health.StringOr("status", "") == "unknown");
}

TEST_CASE("Recovery-required tasks degrade the runtime health")
{
    Fixture fixture;
    klina::domain::AgentTask task;
    task.task_id = klina::domain::TaskId(Uuid::Generate());
    task.session_id = klina::domain::SessionId(Uuid::Generate());
    task.turn_id = klina::domain::TurnId(Uuid::Generate());
    task.correlation_id = klina::domain::CorrelationId(Uuid::Generate());
    task.request_text = "recovered task";
    task.status = klina::domain::TaskStatus::RecoveryRequired;
    task.created_at = klina::common::Now();
    task.updated_at = task.created_at;
    klina::domain::TaskEvent accepted;
    accepted.event_id = klina::domain::EventId(Uuid::Generate());
    accepted.task_id = task.task_id;
    accepted.turn_id = task.turn_id;
    accepted.kind = klina::domain::TaskEventKind::Accepted;
    accepted.created_at = task.created_at;
    REQUIRE(fixture.store->CreateTask(task, accepted).ok());

    const JsonValue health = fixture.Health();
    const JsonValue* tasks = health.Find("tasks");
    REQUIRE(tasks != nullptr);
    CHECK(tasks->StringOr("status", "") == "degraded");
    CHECK(tasks->IntOr("recovery_required", 0) == 1);
    CHECK(health.StringOr("status", "") == "degraded");
}

TEST_CASE("Test Center lists valid reports and flags malformed ones")
{
    Fixture fixture;
    const std::filesystem::path directory =
        std::filesystem::path(fixture.runtime_dir) / "test-reports";
    std::filesystem::create_directories(directory);
    {
        std::ofstream report(directory / "20261202T160000.json");
        report << R"JSON({
  "schema": "klina.test-report.v1",
  "created_at": "2026-12-02T16:00:00Z",
  "status": "passed",
  "environment": {
    "os": "macOS 27",
    "arch": "arm64",
    "compiler": "AppleClang",
    "cmake": "3.31"
  },
  "suites": [
    {"name": "ctest", "status": "passed", "total": 26, "passed": 26,
     "failed": 0, "skipped": 0, "not_available": 0}
  ],
  "commands": ["ctest --test-dir build-super --output-on-failure"],
  "failures": []
})JSON";
    }
    {
        std::ofstream report(directory / "broken.json");
        report << R"JSON({"schema": "something.else.v1"})JSON";
    }

    const auto result = ConsoleQueries::TestReports(fixture.Environment(), 10);
    REQUIRE(result.ok());
    const JsonValue document = JsonValue::Parse(result.Value());
    CHECK(document.StringOr("schema", "")
          == "klina.test-report-list.v1");
    CHECK(document.BoolOr("available", false));
    CHECK(document.IntOr("count", 0) == 2);

    const JsonValue* reports = document.Find("reports");
    REQUIRE(reports != nullptr);
    REQUIRE(reports->IsArray());
    REQUIRE(reports->Items().size() == 2);

    // The malformed file is listed with a reason, never as passed.
    const JsonValue* valid = nullptr;
    const JsonValue* broken = nullptr;
    for (const JsonValue& item : reports->Items())
    {
        if (item.StringOr("file", "") == "20261202T160000.json")
        {
            valid = &item;
        }
        if (item.StringOr("file", "") == "broken.json")
        {
            broken = &item;
        }
    }
    REQUIRE(valid != nullptr);
    REQUIRE(broken != nullptr);
    CHECK(valid->BoolOr("valid", false));
    CHECK(valid->StringOr("status", "") == "passed");
    const JsonValue* suites = valid->Find("suites");
    REQUIRE(suites != nullptr);
    REQUIRE(suites->IsArray());
    CHECK(suites->Items()[0].IntOr("total", 0) == 26);

    CHECK_FALSE(broken->BoolOr("valid", true));
    CHECK(broken->StringOr("reason", "") == "schema_mismatch");
}

TEST_CASE("Test Center reports a missing report directory as unavailable")
{
    Fixture fixture;
    const auto result = ConsoleQueries::TestReports(fixture.Environment(), 10);
    REQUIRE(result.ok());
    const JsonValue document = JsonValue::Parse(result.Value());
    CHECK_FALSE(document.BoolOr("available", true));
    CHECK(document.StringOr("reason", "") == "report_directory_missing");
    CHECK(document.IntOr("count", -1) == 0);
}

TEST_CASE("Task history pages with a keyset cursor")
{
    Fixture fixture;
    fixture.Exec(
        "INSERT INTO agent_tasks (task_id, session_id, correlation_id, "
        "request_text, agent_id, status, attempts, result_json, error_code, "
        "error_message, created_at, updated_at, turn_id, selection) VALUES "
        "('task-1','s-1','c','first','agent',4,0,'{}','','',1000,1000,'t',''),"
        "('task-2','s-1','c','second','agent',4,0,'{}','','',2000,2000,'t',''),"
        "('task-3','s-1','c','third','agent',4,0,'{}','','',3000,3000,'t',''),"
        "('task-4','s-1','c','fourth','agent',4,0,'{}','','',4000,4000,'t',''),"
        "('task-5','s-1','c','fifth','agent',4,0,'{}','','',5000,5000,'t','');");

    klina::console::ListOptions first;
    first.limit = 2;
    const auto page_one = fixture.queries->Tasks(first);
    REQUIRE(page_one.ok());
    const JsonValue first_page = JsonValue::Parse(page_one.Value());
    REQUIRE(first_page.Find("items") != nullptr);
    REQUIRE(first_page.Find("items")->Items().size() == 2);
    CHECK(first_page.Find("items")->Items()[0].StringOr("task_id", "")
          == "task-5");
    CHECK(first_page.Find("items")->Items()[1].StringOr("task_id", "")
          == "task-4");
    const JsonValue* page = first_page.Find("page");
    REQUIRE(page != nullptr);
    CHECK(page->BoolOr("has_more", false));
    const std::string cursor = page->StringOr("next_cursor", "");
    REQUIRE_FALSE(cursor.empty());
    CHECK(first_page.StringOr("index_status", "") == "ok");

    klina::console::ListOptions second;
    second.limit = 2;
    second.cursor = cursor;
    const auto page_two = fixture.queries->Tasks(second);
    REQUIRE(page_two.ok());
    const JsonValue second_page = JsonValue::Parse(page_two.Value());
    REQUIRE(second_page.Find("items")->Items().size() == 2);
    CHECK(second_page.Find("items")->Items()[0].StringOr("task_id", "")
          == "task-3");
    CHECK(second_page.Find("items")->Items()[1].StringOr("task_id", "")
          == "task-2");

    klina::console::ListOptions third;
    third.limit = 2;
    third.cursor = second_page.Find("page")->StringOr("next_cursor", "");
    const auto page_three = fixture.queries->Tasks(third);
    REQUIRE(page_three.ok());
    const JsonValue third_page = JsonValue::Parse(page_three.Value());
    REQUIRE(third_page.Find("items")->Items().size() == 1);
    CHECK(third_page.Find("items")->Items()[0].StringOr("task_id", "")
          == "task-1");
    CHECK_FALSE(third_page.Find("page")->BoolOr("has_more", true));
}

TEST_CASE("Task history rejects an unknown status and reports filters")
{
    Fixture fixture;
    fixture.Exec(
        "INSERT INTO agent_tasks (task_id, session_id, correlation_id, "
        "request_text, agent_id, status, attempts, result_json, error_code, "
        "error_message, created_at, updated_at, turn_id, selection) VALUES "
        "('done','s-1','c','ok','agent',4,0,'{}','','',1000,1000,'t',''),"
        "('bad','s-1','c','no','agent',5,0,'{}','','',2000,2000,'t','');");

    klina::console::ListOptions invalid;
    invalid.status = "not-a-status";
    const auto rejected = fixture.queries->Tasks(invalid);
    CHECK_FALSE(rejected.ok());
    CHECK(rejected.GetError().code
          == klina::common::ErrorCode::InvalidArgument);

    klina::console::ListOptions filtered;
    filtered.status = "failed";
    filtered.agent_id = "agent";
    const auto result = fixture.queries->Tasks(filtered);
    REQUIRE(result.ok());
    const JsonValue document = JsonValue::Parse(result.Value());
    REQUIRE(document.Find("items")->Items().size() == 1);
    CHECK(document.Find("items")->Items()[0].StringOr("task_id", "")
          == "bad");
}

TEST_CASE("Tool calls pair started and finished events by id")
{
    Fixture fixture;
    fixture.Exec(
        "INSERT INTO agent_tasks (task_id, session_id, correlation_id, "
        "request_text, agent_id, status, attempts, result_json, error_code, "
        "error_message, created_at, updated_at, turn_id, selection) VALUES "
        "('task-1','s-1','c','run','agent',2,0,'{}','','',1000,1000,'t','');"
        "INSERT INTO agent_events (event_id, task_id, sequence, kind, "
        "payload_json, created_at, turn_id) VALUES "
        "('e1','task-1',1,'tool_call_started',"
        "'{\"tool\":\"look\",\"tool_call_id\":\"call-1\",\"started_at\":1000}',"
        "1000,'t'),"
        "('e2','task-1',2,'tool_call_finished',"
        "'{\"tool\":\"look\",\"tool_call_id\":\"call-1\",\"duration_ms\":12.5,"
        "\"result_bytes\":42,\"outcome\":\"succeeded\",\"finished_at\":1200}',"
        "1200,'t');");

    klina::console::ListOptions options;
    options.task_id = "task-1";
    const auto result = fixture.queries->ToolCalls(options);
    REQUIRE(result.ok());
    const JsonValue document = JsonValue::Parse(result.Value());
    REQUIRE(document.Find("items") != nullptr);
    REQUIRE(document.Find("items")->Items().size() == 1);
    const JsonValue& item = document.Find("items")->Items()[0];
    CHECK(item.StringOr("tool_call_id", "") == "call-1");
    CHECK(item.StringOr("tool_id", "") == "look");
    CHECK(item.StringOr("outcome", "") == "succeeded");
    CHECK(item.IntOr("result_bytes", 0) == 42);
    CHECK(item.IntOr("finished_at", 0) == 1200);
    CHECK(document.StringOr("derived_from", "") == "agent_events");
    CHECK(document.StringOr("index_status", "") == "ok");

    options.tool_id = "other";
    const auto mismatch = fixture.queries->ToolCalls(options);
    REQUIRE(mismatch.ok());
    const JsonValue empty = JsonValue::Parse(mismatch.Value());
    CHECK(empty.Find("items")->Items().empty());
}

TEST_CASE("History queries use the v7 keyset indexes")
{
    Fixture fixture;
    fixture.Exec(
        "INSERT INTO agent_tasks (task_id, session_id, correlation_id, "
        "request_text, agent_id, status, attempts, result_json, error_code, "
        "error_message, created_at, updated_at, turn_id, selection) VALUES "
        "('task-1','s-1','c','run','agent',2,0,'{}','','',1000,1000,'t','');"
        "INSERT INTO agent_events (event_id, task_id, sequence, kind, "
        "payload_json, created_at, turn_id) VALUES "
        "('e1','task-1',1,'tool_call_started',"
        "'{\"tool\":\"look\",\"tool_call_id\":\"call-1\"}',1000,'t');");

    const auto plan = [&](const std::string& sql) {
        sqlite3* database = nullptr;
        REQUIRE(sqlite3_open(fixture.database_path.c_str(), &database)
                == SQLITE_OK);
        sqlite3_stmt* statement = nullptr;
        REQUIRE(sqlite3_prepare_v2(database, sql.c_str(), -1, &statement,
                                   nullptr)
                == SQLITE_OK);
        std::string details;
        while (sqlite3_step(statement) == SQLITE_ROW)
        {
            const unsigned char* text = sqlite3_column_text(statement, 3);
            if (text != nullptr)
            {
                details += reinterpret_cast<const char*>(text);
                details += "\n";
            }
        }
        sqlite3_finalize(statement);
        sqlite3_close(database);
        return details;
    };

    const std::string tasks = plan(
        "EXPLAIN QUERY PLAN SELECT task_id FROM agent_tasks "
        "ORDER BY created_at DESC, task_id DESC LIMIT 26;");
    CHECK(tasks.find("agent_tasks_by_created") != std::string::npos);

    const std::string events = plan(
        "EXPLAIN QUERY PLAN SELECT event_id FROM agent_events "
        "WHERE kind = 'tool_call_started' "
        "ORDER BY created_at DESC, event_id DESC LIMIT 26;");
    CHECK(events.find("agent_events_by_kind_created") != std::string::npos);
}

TEST_CASE("Task history pages 2,000 rows without duplicates or gaps")
{
    Fixture fixture;
    std::string sql =
        "INSERT INTO agent_tasks (task_id, session_id, correlation_id, "
        "request_text, agent_id, status, attempts, result_json, error_code, "
        "error_message, created_at, updated_at, turn_id, selection) VALUES ";
    for (int i = 0; i < 2000; ++i)
    {
        if (i > 0)
        {
            sql += ",";
        }
        // Two rows share each timestamp so the (created_at, id) tie-break is
        // exercised on every page boundary.
        sql += "('task-" + std::to_string(i) + "','s-1','c','request-"
            + std::to_string(i) + "','agent',4,0,'{}','','',"
            + std::to_string(1000 + i / 2) + ","
            + std::to_string(1000 + i / 2) + ",'t','')";
    }
    sql += ";";
    fixture.Exec(sql);

    std::set<std::string> seen;
    klina::console::ListOptions options;
    options.limit = 200;
    std::string cursor;
    int pages = 0;
    bool more = true;
    while (more)
    {
        options.cursor = cursor;
        const auto result = fixture.queries->Tasks(options);
        REQUIRE(result.ok());
        const JsonValue document = JsonValue::Parse(result.Value());
        const JsonValue* items = document.Find("items");
        REQUIRE(items != nullptr);
        CHECK(items->Items().size() <= 200);
        for (const JsonValue& item : items->Items())
        {
            const std::string id = item.StringOr("task_id", "");
            REQUIRE_FALSE(id.empty());
            CHECK(seen.insert(id).second);
        }
        const JsonValue* page = document.Find("page");
        REQUIRE(page != nullptr);
        more = page->BoolOr("has_more", false);
        cursor = page->StringOr("next_cursor", "");
        if (more)
        {
            REQUIRE_FALSE(cursor.empty());
        }
        ++pages;
        REQUIRE(pages < 20);
    }
    CHECK(seen.size() == 2000);
    CHECK(pages == 10);
}

TEST_CASE("History lists clamp limits and reject malformed cursors")
{
    Fixture fixture;
    std::string sql =
        "INSERT INTO agent_tasks (task_id, session_id, correlation_id, "
        "request_text, agent_id, status, attempts, result_json, error_code, "
        "error_message, created_at, updated_at, turn_id, selection) VALUES ";
    for (int i = 0; i < 260; ++i)
    {
        if (i > 0)
        {
            sql += ",";
        }
        sql += "('task-" + std::to_string(i) + "','s-1','c','request-"
            + std::to_string(i) + "','agent',4,0,'{}','','',"
            + std::to_string(1000 + i) + ","
            + std::to_string(1000 + i) + ",'t','')";
    }
    sql += ";";
    fixture.Exec(sql);

    klina::console::ListOptions huge;
    huge.limit = 100000;
    const auto clamped = fixture.queries->Tasks(huge);
    REQUIRE(clamped.ok());
    const JsonValue clamped_document = JsonValue::Parse(clamped.Value());
    CHECK(clamped_document.Find("page")->IntOr("limit", 0) == 200);
    CHECK(clamped_document.Find("items")->Items().size() == 200);

    klina::console::ListOptions malformed;
    malformed.cursor = "not-base64-cursor";
    const auto rejected = fixture.queries->Tasks(malformed);
    CHECK_FALSE(rejected.ok());
    CHECK(rejected.GetError().code
          == klina::common::ErrorCode::InvalidArgument);

    klina::console::ListOptions injection;
    injection.q = "' OR 1=1 --";
    const auto escaped = fixture.queries->Tasks(injection);
    REQUIRE(escaped.ok());
    const JsonValue escaped_document = JsonValue::Parse(escaped.Value());
    CHECK(escaped_document.Find("items")->Items().empty());

    klina::console::ListOptions long_query;
    long_query.q = std::string(5000, 'x');
    const auto long_result = fixture.queries->Tasks(long_query);
    REQUIRE(long_result.ok());
    const JsonValue long_document = JsonValue::Parse(long_result.Value());
    CHECK(long_document.Find("items")->Items().empty());
}

TEST_CASE("Sessions, audit and memory page with keyset cursors")
{
    Fixture fixture;
    std::string sessions =
        "INSERT INTO sessions (session_id, title, created_at, updated_at) "
        "VALUES ";
    for (int i = 0; i < 120; ++i)
    {
        if (i > 0)
        {
            sessions += ",";
        }
        sessions += "('session-" + std::to_string(i) + "','title-"
            + std::to_string(i) + "'," + std::to_string(1000 + i) + ","
            + std::to_string(1000 + i) + ")";
    }
    sessions += ";";
    fixture.Exec(sessions);

    std::string audit =
        "INSERT INTO audit_logs (audit_id, phase, command_record_id, "
        "attempt_id, tool_call_id, idempotency_key, submission_id, "
        "principal_id, task_id, correlation_id, tool_id, summary, detail, "
        "created_at) VALUES ";
    for (int i = 0; i < 90; ++i)
    {
        if (i > 0)
        {
            audit += ",";
        }
        audit += "('audit-" + std::to_string(i) + "',1,'cmd-"
            + std::to_string(i) + "','attempt','call','key-" + std::to_string(i)
            + "','sub','principal','task','corr','look','summary','',"
            + std::to_string(1000 + i / 2) + ")";
    }
    audit += ";";
    fixture.Exec(audit);

    std::string memories =
        "INSERT INTO memory_records (memory_id, owner_id, kind, key, value, "
        "user_approved, created_at, expires_at) VALUES ";
    for (int i = 0; i < 90; ++i)
    {
        if (i > 0)
        {
            memories += ",";
        }
        memories += "('memory-" + std::to_string(i) + "','owner',1,'key-"
            + std::to_string(i) + "','value',1,"
            + std::to_string(1000 + i / 2) + ",0)";
    }
    memories += ";";
    fixture.Exec(memories);

    const auto page_through = [&fixture](auto query,
                                         const char* id_field) {
        klina::console::ListOptions options;
        options.limit = 30;
        std::set<std::string> seen;
        std::string cursor;
        bool more = true;
        while (more)
        {
            options.cursor = cursor;
            const auto result = (fixture.queries.get()->*query)(options);
            REQUIRE(result.ok());
            const JsonValue document = JsonValue::Parse(result.Value());
            const JsonValue* items = document.Find("items");
            REQUIRE(items != nullptr);
            for (const JsonValue& item : items->Items())
            {
                CHECK(seen.insert(item.StringOr(id_field, "")).second);
            }
            const JsonValue* page = document.Find("page");
            REQUIRE(page != nullptr);
            more = page->BoolOr("has_more", false);
            cursor = page->StringOr("next_cursor", "");
        }
        return seen;
    };

    CHECK(page_through(&ConsoleQueries::Sessions, "session_id").size() == 120);
    CHECK(page_through(&ConsoleQueries::Audit, "audit_id").size() == 90);
    CHECK(page_through(&ConsoleQueries::Memories, "memory_id").size() == 90);
}
