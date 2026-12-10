#include "klina/storage/Migrations.h"

#include <sqlite3.h>

#include <array>
#include <optional>
#include <string>

namespace klina::storage
{

namespace
{

struct Migration
{
    int version;
    const char* sql;
};

constexpr std::array<Migration, 8> kMigrations = {{
    {1,
     R"sql(
CREATE TABLE IF NOT EXISTS audit_logs (
    audit_id TEXT PRIMARY KEY NOT NULL,
    phase INTEGER NOT NULL,
    command_record_id TEXT NOT NULL,
    attempt_id TEXT NOT NULL,
    tool_call_id TEXT NOT NULL,
    idempotency_key TEXT NOT NULL,
    submission_id TEXT NOT NULL,
    principal_id TEXT NOT NULL,
    task_id TEXT NOT NULL,
    correlation_id TEXT NOT NULL,
    tool_id TEXT NOT NULL,
    summary TEXT NOT NULL,
    detail TEXT NOT NULL,
    created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS audit_logs_by_command
    ON audit_logs (command_record_id, created_at);

CREATE TABLE IF NOT EXISTS command_records (
    id TEXT PRIMARY KEY NOT NULL,
    idempotency_key TEXT NOT NULL UNIQUE,
    submission_id TEXT NOT NULL UNIQUE,
    retry_request_id TEXT UNIQUE,
    request_fingerprint TEXT NOT NULL,
    principal_id TEXT NOT NULL,
    tool_call_id TEXT NOT NULL,
    task_id TEXT NOT NULL,
    turn_id TEXT NOT NULL,
    session_id TEXT NOT NULL,
    correlation_id TEXT NOT NULL,
    tool_id TEXT NOT NULL,
    schema_version TEXT NOT NULL,
    arguments_json TEXT NOT NULL,
    state INTEGER NOT NULL,
    attempt_count INTEGER NOT NULL,
    last_message TEXT NOT NULL,
    last_detail TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS command_attempts (
    attempt_id TEXT PRIMARY KEY NOT NULL,
    command_record_id TEXT NOT NULL
        REFERENCES command_records (id) ON DELETE CASCADE,
    attempt_no INTEGER NOT NULL,
    state INTEGER NOT NULL,
    failure_class INTEGER NOT NULL,
    entered_sending INTEGER NOT NULL,
    bytes_written INTEGER NOT NULL,
    provably_unsent INTEGER NOT NULL,
    evidence_kind TEXT NOT NULL,
    message TEXT NOT NULL,
    detail TEXT NOT NULL,
    verified INTEGER NOT NULL,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL,
    UNIQUE (command_record_id, attempt_no)
);
CREATE INDEX IF NOT EXISTS command_attempts_by_command
    ON command_attempts (command_record_id, attempt_no);

CREATE TABLE IF NOT EXISTS recovery_ledger (
    attempt_id TEXT PRIMARY KEY NOT NULL,
    command_record_id TEXT NOT NULL,
    state INTEGER NOT NULL,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS recovery_ledger_unresolved
    ON recovery_ledger (state);
)sql"},
    {2,
     R"sql(
CREATE TABLE IF NOT EXISTS agent_tasks (
    task_id TEXT PRIMARY KEY NOT NULL,
    session_id TEXT NOT NULL,
    correlation_id TEXT NOT NULL,
    request_text TEXT NOT NULL,
    agent_id TEXT NOT NULL,
    status INTEGER NOT NULL,
    attempts INTEGER NOT NULL,
    result_json TEXT NOT NULL,
    error_code TEXT NOT NULL,
    error_message TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS agent_tasks_by_session
    ON agent_tasks (session_id, created_at);

CREATE TABLE IF NOT EXISTS agent_events (
    event_id TEXT PRIMARY KEY NOT NULL,
    task_id TEXT NOT NULL REFERENCES agent_tasks (task_id) ON DELETE CASCADE,
    sequence INTEGER NOT NULL,
    kind TEXT NOT NULL,
    payload_json TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    UNIQUE (task_id, sequence)
);
CREATE INDEX IF NOT EXISTS agent_events_by_task
    ON agent_events (task_id, sequence);
)sql"},
    {3,
     R"sql(
ALTER TABLE agent_tasks ADD COLUMN turn_id TEXT NOT NULL DEFAULT '';
ALTER TABLE agent_tasks ADD COLUMN selection TEXT NOT NULL DEFAULT '';
ALTER TABLE agent_events ADD COLUMN turn_id TEXT NOT NULL DEFAULT '';
)sql"},
    {4,
     R"sql(
CREATE TABLE IF NOT EXISTS sessions (
    session_id TEXT PRIMARY KEY NOT NULL,
    title TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS sessions_by_updated
    ON sessions (updated_at);

CREATE TABLE IF NOT EXISTS messages (
    message_id TEXT PRIMARY KEY NOT NULL,
    session_id TEXT NOT NULL REFERENCES sessions (session_id) ON DELETE CASCADE,
    turn_id TEXT NOT NULL,
    role INTEGER NOT NULL,
    text TEXT NOT NULL,
    created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS messages_by_session
    ON messages (session_id, created_at);

CREATE TABLE IF NOT EXISTS memory_records (
    memory_id TEXT PRIMARY KEY NOT NULL,
    owner_id TEXT NOT NULL,
    kind INTEGER NOT NULL,
    key TEXT NOT NULL,
    value TEXT NOT NULL,
    user_approved INTEGER NOT NULL,
    created_at INTEGER NOT NULL,
    expires_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS memory_by_owner
    ON memory_records (owner_id, created_at);
)sql"},
    {5,
     R"sql(
CREATE UNIQUE INDEX IF NOT EXISTS idx_agent_events_terminal
    ON agent_events (task_id)
    WHERE kind IN ('completed', 'failed', 'cancelled');
)sql"},
    {6,
     R"sql(
ALTER TABLE memory_records ADD COLUMN project_id TEXT NOT NULL DEFAULT '';
ALTER TABLE memory_records ADD COLUMN tags TEXT NOT NULL DEFAULT '';
ALTER TABLE memory_records ADD COLUMN source_type INTEGER NOT NULL DEFAULT 0;
ALTER TABLE memory_records ADD COLUMN source_id TEXT NOT NULL DEFAULT '';
ALTER TABLE memory_records ADD COLUMN validation_status INTEGER NOT NULL DEFAULT 0;
ALTER TABLE memory_records ADD COLUMN updated_at INTEGER NOT NULL DEFAULT 0;
ALTER TABLE memory_records ADD COLUMN last_used_at INTEGER NOT NULL DEFAULT 0;
ALTER TABLE memory_records ADD COLUMN version INTEGER NOT NULL DEFAULT 1;
ALTER TABLE memory_records ADD COLUMN supersedes TEXT NOT NULL DEFAULT '';
ALTER TABLE memory_records ADD COLUMN legacy INTEGER NOT NULL DEFAULT 1;
-- Old rows were written only through the explicit-consent path. Their source
-- is therefore user_explicit and their validation is verified; every other
-- new field keeps a neutral default. They are marked legacy so callers can
-- distinguish them from records written under the v6 rules.
UPDATE memory_records SET updated_at = created_at WHERE updated_at = 0;
UPDATE memory_records SET validation_status = 2 WHERE user_approved != 0;
CREATE INDEX IF NOT EXISTS memory_by_identity
    ON memory_records (owner_id, project_id, kind, key, version);
CREATE INDEX IF NOT EXISTS memory_by_scope
    ON memory_records (owner_id, kind, validation_status, updated_at);
)sql"},
    {7,
     R"sql(
-- Console history lists order by an immutable timestamp plus the row id.
-- These indexes serve the keyset (created_at DESC, id DESC) cursors used by
-- M9a. They are additive; no table is rebuilt and no row is rewritten.
CREATE INDEX IF NOT EXISTS agent_tasks_by_created
    ON agent_tasks (created_at DESC, task_id DESC);
CREATE INDEX IF NOT EXISTS audit_logs_by_created
    ON audit_logs (created_at DESC, audit_id DESC);
CREATE INDEX IF NOT EXISTS command_records_by_created
    ON command_records (created_at DESC, id DESC);
CREATE INDEX IF NOT EXISTS agent_events_by_kind_created
    ON agent_events (kind, created_at DESC, event_id DESC);
)sql"},
    {8,
     R"sql(
-- Candidate narrowing for recall. Expiry, rejection and supersession are
-- applied in the query; this index keeps the owner's valid rows in the
-- store's pagination order. Additive: no row is rewritten.
CREATE INDEX IF NOT EXISTS memory_recall_candidates
    ON memory_records (owner_id, updated_at DESC, memory_id DESC);
)sql"},
}};

// Returns the first task that already has more than one persisted terminal
// event. The v5 unique index cannot be created while such a row exists, and
// the migration must never delete audit history to make it fit. The caller
// holds the database mutex.
common::Result<std::optional<std::string>> FindDuplicateTerminalTask(
    SqliteDatabase& database)
{
    sqlite3_stmt* statement = nullptr;
    const char* sql =
        "SELECT task_id FROM agent_events "
        "WHERE kind IN ('completed', 'failed', 'cancelled') "
        "GROUP BY task_id HAVING COUNT(*) > 1 LIMIT 1;";
    if (sqlite3_prepare_v2(database.Handle(), sql, -1, &statement, nullptr)
        != SQLITE_OK)
    {
        return common::Result<std::optional<std::string>>::Err(
            common::MakeError(
                common::ErrorCode::Internal,
                std::string("could not check terminal events: ")
                    + sqlite3_errmsg(database.Handle())));
    }
    std::optional<std::string> duplicate;
    const int status = sqlite3_step(statement);
    if (status == SQLITE_ROW)
    {
        const unsigned char* text = sqlite3_column_text(statement, 0);
        if (text != nullptr)
        {
            duplicate = reinterpret_cast<const char*>(text);
        }
    }
    else if (status != SQLITE_DONE)
    {
        const std::string message = sqlite3_errmsg(database.Handle());
        sqlite3_finalize(statement);
        return common::Result<std::optional<std::string>>::Err(
            common::MakeError(
                common::ErrorCode::Internal,
                "could not check terminal events: " + message));
    }
    sqlite3_finalize(statement);
    return common::Result<std::optional<std::string>>::Ok(
        std::move(duplicate));
}

} // namespace

common::Result<void> Migrate(SqliteDatabase& database)
{
    std::lock_guard<std::mutex> lock(database.Mutex());
    const int current = database.UserVersion();
    if (current < 0)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal, "could not read schema version"));
    }
    if (current > kSchemaVersion)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "database schema is newer than this build"));
    }
    for (const Migration& migration : kMigrations)
    {
        if (migration.version <= current)
        {
            continue;
        }
        if (migration.version == 5)
        {
            // The partial unique index is a database-level assertion. If a
            // historical database already violates it, stop before touching
            // anything: reconciling those rows is a human decision and the
            // migration must never delete audit events to fit the index.
            const common::Result<std::optional<std::string>> duplicate =
                FindDuplicateTerminalTask(database);
            if (!duplicate.ok())
            {
                return common::Result<void>::Err(duplicate.GetError());
            }
            if (duplicate.Value().has_value())
            {
                return common::Result<void>::Err(common::MakeError(
                    common::ErrorCode::RecoveryRequired,
                    "database has multiple terminal events for task "
                        + *duplicate.Value()
                        + "; reconcile them before upgrading to schema v5"));
            }
        }
        if (!database.Exec("BEGIN IMMEDIATE;").ok())
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Internal, "could not begin migration"));
        }
        const common::Result<void> applied = database.Exec(migration.sql);
        if (!applied.ok())
        {
            static_cast<void>(database.Exec("ROLLBACK;"));
            return common::Result<void>::Err(applied.GetError());
        }
        const common::Result<void> version =
            database.SetUserVersion(migration.version);
        if (!version.ok())
        {
            static_cast<void>(database.Exec("ROLLBACK;"));
            return common::Result<void>::Err(version.GetError());
        }
        if (!database.Exec("COMMIT;").ok())
        {
            static_cast<void>(database.Exec("ROLLBACK;"));
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Internal, "could not commit migration"));
        }
    }
    return common::Result<void>::Ok();
}

} // namespace klina::storage
