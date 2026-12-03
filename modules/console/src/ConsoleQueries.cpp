// Read-only SQLite projection used by the local web console. Every statement
// is a SELECT/PRAGMA on a connection opened with SQLITE_OPEN_READONLY and
// PRAGMA query_only, so the console can never mutate daemon state.

#include "klina/console/ConsoleQueries.h"

#include <sqlite3.h>

#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "klina/common/Health.h"
#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/Conversation.h"
#include "klina/domain/Memory.h"
#include "klina/security/Audit.h"
#include "klina/security/CommandJournal.h"

namespace klina::console
{

namespace
{

using common::JsonValue;
using Array = common::JsonValue::Array;
using Object = common::JsonValue::Object;
using common::Timestamp;
using common::UnixMillis;

common::Error DatabaseError(sqlite3* database, const std::string& what)
{
    const char* message =
        database == nullptr ? "database is not open" : sqlite3_errmsg(database);
    return common::MakeError(common::ErrorCode::Internal,
                             what + ": " + std::string(message));
}

// Owns one prepared statement; a failed prepare reports through `error`.
class Statement
{
public:
    Statement(sqlite3* database, const char* sql, common::Error* error)
        : m_Database(database)
    {
        if (sqlite3_prepare_v2(database, sql, -1, &m_Statement, nullptr)
            != SQLITE_OK)
        {
            if (error != nullptr)
            {
                *error = DatabaseError(database, "prepare failed");
            }
        }
    }

    ~Statement()
    {
        if (m_Statement != nullptr)
        {
            sqlite3_finalize(m_Statement);
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    bool ok() const { return m_Statement != nullptr; }
    sqlite3_stmt* get() const { return m_Statement; }

    void BindText(int index, const std::string& value)
    {
        sqlite3_bind_text(m_Statement, index, value.c_str(),
                          static_cast<int>(value.size()), SQLITE_TRANSIENT);
    }

    void BindInt64(int index, std::int64_t value)
    {
        sqlite3_bind_int64(m_Statement, index, value);
    }

    // Returns true for a row; false for done or error.
    bool Step() { return sqlite3_step(m_Statement) == SQLITE_ROW; }

    common::Result<void> Finish()
    {
        const int rc = sqlite3_step(m_Statement);
        if (rc == SQLITE_DONE)
        {
            return common::Result<void>::Ok();
        }
        return common::Result<void>::Err(
            DatabaseError(m_Database, "query failed"));
    }

private:
    sqlite3* m_Database = nullptr;
    sqlite3_stmt* m_Statement = nullptr;
};

std::string Text(sqlite3_stmt* row, int column)
{
    const unsigned char* text = sqlite3_column_text(row, column);
    return text == nullptr ? std::string()
                           : std::string(reinterpret_cast<const char*>(text));
}

std::int64_t Integer(sqlite3_stmt* row, int column)
{
    return sqlite3_column_int64(row, column);
}

bool Flag(sqlite3_stmt* row, int column)
{
    return sqlite3_column_int(row, column) != 0;
}

bool TableExists(sqlite3* database, const char* name)
{
    common::Error error;
    Statement statement(
        database,
        "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?;",
        &error);
    if (!statement.ok())
    {
        return false;
    }
    statement.BindText(1, name);
    if (statement.Step())
    {
        return true;
    }
    return false;
}

// -1 means the table is not there yet (an older or empty database).
std::int64_t CountRows(sqlite3* database, const char* table,
                       const char* sql)
{
    if (!TableExists(database, table))
    {
        return -1;
    }
    common::Error error;
    Statement statement(database, sql, &error);
    if (!statement.ok() || !statement.Step())
    {
        return -1;
    }
    return Integer(statement.get(), 0);
}

// {name: count} distribution for an integer status column.
JsonValue Distribution(sqlite3* database, const char* table,
                       const char* sql, const char* (*name)(int))
{
    Object out;
    if (!TableExists(database, table))
    {
        return JsonValue(std::move(out));
    }
    common::Error error;
    Statement statement(database, sql, &error);
    if (!statement.ok())
    {
        return JsonValue(std::move(out));
    }
    while (statement.Step())
    {
        const std::string key = name(static_cast<int>(Integer(statement.get(), 0)));
        out[key] = JsonValue(Integer(statement.get(), 1));
    }
    return JsonValue(std::move(out));
}

const char* TaskStatusName(int value)
{
    if (value < 0 || value > static_cast<int>(domain::TaskStatus::RecoveryRequired))
    {
        return "unknown";
    }
    return domain::TaskStatusName(static_cast<domain::TaskStatus>(value));
}

const char* CommandStateName(int value)
{
    if (value < 0 || value > static_cast<int>(security::CommandState::RecoveryRequired))
    {
        return "unknown";
    }
    return security::CommandStateName(static_cast<security::CommandState>(value));
}

const char* AuditPhaseName(int value)
{
    if (value == static_cast<int>(security::AuditPhase::Prepared))
    {
        return "prepared";
    }
    if (value == static_cast<int>(security::AuditPhase::Result))
    {
        return "result";
    }
    return "unknown";
}

const char* AttemptStateName(int value)
{
    if (value < 0 || value > static_cast<int>(security::AttemptState::Revoked))
    {
        return "unknown";
    }
    return security::AttemptStateName(static_cast<security::AttemptState>(value));
}

const char* MemoryKindName(int value)
{
    if (value < 0 || value > static_cast<int>(domain::MemoryKind::Environment))
    {
        return "unknown";
    }
    return domain::MemoryKindName(static_cast<domain::MemoryKind>(value));
}

const char* MemorySourceName(int value)
{
    if (value < 0
        || value > static_cast<int>(domain::MemorySource::ModelInference))
    {
        return "unknown";
    }
    return domain::MemorySourceName(static_cast<domain::MemorySource>(value));
}

const char* MemoryValidationName(int value)
{
    if (value < 0
        || value > static_cast<int>(domain::MemoryValidation::Rejected))
    {
        return "unknown";
    }
    return domain::MemoryValidationName(
        static_cast<domain::MemoryValidation>(value));
}

const char* MessageRoleName(int value)
{
    if (value < 0 || value > static_cast<int>(domain::MessageRole::System))
    {
        return "unknown";
    }
    return domain::MessageRoleName(static_cast<domain::MessageRole>(value));
}

bool TaskStatusValue(const std::string& text, int& value)
{
    for (int candidate = 0;
         candidate <= static_cast<int>(domain::TaskStatus::RecoveryRequired);
         ++candidate)
    {
        if (text == TaskStatusName(candidate))
        {
            value = candidate;
            return true;
        }
    }
    return false;
}

bool CommandStateValue(const std::string& text, int& value)
{
    for (int candidate = 0;
         candidate <= static_cast<int>(security::CommandState::RecoveryRequired);
         ++candidate)
    {
        if (text == CommandStateName(candidate))
        {
            value = candidate;
            return true;
        }
    }
    return false;
}

bool MemoryKindValue(const std::string& text, int& value)
{
    for (int candidate = 0;
         candidate <= static_cast<int>(domain::MemoryKind::Environment);
         ++candidate)
    {
        if (text == MemoryKindName(candidate))
        {
            value = candidate;
            return true;
        }
    }
    return false;
}

bool MemoryValidationValue(const std::string& text, int& value)
{
    for (int candidate = 0;
         candidate <= static_cast<int>(domain::MemoryValidation::Rejected);
         ++candidate)
    {
        if (text == MemoryValidationName(candidate))
        {
            value = candidate;
            return true;
        }
    }
    return false;
}

bool MessageRoleValue(const std::string& text, int& value)
{
    for (int candidate = 0;
         candidate <= static_cast<int>(domain::MessageRole::System);
         ++candidate)
    {
        if (text == MessageRoleName(candidate))
        {
            value = candidate;
            return true;
        }
    }
    return false;
}

common::Error InvalidFilter(const std::string& name)
{
    return common::MakeError(common::ErrorCode::InvalidArgument,
                             "invalid " + name + " filter");
}

common::Error InvalidCursor()
{
    return common::MakeError(common::ErrorCode::InvalidArgument,
                             "invalid cursor");
}

// Reports whether the v7 keyset index exists. An older database that has not
// been migrated by the daemon is still readable, but the page must say so
// instead of presenting an unindexed scan as optimized.
std::string IndexWarning(sqlite3* database, const std::string& index_name)
{
    if (database == nullptr)
    {
        return std::string();
    }
    Statement statement(
        database,
        "SELECT 1 FROM sqlite_master WHERE type = 'index' AND name = ? "
        "LIMIT 1;",
        nullptr);
    if (!statement.ok())
    {
        return std::string();
    }
    statement.BindText(1, index_name);
    if (statement.Step())
    {
        return std::string();
    }
    return "index_missing:" + index_name;
}

std::string JoinClauses(const std::vector<std::string>& clauses)
{
    std::string sql;
    for (std::size_t index = 0; index < clauses.size(); ++index)
    {
        if (index != 0)
        {
            sql += " AND ";
        }
        sql += clauses[index];
    }
    return sql;
}

// Best-effort: the stored result_json is opaque to the store.
std::string ReplyFromResult(std::string_view result_json)
{
    if (result_json.empty() || result_json == "{}")
    {
        return {};
    }
    const JsonValue value = JsonValue::Parse(result_json);
    return value.IsObject() ? value.StringOr("reply", std::string()) : std::string();
}

struct FileFacts
{
    bool exists = false;
    std::int64_t size_bytes = 0;
    std::int64_t modified_ms = 0;
};

FileFacts StatFile(const std::string& path)
{
    FileFacts facts;
    struct stat info
    {
    };
    if (::stat(path.c_str(), &info) == 0)
    {
        facts.exists = true;
        facts.size_bytes = static_cast<std::int64_t>(info.st_size);
        facts.modified_ms =
            static_cast<std::int64_t>(info.st_mtime) * 1000;
    }
    return facts;
}

const char* HealthReasonText(const std::string& reason)
{
    if (reason == "missing")
    {
        return "no health snapshot has been reported";
    }
    if (reason == "expired")
    {
        return "the health snapshot is stale";
    }
    if (reason == "pid_not_running")
    {
        return "the reporting process is no longer running";
    }
    if (reason == "invalid_json")
    {
        return "the health snapshot is not valid JSON";
    }
    if (reason == "invalid_status")
    {
        return "the health snapshot has an unknown status";
    }
    return "";
}

JsonValue HealthComponentJson(const common::HealthComponent& component)
{
    Object item;
    item["name"] = JsonValue(component.name);
    item["status"] = JsonValue(common::HealthStatusName(component.status));
    item["checked_at"] = JsonValue(UnixMillis(component.checked_at));
    item["last_success_at"] = JsonValue(UnixMillis(component.last_success_at));
    item["last_error_at"] = JsonValue(UnixMillis(component.last_error_at));
    item["error_code"] = JsonValue(component.error_code);
    item["error_summary"] = JsonValue(component.error_summary);
    item["impact"] = JsonValue(component.impact);
    return JsonValue(std::move(item));
}

// One process entry. Trusted means found, parseable, alive and within TTL;
// anything else reports unknown and never falls back to the last status.
Object HealthProcessJson(const common::HealthSnapshotRead& read)
{
    Object item;
    const bool trusted =
        read.found && read.valid && read.process_alive && read.fresh;
    const common::HealthSnapshot& snapshot = read.snapshot;
    item["process"] = JsonValue(snapshot.process);
    item["status"] = JsonValue(trusted
                                   ? common::HealthStatusName(snapshot.status)
                                   : common::HealthStatusName(
                                         common::HealthStatus::Unknown));
    item["trusted"] = JsonValue(trusted);
    item["found"] = JsonValue(read.found);
    item["valid"] = JsonValue(read.valid);
    item["fresh"] = JsonValue(read.fresh);
    item["process_alive"] = JsonValue(read.process_alive);
    item["reason"] = JsonValue(read.reason);
    item["reason_text"] = JsonValue(HealthReasonText(read.reason));
    item["pid"] = JsonValue(snapshot.pid);
    item["checked_at"] = JsonValue(UnixMillis(snapshot.checked_at));
    item["last_success_at"] = JsonValue(UnixMillis(snapshot.last_success_at));
    item["started_at"] = JsonValue(UnixMillis(snapshot.started_at));
    item["source"] = JsonValue(snapshot.source);
    item["ttl_seconds"] = JsonValue(snapshot.ttl_seconds);
    Array components;
    if (trusted)
    {
        for (const common::HealthComponent& component : snapshot.components)
        {
            components.push_back(HealthComponentJson(component));
        }
    }
    item["components"] = JsonValue(std::move(components));
    return item;
}

std::string BoundedText(const std::string& value, std::size_t maximum)
{
    return value.size() <= maximum ? value : value.substr(0, maximum);
}

} // namespace

std::size_t ClampLimit(std::size_t requested)
{
    if (requested == 0)
    {
        return 50;
    }
    return requested > 500 ? 500 : requested;
}

common::Result<std::shared_ptr<ConsoleQueries>> ConsoleQueries::OpenReadOnly(
    const std::string& path)
{
    if (path.empty())
    {
        return common::Result<std::shared_ptr<ConsoleQueries>>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "database path is empty"));
    }
    sqlite3* database = nullptr;
    const int rc = sqlite3_open_v2(
        path.c_str(), &database,
        SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr);
    if (rc != SQLITE_OK)
    {
        const std::string message =
            database == nullptr ? std::string("cannot open database")
                                : std::string(sqlite3_errmsg(database));
        if (database != nullptr)
        {
            sqlite3_close(database);
        }
        return common::Result<std::shared_ptr<ConsoleQueries>>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "cannot open '" + path + "': " + message));
    }
    sqlite3_busy_timeout(database, 2000);
    sqlite3_exec(database, "PRAGMA query_only = ON;", nullptr, nullptr,
                 nullptr);
    auto queries =
        std::shared_ptr<ConsoleQueries>(new ConsoleQueries(database));
    queries->m_Owned = true;
    return common::Result<std::shared_ptr<ConsoleQueries>>::Ok(
        std::move(queries));
}

ConsoleQueries::ConsoleQueries(sqlite3* database) : m_Db(database) {}

ConsoleQueries::~ConsoleQueries()
{
    if (m_Owned && m_Db != nullptr)
    {
        sqlite3_close(m_Db);
    }
}

common::Result<std::string> ConsoleQueries::Overview(
    const ConsoleEnvironment& environment) const
{
    Object root;
    root["generated_at_ms"] = JsonValue(UnixMillis(common::Now()));

    const FileFacts database_file = StatFile(environment.database_path);
    Object database;
    database["path"] = JsonValue(environment.database_path);
    database["exists"] = JsonValue(database_file.exists);
    database["size_bytes"] = JsonValue(database_file.size_bytes);
    database["modified_ms"] = JsonValue(database_file.modified_ms);
    database["read_only"] = JsonValue(true);
    {
        common::Error error;
        Statement version(m_Db, "PRAGMA user_version;", &error);
        database["schema_version"] =
            JsonValue(version.ok() && version.Step()
                          ? Integer(version.get(), 0)
                          : -1);
    }
    root["database"] = JsonValue(std::move(database));

    const FileFacts socket_file = StatFile(environment.socket_path);
    const FileFacts token_file = StatFile(environment.token_path);
    Object daemon;
    daemon["socket_path"] = JsonValue(environment.socket_path);
    daemon["socket_present"] = JsonValue(socket_file.exists);
    daemon["token_path"] = JsonValue(environment.token_path);
    daemon["token_present"] = JsonValue(token_file.exists);
    daemon["runtime_dir"] = JsonValue(environment.runtime_dir);
    daemon["runtime_dir_present"] =
        JsonValue(StatFile(environment.runtime_dir).exists);
    root["daemon"] = JsonValue(std::move(daemon));

    Object console;
    console["bind_address"] = JsonValue(environment.bind_address);
    console["port"] = JsonValue(environment.port);
    console["read_only"] = JsonValue(true);
    root["console"] = JsonValue(std::move(console));

    Object counts;
    const std::int64_t tasks =
        CountRows(m_Db, "agent_tasks", "SELECT COUNT(*) FROM agent_tasks;");
    const std::int64_t audit =
        CountRows(m_Db, "audit_logs", "SELECT COUNT(*) FROM audit_logs;");
    const std::int64_t commands = CountRows(
        m_Db, "command_records", "SELECT COUNT(*) FROM command_records;");
    const std::int64_t sessions =
        CountRows(m_Db, "sessions", "SELECT COUNT(*) FROM sessions;");
    const std::int64_t messages =
        CountRows(m_Db, "messages", "SELECT COUNT(*) FROM messages;");
    const std::int64_t memories = CountRows(
        m_Db, "memory_records", "SELECT COUNT(*) FROM memory_records;");
    const std::int64_t unresolved = CountRows(
        m_Db, "recovery_ledger",
        "SELECT COUNT(*) FROM recovery_ledger WHERE state <> 4;");
    const std::int64_t pending = CountRows(
        m_Db, "command_records",
        "SELECT COUNT(*) FROM command_records WHERE state IN (0, 1);");
    const std::int64_t incomplete_audit = CountRows(
        m_Db, "audit_logs",
        "SELECT COUNT(*) FROM audit_logs p WHERE p.phase = 0 AND NOT EXISTS "
        "(SELECT 1 FROM audit_logs r WHERE r.command_record_id = "
        "p.command_record_id AND r.phase = 1);");

    counts["tasks"] = JsonValue(tasks);
    counts["audit_rows"] = JsonValue(audit);
    counts["commands"] = JsonValue(commands);
    counts["sessions"] = JsonValue(sessions);
    counts["messages"] = JsonValue(messages);
    counts["memories"] = JsonValue(memories);
    counts["unresolved_recovery"] = JsonValue(unresolved);
    counts["pending_commands"] = JsonValue(pending);
    counts["prepared_without_result"] = JsonValue(incomplete_audit);
    counts["task_status"] = Distribution(
        m_Db, "agent_tasks",
        "SELECT status, COUNT(*) FROM agent_tasks GROUP BY status;",
        TaskStatusName);
    counts["command_state"] = Distribution(
        m_Db, "command_records",
        "SELECT state, COUNT(*) FROM command_records GROUP BY state;",
        CommandStateName);
    root["counts"] = JsonValue(std::move(counts));

    std::int64_t last_activity = 0;
    const struct
    {
        const char* table;
        const char* sql;
    } activity_queries[] = {
        {"agent_tasks", "SELECT MAX(updated_at) FROM agent_tasks;"},
        {"audit_logs", "SELECT MAX(created_at) FROM audit_logs;"},
        {"sessions", "SELECT MAX(updated_at) FROM sessions;"},
    };
    for (const auto& query : activity_queries)
    {
        if (!TableExists(m_Db, query.table))
        {
            continue;
        }
        common::Error error;
        Statement statement(m_Db, query.sql, &error);
        if (statement.ok() && statement.Step())
        {
            const std::int64_t value = Integer(statement.get(), 0);
            if (value > last_activity)
            {
                last_activity = value;
            }
        }
    }
    root["last_activity_ms"] = JsonValue(last_activity);

    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::Health(
    const ConsoleEnvironment& environment) const
{
    const Timestamp now = common::Now();
    Object root;
    root["schema_version"] = JsonValue(1);
    root["checked_at"] = JsonValue(UnixMillis(now));

    // A known problem (degraded/unavailable) outranks missing evidence for
    // the headline status; unknown still wins over healthy. Per-module rows
    // always keep their own honest status.
    common::HealthStatus worst_known = common::HealthStatus::Healthy;
    bool any_unknown = false;
    const auto raise = [&worst_known, &any_unknown](
                           common::HealthStatus status) {
        if (status == common::HealthStatus::Unknown)
        {
            any_unknown = true;
            return;
        }
        if (common::HealthStatusSeverity(status)
                >= common::HealthStatusSeverity(
                    common::HealthStatus::Degraded)
            && common::HealthStatusSeverity(status)
                > common::HealthStatusSeverity(worst_known))
        {
            worst_known = status;
        }
    };

    Object processes;
    for (const char* name : {"daemon", "desktop", "bridge", "tts"})
    {
        const common::Result<common::HealthSnapshotRead> read =
            common::ReadHealthSnapshot(environment.runtime_dir, name, now);
        common::HealthSnapshotRead snapshot;
        if (read.ok())
        {
            snapshot = read.Value();
        }
        else
        {
            snapshot.reason = "missing";
        }
        const bool trusted = snapshot.found && snapshot.valid
            && snapshot.process_alive && snapshot.fresh;
        if (trusted)
        {
            raise(snapshot.snapshot.status);
            for (const common::HealthComponent& component :
                 snapshot.snapshot.components)
            {
                raise(component.status);
            }
        }
        else
        {
            raise(common::HealthStatus::Unknown);
        }
        processes[name] = HealthProcessJson(snapshot);
    }
    root["processes"] = JsonValue(std::move(processes));

    const FileFacts database_file = StatFile(environment.database_path);
    Object database;
    database["path"] = JsonValue(environment.database_path);
    database["exists"] = JsonValue(database_file.exists);
    database["size_bytes"] = JsonValue(database_file.size_bytes);
    std::int64_t schema_version = -1;
    {
        common::Error error;
        Statement version(m_Db, "PRAGMA user_version;", &error);
        if (version.ok() && version.Step())
        {
            schema_version = Integer(version.get(), 0);
        }
    }
    database["schema_version"] = JsonValue(schema_version);
    if (database_file.exists && schema_version >= 0)
    {
        database["status"] =
            JsonValue(common::HealthStatusName(common::HealthStatus::Healthy));
        database["error_code"] = JsonValue("");
        database["error_summary"] = JsonValue("");
    }
    else
    {
        database["status"] = JsonValue(
            common::HealthStatusName(common::HealthStatus::Unavailable));
        database["error_code"] = JsonValue(
            database_file.exists ? "schema_unreadable" : "database_missing");
        database["error_summary"] = JsonValue(
            database_file.exists ? "PRAGMA user_version failed"
                                 : "the database file is missing");
        raise(common::HealthStatus::Unavailable);
    }
    root["database"] = JsonValue(std::move(database));

    const std::int64_t memories = CountRows(
        m_Db, "memory_records", "SELECT COUNT(*) FROM memory_records;");
    Object memory;
    memory["count"] = JsonValue(memories);
    if (memories >= 0)
    {
        memory["status"] =
            JsonValue(common::HealthStatusName(common::HealthStatus::Healthy));
    }
    else
    {
        memory["status"] = JsonValue(common::HealthStatusName(
            common::HealthStatus::NotApplicable));
        memory["error_summary"] =
            JsonValue("the memory table has not been created yet");
    }
    root["memory"] = JsonValue(std::move(memory));

    Object tasks;
    const std::int64_t queued = CountRows(
        m_Db, "agent_tasks",
        "SELECT COUNT(*) FROM agent_tasks WHERE status = 0;");
    const std::int64_t running = CountRows(
        m_Db, "agent_tasks",
        "SELECT COUNT(*) FROM agent_tasks WHERE status IN (1, 2, 3);");
    const std::int64_t recovery = CountRows(
        m_Db, "agent_tasks",
        "SELECT COUNT(*) FROM agent_tasks WHERE status = 7;");
    tasks["queued"] = JsonValue(queued);
    tasks["running"] = JsonValue(running);
    tasks["recovery_required"] = JsonValue(recovery);
    if (queued < 0)
    {
        tasks["status"] = JsonValue(common::HealthStatusName(
            common::HealthStatus::Unknown));
        tasks["error_summary"] =
            JsonValue("the task table has not been created yet");
        raise(common::HealthStatus::Unknown);
    }
    else if (recovery > 0)
    {
        tasks["status"] =
            JsonValue(common::HealthStatusName(common::HealthStatus::Degraded));
        tasks["error_code"] = JsonValue("recovery_required");
        tasks["error_summary"] = JsonValue(
            std::to_string(recovery)
            + " task(s) need recovery before a worker can continue");
        tasks["impact"] =
            JsonValue("Interrupted tasks stay failed until reconciled");
        raise(common::HealthStatus::Degraded);
    }
    else
    {
        tasks["status"] =
            JsonValue(common::HealthStatusName(common::HealthStatus::Healthy));
    }
    root["tasks"] = JsonValue(std::move(tasks));

    const common::HealthStatus overall =
        worst_known != common::HealthStatus::Healthy
        ? worst_known
        : (any_unknown ? common::HealthStatus::Unknown
                       : common::HealthStatus::Healthy);
    root["status"] = JsonValue(common::HealthStatusName(overall));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::TestReports(
    const ConsoleEnvironment& environment, std::size_t limit)
{
    namespace fs = std::filesystem;
    constexpr std::uintmax_t kMaxReportBytes = 256 * 1024;
    const std::size_t maximum = limit == 0 ? 10 : (limit > 50 ? 50 : limit);
    const fs::path directory =
        fs::path(environment.runtime_dir) / "test-reports";

    Object root;
    root["schema"] = JsonValue("klina.test-report-list.v1");
    root["directory"] = JsonValue(directory.string());

    std::error_code error;
    const bool available = fs::is_directory(directory, error) && !error;
    root["available"] = JsonValue(available);
    Array reports;
    if (!available)
    {
        root["reason"] = JsonValue("report_directory_missing");
        root["reports"] = JsonValue(std::move(reports));
        root["count"] = JsonValue(0);
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }

    std::vector<fs::directory_entry> entries;
    for (fs::directory_iterator it(directory, error), end;
         !error && it != end; it.increment(error))
    {
        std::error_code entry_error;
        if (it->symlink_status(entry_error).type()
            != fs::file_type::regular)
        {
            continue;
        }
        if (it->path().extension() != ".json")
        {
            continue;
        }
        entries.push_back(*it);
    }
    std::sort(entries.begin(), entries.end(),
              [](const fs::directory_entry& left,
                 const fs::directory_entry& right) {
                  return left.path().filename().string()
                      > right.path().filename().string();
              });
    if (entries.size() > maximum)
    {
        entries.resize(maximum);
    }

    for (const fs::directory_entry& entry : entries)
    {
        Object item;
        item["file"] = JsonValue(entry.path().filename().string());
        std::error_code size_error;
        const std::uintmax_t bytes = entry.file_size(size_error);
        if (size_error || bytes > kMaxReportBytes)
        {
            item["valid"] = JsonValue(false);
            item["reason"] =
                JsonValue(size_error ? "unreadable" : "too_large");
            reports.push_back(JsonValue(std::move(item)));
            continue;
        }
        std::ifstream file(entry.path(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
        common::Error parse_error;
        JsonValue document;
        if (!JsonValue::TryParse(text, document, &parse_error)
            || !document.IsObject())
        {
            item["valid"] = JsonValue(false);
            item["reason"] = JsonValue("invalid_json");
            reports.push_back(JsonValue(std::move(item)));
            continue;
        }
        if (document.StringOr("schema", "") != "klina.test-report.v1")
        {
            item["valid"] = JsonValue(false);
            item["reason"] = JsonValue("schema_mismatch");
            reports.push_back(JsonValue(std::move(item)));
            continue;
        }

        item["valid"] = JsonValue(true);
        item["bytes"] = JsonValue(static_cast<std::int64_t>(bytes));
        item["created_at"] =
            JsonValue(BoundedText(document.StringOr("created_at", ""), 64));
        const std::string status = document.StringOr("status", "unknown");
        item["status"] = JsonValue(
            status == "passed" || status == "failed" || status == "partial"
                || status == "unknown" ? status : "unknown");

        Object environment_json;
        const JsonValue* environment_value = document.Find("environment");
        const std::vector<std::string> keys = {
            "os", "arch", "compiler", "cmake", "python", "build",
            "commit", "host"};
        if (environment_value != nullptr && environment_value->IsObject())
        {
            for (const std::string& key : keys)
            {
                const JsonValue* value = environment_value->Find(key);
                if (value != nullptr && value->IsString())
                {
                    environment_json[key] =
                        JsonValue(BoundedText(value->AsString(), 200));
                }
            }
        }
        item["environment"] = JsonValue(std::move(environment_json));

        Array suites;
        const JsonValue* suite_values = document.Find("suites");
        if (suite_values != nullptr && suite_values->IsArray())
        {
            std::size_t count = 0;
            for (const JsonValue& value : suite_values->Items())
            {
                if (count++ >= 16 || !value.IsObject())
                {
                    break;
                }
                Object suite;
                suite["name"] =
                    JsonValue(BoundedText(value.StringOr("name", ""), 80));
                const std::string suite_status =
                    value.StringOr("status", "unknown");
                suite["status"] = JsonValue(
                    suite_status == "passed" || suite_status == "failed"
                        || suite_status == "partial"
                        || suite_status == "skipped"
                        || suite_status == "not_available"
                        ? suite_status : "unknown");
                suite["total"] = JsonValue(std::max<std::int64_t>(
                    0, value.IntOr("total", 0)));
                suite["passed"] = JsonValue(std::max<std::int64_t>(
                    0, value.IntOr("passed", 0)));
                suite["failed"] = JsonValue(std::max<std::int64_t>(
                    0, value.IntOr("failed", 0)));
                suite["skipped"] = JsonValue(std::max<std::int64_t>(
                    0, value.IntOr("skipped", 0)));
                suite["not_available"] = JsonValue(std::max<std::int64_t>(
                    0, value.IntOr("not_available", 0)));
                suites.push_back(JsonValue(std::move(suite)));
            }
        }
        item["suites"] = JsonValue(std::move(suites));

        Array commands;
        const JsonValue* command_values = document.Find("commands");
        if (command_values != nullptr && command_values->IsArray())
        {
            std::size_t count = 0;
            for (const JsonValue& value : command_values->Items())
            {
                if (count++ >= 8 || !value.IsString())
                {
                    break;
                }
                commands.push_back(
                    JsonValue(BoundedText(value.AsString(), 500)));
            }
        }
        item["commands"] = JsonValue(std::move(commands));

        Array failures;
        const JsonValue* failure_values = document.Find("failures");
        if (failure_values != nullptr && failure_values->IsArray())
        {
            std::size_t count = 0;
            for (const JsonValue& value : failure_values->Items())
            {
                if (count++ >= 10 || !value.IsString())
                {
                    break;
                }
                failures.push_back(
                    JsonValue(BoundedText(value.AsString(), 500)));
            }
        }
        item["failures"] = JsonValue(std::move(failures));
        reports.push_back(JsonValue(std::move(item)));
    }

    root["count"] = JsonValue(static_cast<std::int64_t>(reports.size()));
    root["reports"] = JsonValue(std::move(reports));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::Tasks(
    const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "agent_tasks"))
    {
        Object root;
        Array items;
        root["items"] = JsonValue(std::move(items));
        AddListPage(root, limit, 0, false, "", false, "agent_tasks_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    std::vector<std::string> clauses;
    int status_value = 0;
    if (!options.status.empty()
        && !TaskStatusValue(options.status, status_value))
    {
        return common::Result<std::string>::Err(InvalidFilter("status"));
    }
    if (!options.status.empty())
    {
        clauses.emplace_back("status = ?");
    }
    if (!options.agent_id.empty())
    {
        clauses.emplace_back("agent_id = ?");
    }
    if (!options.session_id.empty())
    {
        clauses.emplace_back("session_id = ?");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(request_text LIKE ? ESCAPE '\\' OR task_id LIKE ? ESCAPE '\\' "
            "OR agent_id LIKE ? ESCAPE '\\')");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("created_at <= ?");
    }
    std::int64_t cursor_time = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_time, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(created_at < ? OR (created_at = ? AND task_id < ?))");
    }
    std::string sql =
        "SELECT task_id, session_id, turn_id, correlation_id, request_text, "
        "agent_id, selection, status, attempts, result_json, error_code, "
        "error_message, created_at, updated_at FROM agent_tasks";
    if (!clauses.empty())
    {
        sql += " WHERE " + JoinClauses(clauses);
    }
    sql += " ORDER BY created_at DESC, task_id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    if (!options.status.empty())
    {
        statement.BindInt64(parameter++, status_value);
    }
    if (!options.agent_id.empty())
    {
        statement.BindText(parameter++, options.agent_id);
    }
    if (!options.session_id.empty())
    {
        statement.BindText(parameter++, options.session_id);
    }
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        statement.BindText(parameter++, pattern);
        statement.BindText(parameter++, pattern);
        statement.BindText(parameter++, pattern);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_time);
        statement.BindInt64(parameter++, cursor_time);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter,
                        static_cast<std::int64_t>(limit + 1));

    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object item;
        const std::string task_id = Text(row, 0);
        const std::int64_t created_at = Integer(row, 12);
        item["task_id"] = JsonValue(task_id);
        item["session_id"] = JsonValue(Text(row, 1));
        item["turn_id"] = JsonValue(Text(row, 2));
        item["correlation_id"] = JsonValue(Text(row, 3));
        item["request_text"] = JsonValue(Text(row, 4));
        item["agent_id"] = JsonValue(Text(row, 5));
        item["selection"] = JsonValue(Text(row, 6));
        item["status"] = JsonValue(TaskStatusName(static_cast<int>(Integer(row, 7))));
        item["status_value"] = JsonValue(Integer(row, 7));
        item["attempts"] = JsonValue(Integer(row, 8));
        const std::string result_json = Text(row, 9);
        item["result_json"] = JsonValue(result_json);
        item["reply"] = JsonValue(ReplyFromResult(result_json));
        item["error_code"] = JsonValue(Text(row, 10));
        item["error_message"] = JsonValue(Text(row, 11));
        item["created_at"] = JsonValue(created_at);
        item["updated_at"] = JsonValue(Integer(row, 13));
        items.emplace_back(std::move(item));
        next_cursor = EncodeListCursor(created_at, task_id);
    }
    const std::size_t returned = items.size();
    const std::string index_warning =
        IndexWarning(m_Db, "agent_tasks_by_created");
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    root["index_status"] =
        JsonValue(index_warning.empty() ? "ok" : "legacy_or_missing");
    AddListPage(root, limit, returned, has_more, next_cursor, true,
                index_warning);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::TaskEvents(
    const std::string& task_id, const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "agent_events") || task_id.empty())
    {
        Object root;
        Array events;
        root["events"] = JsonValue(std::move(events));
        root["task_id"] = JsonValue(task_id);
        AddListPage(root, limit, 0, false, "", false,
                    task_id.empty() ? "task_id_required"
                                    : "agent_events_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    std::vector<std::string> clauses{"task_id = ?"};
    if (!options.kind.empty())
    {
        clauses.emplace_back("kind = ?");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(kind LIKE ? ESCAPE '\\' OR event_id LIKE ? ESCAPE '\\')");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("created_at <= ?");
    }
    std::int64_t cursor_sequence = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_sequence, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(sequence > ? OR (sequence = ? AND event_id > ?))");
    }
    std::string sql =
        "SELECT event_id, turn_id, sequence, kind, payload_json, created_at "
        "FROM agent_events WHERE "
        + JoinClauses(clauses)
        + " ORDER BY sequence ASC, event_id ASC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    statement.BindText(parameter++, task_id);
    if (!options.kind.empty())
    {
        statement.BindText(parameter++, options.kind);
    }
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        statement.BindText(parameter++, pattern);
        statement.BindText(parameter++, pattern);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_sequence);
        statement.BindInt64(parameter++, cursor_sequence);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter,
                        static_cast<std::int64_t>(limit + 1));
    Array events;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (events.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object event;
        const std::string event_id = Text(row, 0);
        const std::int64_t sequence = Integer(row, 2);
        event["event_id"] = JsonValue(event_id);
        event["turn_id"] = JsonValue(Text(row, 1));
        event["sequence"] = JsonValue(sequence);
        event["kind"] = JsonValue(Text(row, 3));
        event["payload_json"] = JsonValue(Text(row, 4));
        event["created_at"] = JsonValue(Integer(row, 5));
        events.emplace_back(std::move(event));
        next_cursor = EncodeListCursor(sequence, event_id);
    }
    const std::size_t returned = events.size();
    Object root;
    root["task_id"] = JsonValue(task_id);
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["events"] = JsonValue(std::move(events));
    AddListPage(root, limit, returned, has_more, next_cursor, true);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::Audit(
    const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "audit_logs"))
    {
        Object root;
        Array items;
        root["items"] = JsonValue(std::move(items));
        AddListPage(root, limit, 0, false, "", false, "audit_logs_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    const bool has_commands = TableExists(m_Db, "command_records");
    std::vector<std::string> clauses;
    int phase_value = 0;
    if (!options.phase.empty())
    {
        if (options.phase == "prepared")
        {
            phase_value = static_cast<int>(security::AuditPhase::Prepared);
        }
        else if (options.phase == "result")
        {
            phase_value = static_cast<int>(security::AuditPhase::Result);
        }
        else
        {
            return common::Result<std::string>::Err(InvalidFilter("phase"));
        }
        clauses.emplace_back("a.phase = ?");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(a.tool_id LIKE ? ESCAPE '\\' OR a.summary LIKE ? ESCAPE '\\' "
            "OR a.detail LIKE ? ESCAPE '\\' OR a.audit_id LIKE ? ESCAPE '\\' "
            "OR a.tool_call_id LIKE ? ESCAPE '\\' "
            "OR a.task_id LIKE ? ESCAPE '\\')");
    }
    if (!options.task_id.empty())
    {
        clauses.emplace_back("a.task_id = ?");
    }
    if (!options.command_record_id.empty())
    {
        clauses.emplace_back("a.command_record_id = ?");
    }
    if (!options.tool_call_id.empty())
    {
        clauses.emplace_back("a.tool_call_id = ?");
    }
    if (!options.attempt_id.empty())
    {
        clauses.emplace_back("a.attempt_id = ?");
    }
    if (!options.tool_id.empty())
    {
        clauses.emplace_back("a.tool_id = ?");
    }
    if (!options.session_id.empty() && has_commands)
    {
        clauses.emplace_back("c.session_id = ?");
    }
    if (!options.turn_id.empty() && has_commands)
    {
        clauses.emplace_back("c.turn_id = ?");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("a.created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("a.created_at <= ?");
    }
    std::int64_t cursor_time = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_time, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(a.created_at < ? OR (a.created_at = ? AND a.audit_id < ?))");
    }
    std::string sql =
        "SELECT a.audit_id, a.phase, a.command_record_id, a.attempt_id, "
        "a.tool_call_id, a.idempotency_key, a.submission_id, a.principal_id, "
        "a.task_id, a.correlation_id, a.tool_id, a.summary, a.detail, "
        "a.created_at";
    sql += has_commands ? ", c.session_id, c.turn_id FROM audit_logs a "
                          "LEFT JOIN command_records c "
                          "ON c.id = a.command_record_id"
                        : ", '' AS session_id, '' AS turn_id FROM audit_logs a";
    if (!clauses.empty())
    {
        sql += " WHERE " + JoinClauses(clauses);
    }
    sql += " ORDER BY a.created_at DESC, a.audit_id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    if (!options.phase.empty())
    {
        statement.BindInt64(parameter++, phase_value);
    }
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        for (int index = 0; index < 6; ++index)
        {
            statement.BindText(parameter++, pattern);
        }
    }
    if (!options.task_id.empty())
    {
        statement.BindText(parameter++, options.task_id);
    }
    if (!options.command_record_id.empty())
    {
        statement.BindText(parameter++, options.command_record_id);
    }
    if (!options.tool_call_id.empty())
    {
        statement.BindText(parameter++, options.tool_call_id);
    }
    if (!options.attempt_id.empty())
    {
        statement.BindText(parameter++, options.attempt_id);
    }
    if (!options.tool_id.empty())
    {
        statement.BindText(parameter++, options.tool_id);
    }
    if (!options.session_id.empty() && has_commands)
    {
        statement.BindText(parameter++, options.session_id);
    }
    if (!options.turn_id.empty() && has_commands)
    {
        statement.BindText(parameter++, options.turn_id);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_time);
        statement.BindInt64(parameter++, cursor_time);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter,
                        static_cast<std::int64_t>(limit + 1));
    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object item;
        const std::string audit_id = Text(row, 0);
        const std::int64_t created_at = Integer(row, 13);
        item["audit_id"] = JsonValue(audit_id);
        item["phase"] = JsonValue(AuditPhaseName(static_cast<int>(Integer(row, 1))));
        item["command_record_id"] = JsonValue(Text(row, 2));
        item["attempt_id"] = JsonValue(Text(row, 3));
        item["tool_call_id"] = JsonValue(Text(row, 4));
        item["idempotency_key"] = JsonValue(Text(row, 5));
        item["submission_id"] = JsonValue(Text(row, 6));
        item["principal_id"] = JsonValue(Text(row, 7));
        item["task_id"] = JsonValue(Text(row, 8));
        item["correlation_id"] = JsonValue(Text(row, 9));
        item["tool_id"] = JsonValue(Text(row, 10));
        item["summary"] = JsonValue(Text(row, 11));
        item["detail"] = JsonValue(Text(row, 12));
        item["created_at"] = JsonValue(created_at);
        item["session_id"] = JsonValue(Text(row, 14));
        item["turn_id"] = JsonValue(Text(row, 15));
        items.emplace_back(std::move(item));
        next_cursor = EncodeListCursor(created_at, audit_id);
    }
    const std::size_t returned = items.size();
    const std::string index_warning =
        IndexWarning(m_Db, "audit_logs_by_created");
    std::string warning = index_warning;
    if (!has_commands)
    {
        warning = warning.empty() ? "command_records_missing"
                                  : warning + ";command_records_missing";
    }
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    root["index_status"] =
        JsonValue(index_warning.empty() ? "ok" : "legacy_or_missing");
    AddListPage(root, limit, returned, has_more, next_cursor, true, warning);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::Commands(
    const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "command_records"))
    {
        Object root;
        Array items;
        root["items"] = JsonValue(std::move(items));
        AddListPage(root, limit, 0, false, "", false,
                    "command_records_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    std::vector<std::string> clauses;
    int state_value = 0;
    if (!options.status.empty()
        && !CommandStateValue(options.status, state_value))
    {
        return common::Result<std::string>::Err(InvalidFilter("state"));
    }
    if (!options.status.empty())
    {
        clauses.emplace_back("state = ?");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(id LIKE ? ESCAPE '\\' OR tool_id LIKE ? ESCAPE '\\' "
            "OR tool_call_id LIKE ? ESCAPE '\\' "
            "OR last_message LIKE ? ESCAPE '\\' "
            "OR last_detail LIKE ? ESCAPE '\\')");
    }
    if (!options.task_id.empty())
    {
        clauses.emplace_back("task_id = ?");
    }
    if (!options.tool_id.empty())
    {
        clauses.emplace_back("tool_id = ?");
    }
    if (!options.session_id.empty())
    {
        clauses.emplace_back("session_id = ?");
    }
    if (!options.turn_id.empty())
    {
        clauses.emplace_back("turn_id = ?");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("created_at <= ?");
    }
    std::int64_t cursor_time = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_time, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(created_at < ? OR (created_at = ? AND id < ?))");
    }
    std::string sql =
        "SELECT id, idempotency_key, submission_id, retry_request_id, "
        "request_fingerprint, principal_id, tool_call_id, task_id, turn_id, "
        "session_id, correlation_id, tool_id, schema_version, state, "
        "attempt_count, last_message, last_detail, created_at, updated_at "
        "FROM command_records";
    if (!clauses.empty())
    {
        sql += " WHERE " + JoinClauses(clauses);
    }
    sql += " ORDER BY created_at DESC, id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    if (!options.status.empty())
    {
        statement.BindInt64(parameter++, state_value);
    }
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        for (int index = 0; index < 5; ++index)
        {
            statement.BindText(parameter++, pattern);
        }
    }
    if (!options.task_id.empty())
    {
        statement.BindText(parameter++, options.task_id);
    }
    if (!options.tool_id.empty())
    {
        statement.BindText(parameter++, options.tool_id);
    }
    if (!options.session_id.empty())
    {
        statement.BindText(parameter++, options.session_id);
    }
    if (!options.turn_id.empty())
    {
        statement.BindText(parameter++, options.turn_id);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_time);
        statement.BindInt64(parameter++, cursor_time);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter,
                        static_cast<std::int64_t>(limit + 1));
    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object item;
        const std::string id = Text(row, 0);
        const std::int64_t created_at = Integer(row, 17);
        item["id"] = JsonValue(id);
        item["idempotency_key"] = JsonValue(Text(row, 1));
        item["submission_id"] = JsonValue(Text(row, 2));
        item["retry_request_id"] = JsonValue(Text(row, 3));
        item["request_fingerprint"] = JsonValue(Text(row, 4));
        item["principal_id"] = JsonValue(Text(row, 5));
        item["tool_call_id"] = JsonValue(Text(row, 6));
        item["task_id"] = JsonValue(Text(row, 7));
        item["turn_id"] = JsonValue(Text(row, 8));
        item["session_id"] = JsonValue(Text(row, 9));
        item["correlation_id"] = JsonValue(Text(row, 10));
        item["tool_id"] = JsonValue(Text(row, 11));
        item["schema_version"] = JsonValue(Text(row, 12));
        item["state"] = JsonValue(CommandStateName(static_cast<int>(Integer(row, 13))));
        item["state_value"] = JsonValue(Integer(row, 13));
        item["attempt_count"] = JsonValue(Integer(row, 14));
        item["last_message"] = JsonValue(Text(row, 15));
        item["last_detail"] = JsonValue(Text(row, 16));
        item["created_at"] = JsonValue(created_at);
        item["updated_at"] = JsonValue(Integer(row, 18));
        items.emplace_back(std::move(item));
        next_cursor = EncodeListCursor(created_at, id);
    }
    const std::size_t returned = items.size();
    const std::string index_warning =
        IndexWarning(m_Db, "command_records_by_created");
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    root["index_status"] =
        JsonValue(index_warning.empty() ? "ok" : "legacy_or_missing");
    AddListPage(root, limit, returned, has_more, next_cursor, true,
                index_warning);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::CommandDetail(
    const std::string& id) const
{
    common::Error error;
    Statement command(
        m_Db,
        "SELECT id, idempotency_key, submission_id, retry_request_id, "
        "request_fingerprint, principal_id, tool_call_id, task_id, turn_id, "
        "session_id, correlation_id, tool_id, schema_version, arguments_json, "
        "state, attempt_count, last_message, last_detail, created_at, "
        "updated_at FROM command_records WHERE id = ?;",
        &error);
    if (!command.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    command.BindText(1, id);
    if (!command.Step())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::NotFound, "command record not found"));
    }
    sqlite3_stmt* row = command.get();
    Object record;
    record["id"] = JsonValue(Text(row, 0));
    record["idempotency_key"] = JsonValue(Text(row, 1));
    record["submission_id"] = JsonValue(Text(row, 2));
    record["retry_request_id"] = JsonValue(Text(row, 3));
    record["request_fingerprint"] = JsonValue(Text(row, 4));
    record["principal_id"] = JsonValue(Text(row, 5));
    record["tool_call_id"] = JsonValue(Text(row, 6));
    record["task_id"] = JsonValue(Text(row, 7));
    record["turn_id"] = JsonValue(Text(row, 8));
    record["session_id"] = JsonValue(Text(row, 9));
    record["correlation_id"] = JsonValue(Text(row, 10));
    record["tool_id"] = JsonValue(Text(row, 11));
    record["schema_version"] = JsonValue(Text(row, 12));
    record["arguments_json"] = JsonValue(Text(row, 13));
    record["state"] = JsonValue(CommandStateName(static_cast<int>(Integer(row, 14))));
    record["attempt_count"] = JsonValue(Integer(row, 15));
    record["last_message"] = JsonValue(Text(row, 16));
    record["last_detail"] = JsonValue(Text(row, 17));
    record["created_at"] = JsonValue(Integer(row, 18));
    record["updated_at"] = JsonValue(Integer(row, 19));

    Array attempts;
    {
        common::Error attempt_error;
        Statement statement(
            m_Db,
            "SELECT attempt_id, attempt_no, state, failure_class, "
            "entered_sending, bytes_written, provably_unsent, evidence_kind, "
            "message, detail, verified, created_at, updated_at "
            "FROM command_attempts WHERE command_record_id = ? "
            "ORDER BY attempt_no ASC;",
            &attempt_error);
        if (statement.ok())
        {
            statement.BindText(1, id);
            while (statement.Step())
            {
                sqlite3_stmt* attempt_row = statement.get();
                Object attempt;
                attempt["attempt_id"] = JsonValue(Text(attempt_row, 0));
                attempt["attempt_no"] = JsonValue(Integer(attempt_row, 1));
                attempt["state"] = JsonValue(
                    AttemptStateName(static_cast<int>(Integer(attempt_row, 2))));
                attempt["failure_class"] =
                    JsonValue(Integer(attempt_row, 3));
                attempt["entered_sending"] = JsonValue(Flag(attempt_row, 4));
                attempt["bytes_written"] = JsonValue(Flag(attempt_row, 5));
                attempt["provably_unsent"] = JsonValue(Flag(attempt_row, 6));
                attempt["evidence_kind"] = JsonValue(Text(attempt_row, 7));
                attempt["message"] = JsonValue(Text(attempt_row, 8));
                attempt["detail"] = JsonValue(Text(attempt_row, 9));
                attempt["verified"] = JsonValue(Flag(attempt_row, 10));
                attempt["created_at"] = JsonValue(Integer(attempt_row, 11));
                attempt["updated_at"] = JsonValue(Integer(attempt_row, 12));
                attempts.emplace_back(std::move(attempt));
            }
        }
    }

    Array audit_rows;
    {
        common::Error audit_error;
        Statement statement(
            m_Db,
            "SELECT audit_id, phase, tool_id, summary, detail, created_at "
            "FROM audit_logs WHERE command_record_id = ? "
            "ORDER BY created_at ASC;",
            &audit_error);
        if (statement.ok())
        {
            statement.BindText(1, id);
            while (statement.Step())
            {
                sqlite3_stmt* audit_row = statement.get();
                Object audit;
                audit["audit_id"] = JsonValue(Text(audit_row, 0));
                audit["phase"] = JsonValue(
                    AuditPhaseName(static_cast<int>(Integer(audit_row, 1))));
                audit["tool_id"] = JsonValue(Text(audit_row, 2));
                audit["summary"] = JsonValue(Text(audit_row, 3));
                audit["detail"] = JsonValue(Text(audit_row, 4));
                audit["created_at"] = JsonValue(Integer(audit_row, 5));
                audit_rows.emplace_back(std::move(audit));
            }
        }
    }

    Object root;
    root["command"] = JsonValue(std::move(record));
    root["attempts"] = JsonValue(std::move(attempts));
    root["audit"] = JsonValue(std::move(audit_rows));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::Sessions(
    const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "sessions"))
    {
        Object root;
        Array items;
        root["items"] = JsonValue(std::move(items));
        AddListPage(root, limit, 0, false, "", false, "sessions_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    std::vector<std::string> clauses;
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(s.title LIKE ? ESCAPE '\\' OR s.session_id LIKE ? ESCAPE '\\')");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("s.updated_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("s.updated_at <= ?");
    }
    std::int64_t cursor_time = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_time, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(s.updated_at < ? OR (s.updated_at = ? AND s.session_id < ?))");
    }
    std::string sql =
        "SELECT s.session_id, s.title, s.created_at, s.updated_at, "
        "(SELECT COUNT(*) FROM messages m WHERE m.session_id = s.session_id) "
        "FROM sessions s";
    if (!clauses.empty())
    {
        sql += " WHERE " + JoinClauses(clauses);
    }
    sql += " ORDER BY s.updated_at DESC, s.session_id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        statement.BindText(parameter++, pattern);
        statement.BindText(parameter++, pattern);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_time);
        statement.BindInt64(parameter++, cursor_time);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter,
                        static_cast<std::int64_t>(limit + 1));
    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object item;
        const std::string session_id = Text(row, 0);
        const std::int64_t updated_at = Integer(row, 3);
        item["session_id"] = JsonValue(session_id);
        item["title"] = JsonValue(Text(row, 1));
        item["created_at"] = JsonValue(Integer(row, 2));
        item["updated_at"] = JsonValue(updated_at);
        item["message_count"] = JsonValue(Integer(row, 4));
        items.emplace_back(std::move(item));
        next_cursor = EncodeListCursor(updated_at, session_id);
    }
    const std::size_t returned = items.size();
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    AddListPage(root, limit, returned, has_more, next_cursor, true,
                "recent_activity_order_is_live");
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::Messages(
    const std::string& session_id, const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "messages") || session_id.empty())
    {
        Object root;
        Array messages;
        root["messages"] = JsonValue(std::move(messages));
        root["session_id"] = JsonValue(session_id);
        AddListPage(root, limit, 0, false, "", false,
                    session_id.empty() ? "session_id_required"
                                       : "messages_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    std::vector<std::string> clauses{"session_id = ?"};
    int role_value = 0;
    if (!options.role.empty()
        && !MessageRoleValue(options.role, role_value))
    {
        return common::Result<std::string>::Err(InvalidFilter("role"));
    }
    if (!options.role.empty())
    {
        clauses.emplace_back("role = ?");
    }
    if (!options.turn_id.empty())
    {
        clauses.emplace_back("turn_id = ?");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(text LIKE ? ESCAPE '\\' OR message_id LIKE ? ESCAPE '\\')");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("created_at <= ?");
    }
    std::int64_t cursor_time = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_time, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(created_at < ? OR (created_at = ? AND message_id < ?))");
    }
    std::string sql =
        "SELECT message_id, turn_id, role, text, created_at FROM messages "
        "WHERE "
        + JoinClauses(clauses)
        + " ORDER BY created_at DESC, message_id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    statement.BindText(parameter++, session_id);
    if (!options.role.empty())
    {
        statement.BindInt64(parameter++, role_value);
    }
    if (!options.turn_id.empty())
    {
        statement.BindText(parameter++, options.turn_id);
    }
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        statement.BindText(parameter++, pattern);
        statement.BindText(parameter++, pattern);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_time);
        statement.BindInt64(parameter++, cursor_time);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter,
                        static_cast<std::int64_t>(limit + 1));
    std::vector<Object> newest_first;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (newest_first.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object message;
        const std::string message_id = Text(row, 0);
        const std::int64_t created_at = Integer(row, 4);
        message["message_id"] = JsonValue(message_id);
        message["turn_id"] = JsonValue(Text(row, 1));
        message["role"] = JsonValue(MessageRoleName(static_cast<int>(Integer(row, 2))));
        message["text"] = JsonValue(Text(row, 3));
        message["created_at"] = JsonValue(created_at);
        newest_first.emplace_back(std::move(message));
        next_cursor = EncodeListCursor(created_at, message_id);
    }
    const std::size_t returned = newest_first.size();
    Array messages;
    for (auto it = newest_first.rbegin(); it != newest_first.rend(); ++it)
    {
        messages.emplace_back(std::move(*it));
    }
    Object root;
    root["session_id"] = JsonValue(session_id);
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["messages"] = JsonValue(std::move(messages));
    AddListPage(root, limit, returned, has_more, next_cursor, true);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::Memories(
    const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "memory_records"))
    {
        Object root;
        Array items;
        root["items"] = JsonValue(std::move(items));
        AddListPage(root, limit, 0, false, "", false,
                    "memory_records_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    std::vector<std::string> clauses;
    int kind_value = 0;
    if (!options.kind.empty()
        && !MemoryKindValue(options.kind, kind_value))
    {
        return common::Result<std::string>::Err(InvalidFilter("kind"));
    }
    int validation_value = 0;
    if (!options.status.empty()
        && !MemoryValidationValue(options.status, validation_value))
    {
        return common::Result<std::string>::Err(
            InvalidFilter("validation_status"));
    }
    if (!options.kind.empty())
    {
        clauses.emplace_back("kind = ?");
    }
    if (!options.status.empty())
    {
        clauses.emplace_back("validation_status = ?");
    }
    if (!options.owner_id.empty())
    {
        clauses.emplace_back("owner_id = ?");
    }
    if (!options.project_id.empty())
    {
        clauses.emplace_back("project_id = ?");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(key LIKE ? ESCAPE '\\' OR value LIKE ? ESCAPE '\\' "
            "OR tags LIKE ? ESCAPE '\\' OR memory_id LIKE ? ESCAPE '\\')");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("created_at <= ?");
    }
    std::int64_t cursor_time = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_time, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(created_at < ? OR (created_at = ? AND memory_id < ?))");
    }
    std::string sql =
        "SELECT memory_id, owner_id, project_id, kind, key, value, tags, "
        "source_type, source_id, validation_status, user_approved, "
        "created_at, updated_at, last_used_at, expires_at, version, "
        "supersedes, legacy FROM memory_records";
    if (!clauses.empty())
    {
        sql += " WHERE " + JoinClauses(clauses);
    }
    sql += " ORDER BY created_at DESC, memory_id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    if (!options.kind.empty())
    {
        statement.BindInt64(parameter++, kind_value);
    }
    if (!options.status.empty())
    {
        statement.BindInt64(parameter++, validation_value);
    }
    if (!options.owner_id.empty())
    {
        statement.BindText(parameter++, options.owner_id);
    }
    if (!options.project_id.empty())
    {
        statement.BindText(parameter++, options.project_id);
    }
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        for (int index = 0; index < 4; ++index)
        {
            statement.BindText(parameter++, pattern);
        }
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_time);
        statement.BindInt64(parameter++, cursor_time);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter,
                        static_cast<std::int64_t>(limit + 1));
    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object item;
        const std::string memory_id = Text(row, 0);
        const std::int64_t created_at = Integer(row, 11);
        item["memory_id"] = JsonValue(memory_id);
        item["owner_id"] = JsonValue(Text(row, 1));
        item["project_id"] = JsonValue(Text(row, 2));
        item["kind"] =
            JsonValue(MemoryKindName(static_cast<int>(Integer(row, 3))));
        item["key"] = JsonValue(Text(row, 4));
        item["value"] = JsonValue(Text(row, 5));
        item["tags"] = JsonValue(Text(row, 6));
        item["source_type"] =
            JsonValue(MemorySourceName(static_cast<int>(Integer(row, 7))));
        item["source_id"] = JsonValue(Text(row, 8));
        item["validation_status"] = JsonValue(MemoryValidationName(
            static_cast<int>(Integer(row, 9))));
        item["user_approved"] = JsonValue(Flag(row, 10));
        item["created_at"] = JsonValue(created_at);
        item["updated_at"] = JsonValue(Integer(row, 12));
        item["last_used_at"] = JsonValue(Integer(row, 13));
        item["expires_at"] = JsonValue(Integer(row, 14));
        item["version"] = JsonValue(Integer(row, 15));
        item["supersedes"] = JsonValue(Text(row, 16));
        item["legacy"] = JsonValue(Flag(row, 17));
        items.emplace_back(std::move(item));
        next_cursor = EncodeListCursor(created_at, memory_id);
    }
    const std::size_t returned = items.size();
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    AddListPage(root, limit, returned, has_more, next_cursor, true);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::ToolCalls(
    const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "agent_events"))
    {
        Object root;
        Array items;
        root["items"] = JsonValue(std::move(items));
        AddListPage(root, limit, 0, false, "", false, "agent_events_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    const bool has_tasks = TableExists(m_Db, "agent_tasks");
    std::vector<std::string> clauses;
    clauses.emplace_back("e.kind = 'tool_call_started'");
    if (!options.task_id.empty())
    {
        clauses.emplace_back("e.task_id = ?");
    }
    if (has_tasks && !options.session_id.empty())
    {
        clauses.emplace_back("t.session_id = ?");
    }
    if (!options.tool_id.empty())
    {
        clauses.emplace_back("e.payload_json LIKE ? ESCAPE '\\'");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(e.payload_json LIKE ? ESCAPE '\\' "
            "OR e.task_id LIKE ? ESCAPE '\\' "
            "OR e.event_id LIKE ? ESCAPE '\\')");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("e.created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("e.created_at <= ?");
    }
    std::int64_t cursor_time = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_time, cursor_id))
        {
            return common::Result<std::string>::Err(InvalidCursor());
        }
        clauses.emplace_back(
            "(e.created_at < ? OR (e.created_at = ? AND e.event_id < ?))");
    }
    std::string sql =
        "SELECT e.event_id, e.task_id, e.turn_id, e.sequence, "
        "e.payload_json, e.created_at, ";
    sql += has_tasks ? "t.session_id, t.agent_id" : "'' , ''";
    sql += " FROM agent_events e";
    if (has_tasks)
    {
        sql += " LEFT JOIN agent_tasks t ON t.task_id = e.task_id";
    }
    sql += " WHERE " + JoinClauses(clauses);
    sql += " ORDER BY e.created_at DESC, e.event_id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    if (!options.task_id.empty())
    {
        statement.BindText(parameter++, options.task_id);
    }
    if (has_tasks && !options.session_id.empty())
    {
        statement.BindText(parameter++, options.session_id);
    }
    if (!options.tool_id.empty())
    {
        // Stored payloads serialize object keys in sorted order, so an exact
        // quoted member match cannot collide with a longer tool name.
        std::string escaped = LikeContains(options.tool_id);
        escaped = escaped.substr(1, escaped.size() - 2);
        statement.BindText(parameter++,
                           "%\"tool\":\"" + escaped + "\"%");
    }
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        statement.BindText(parameter++, pattern);
        statement.BindText(parameter++, pattern);
        statement.BindText(parameter++, pattern);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_time);
        statement.BindInt64(parameter++, cursor_time);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter, static_cast<std::int64_t>(limit + 1));

    struct FinishInfo
    {
        bool found = false;
        std::string event_id;
        std::int64_t finished_at = 0;
        double duration_ms = 0.0;
        bool has_duration = false;
        std::int64_t result_bytes = 0;
        bool has_result_bytes = false;
        std::string outcome;
        std::string tool;
    };
    using FinishMap = std::unordered_map<std::string, FinishInfo>;
    std::unordered_map<std::string, FinishMap> finishes;
    const auto load_finishes = [&](const std::string& task_id) -> FinishMap& {
        FinishMap& known = finishes[task_id];
        if (!known.empty())
        {
            return known;
        }
        Statement finish(
            m_Db,
            "SELECT event_id, payload_json, created_at FROM agent_events "
            "WHERE task_id = ? AND kind = 'tool_call_finished' "
            "ORDER BY sequence;",
            &error);
        if (!finish.ok())
        {
            return known;
        }
        finish.BindText(1, task_id);
        while (finish.Step())
        {
            sqlite3_stmt* row = finish.get();
            const JsonValue payload = JsonValue::Parse(Text(row, 1));
            const std::string call_id =
                payload.IsObject()
                    ? payload.StringOr("tool_call_id", std::string())
                    : std::string();
            if (call_id.empty())
            {
                continue;
            }
            FinishInfo info;
            info.found = true;
            info.event_id = Text(row, 0);
            info.finished_at = Integer(row, 2);
            if (payload.IsObject())
            {
                info.tool = payload.StringOr("tool", std::string());
                info.outcome = payload.StringOr("outcome", std::string());
                const JsonValue* duration = payload.Find("duration_ms");
                if (duration != nullptr && duration->IsNumber())
                {
                    info.duration_ms = duration->AsDouble();
                    info.has_duration = true;
                }
                const JsonValue* bytes = payload.Find("result_bytes");
                if (bytes != nullptr && bytes->IsNumber())
                {
                    info.result_bytes = bytes->AsInt();
                    info.has_result_bytes = true;
                }
            }
            known[call_id] = std::move(info);
        }
        return known;
    };

    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        const std::string event_id = Text(row, 0);
        const std::string task_id = Text(row, 1);
        const std::int64_t started_at = Integer(row, 5);
        const JsonValue payload = JsonValue::Parse(Text(row, 4));
        const std::string tool_id =
            payload.IsObject()
                ? payload.StringOr("tool", std::string())
                : std::string();
        const std::string call_id =
            payload.IsObject()
                ? payload.StringOr("tool_call_id", std::string())
                : std::string();
        if (!options.tool_id.empty() && tool_id != options.tool_id)
        {
            continue;
        }
        Object item;
        item["tool_call_id"] =
            call_id.empty() ? JsonValue() : JsonValue(call_id);
        item["event_id"] = JsonValue(event_id);
        item["task_id"] = JsonValue(task_id);
        item["turn_id"] = JsonValue(Text(row, 2));
        item["sequence"] = JsonValue(Integer(row, 3));
        item["session_id"] = JsonValue(Text(row, 6));
        item["agent_id"] = JsonValue(Text(row, 7));
        item["tool_id"] = JsonValue(tool_id);
        item["started_at"] = JsonValue(started_at);
        item["outcome"] = JsonValue("started");
        item["finished_at"] = JsonValue();
        item["duration_ms"] = JsonValue();
        item["result_bytes"] = JsonValue();
        const FinishInfo* finish = nullptr;
        if (!call_id.empty())
        {
            const FinishMap& known = load_finishes(task_id);
            const auto found = known.find(call_id);
            if (found != known.end())
            {
                finish = &found->second;
            }
        }
        if (finish != nullptr)
        {
            item["finished_at"] = JsonValue(finish->finished_at);
            item["outcome"] = JsonValue(
                finish->outcome.empty() ? "finished" : finish->outcome);
            if (finish->has_duration)
            {
                item["duration_ms"] = JsonValue(finish->duration_ms);
            }
            if (finish->has_result_bytes)
            {
                item["result_bytes"] =
                    JsonValue(finish->result_bytes);
            }
            item["finish_event_id"] = JsonValue(finish->event_id);
        }
        items.emplace_back(std::move(item));
        next_cursor = EncodeListCursor(started_at, event_id);
    }
    const std::size_t returned = items.size();
    const std::string index_warning =
        IndexWarning(m_Db, "agent_events_by_kind_created");
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    root["derived_from"] = JsonValue("agent_events");
    root["index_status"] =
        JsonValue(index_warning.empty() ? "ok" : "legacy_or_missing");
    AddListPage(root, limit, returned, has_more, next_cursor, true,
                index_warning);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleQueries::TaskToolCalls(
    const std::string& task_id, const ListOptions& options) const
{
    ListOptions scoped = options;
    scoped.task_id = task_id;
    return ToolCalls(scoped);
}

common::Result<std::string> ConsoleQueries::AgentsObserved(
    const ListOptions& options) const
{
    const std::size_t limit = EffectiveListLimit(options.limit);
    if (!TableExists(m_Db, "agent_tasks"))
    {
        Object root;
        Array items;
        root["items"] = JsonValue(std::move(items));
        root["source"] = JsonValue("agent_tasks");
        AddListPage(root, limit, 0, false, "", false, "agent_tasks_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    std::vector<std::string> clauses;
    if (!options.agent_id.empty())
    {
        clauses.emplace_back("agent_id = ?");
    }
    if (!options.q.empty())
    {
        clauses.emplace_back("agent_id LIKE ? ESCAPE '\\'");
    }
    std::string sql =
        "SELECT agent_id, COUNT(*) AS tasks, "
        "SUM(CASE WHEN status IN (0,1,2,3) THEN 1 ELSE 0 END) AS active, "
        "SUM(CASE WHEN status = 4 THEN 1 ELSE 0 END) AS completed, "
        "SUM(CASE WHEN status = 5 THEN 1 ELSE 0 END) AS failed, "
        "SUM(CASE WHEN status = 6 THEN 1 ELSE 0 END) AS cancelled, "
        "MAX(updated_at) AS last_seen FROM agent_tasks";
    if (!clauses.empty())
    {
        sql += " WHERE " + JoinClauses(clauses);
    }
    sql += " GROUP BY agent_id ORDER BY last_seen DESC, agent_id DESC LIMIT ?;";
    common::Error error;
    Statement statement(m_Db, sql.c_str(), &error);
    if (!statement.ok())
    {
        return common::Result<std::string>::Err(error);
    }
    int parameter = 1;
    if (!options.agent_id.empty())
    {
        statement.BindText(parameter++, options.agent_id);
    }
    if (!options.q.empty())
    {
        statement.BindText(parameter++, LikeContains(options.q));
    }
    statement.BindInt64(parameter, static_cast<std::int64_t>(limit + 1));
    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        sqlite3_stmt* row = statement.get();
        Object item;
        const std::string agent_id = Text(row, 0);
        const std::int64_t last_seen = Integer(row, 6);
        item["agent_id"] = JsonValue(agent_id);
        item["tasks"] = JsonValue(Integer(row, 1));
        item["active_tasks"] = JsonValue(Integer(row, 2));
        item["completed_tasks"] = JsonValue(Integer(row, 3));
        item["failed_tasks"] = JsonValue(Integer(row, 4));
        item["cancelled_tasks"] = JsonValue(Integer(row, 5));
        item["last_seen_at"] = JsonValue(last_seen);
        item["executor_id"] = JsonValue();
        item["model"] = JsonValue();
        item["provider"] = JsonValue();
        items.emplace_back(std::move(item));
        next_cursor = EncodeListCursor(last_seen, agent_id);
    }
    const std::size_t returned = items.size();
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    root["source"] = JsonValue("agent_tasks aggregation");
    root["registry_available"] = JsonValue(false);
    root["note"] = JsonValue(
        "observed aggregation only; executor/model are not stored on tasks");
    AddListPage(root, limit, returned, has_more, next_cursor, true);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

} // namespace klina::console
