#include "klina/storage/SqliteStores.h"

#include <sqlite3.h>

#include <chrono>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/storage/Migrations.h"

namespace klina::storage
{

namespace
{

using klina::common::Error;
using klina::common::ErrorCode;
using klina::common::MakeError;
using klina::common::Result;
using klina::common::Timestamp;
using klina::common::UnixMillis;
using klina::security::AttemptState;
using klina::security::AuditPhase;
using klina::security::CommandState;
using klina::security::SagaState;

class Statement
{
public:
    Statement(sqlite3* database, const char* sql)
        : m_Database(database)
    {
        m_Status =
            sqlite3_prepare_v2(database, sql, -1, &m_Statement, nullptr);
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

    bool ok() const { return m_Status == SQLITE_OK; }

    Error ErrorFor(const char* what) const
    {
        return MakeError(ErrorCode::Internal,
                         std::string("sqlite ") + what + ": "
                             + sqlite3_errmsg(m_Database));
    }

    void BindText(int index, const std::string& value)
    {
        sqlite3_bind_text(m_Statement, index, value.c_str(),
                          static_cast<int>(value.size()), SQLITE_TRANSIENT);
    }

    void BindNull(int index)
    {
        sqlite3_bind_null(m_Statement, index);
    }

    void BindInt(int index, std::int64_t value)
    {
        sqlite3_bind_int64(m_Statement, index, value);
    }

    // Returns SQLITE_ROW, SQLITE_DONE or SQLITE_ERROR.
    int Step()
    {
        m_Status = sqlite3_step(m_Statement);
        return m_Status;
    }

    std::string Text(int column) const
    {
        const unsigned char* text = sqlite3_column_text(m_Statement, column);
        return text != nullptr
            ? reinterpret_cast<const char*>(text)
            : std::string();
    }

    std::int64_t Int(int column) const
    {
        return sqlite3_column_int64(m_Statement, column);
    }

    bool IsNull(int column) const
    {
        return sqlite3_column_type(m_Statement, column) == SQLITE_NULL;
    }

private:
    sqlite3* m_Database = nullptr;
    sqlite3_stmt* m_Statement = nullptr;
    int m_Status = SQLITE_ERROR;
};

bool ConstraintFailure(int status)
{
    return status == SQLITE_CONSTRAINT
        || (status & 0xFF) == SQLITE_CONSTRAINT;
}

template <typename Id>
std::string IdText(const Id& id)
{
    return id.Value().ToString();
}

template <typename Id>
Id IdFromText(const std::string& text)
{
    common::Uuid uuid;
    if (!common::Uuid::TryParse(text, uuid))
    {
        return Id();
    }
    return Id(uuid);
}

Timestamp TimestampFrom(std::int64_t millis)
{
    return Timestamp(std::chrono::milliseconds(millis));
}

std::string ArgumentsToJson(const domain::ToolArguments& arguments)
{
    common::JsonValue::Object object;
    for (const auto& entry : arguments)
    {
        object.emplace(entry.first, common::JsonValue(entry.second));
    }
    return common::JsonValue(std::move(object)).Dump();
}

domain::ToolArguments ArgumentsFromJson(const std::string& text)
{
    domain::ToolArguments arguments;
    common::JsonValue value;
    if (!common::JsonValue::TryParse(text, value) || !value.IsObject())
    {
        return arguments;
    }
    for (const auto& entry : value.Members())
    {
        if (entry.second.IsString())
        {
            arguments.emplace(entry.first, entry.second.AsString());
        }
    }
    return arguments;
}

constexpr int kSagaResolved = static_cast<int>(SagaState::Resolved);

} // namespace

SqliteTransaction::SqliteTransaction(SqliteDatabase& database)
    : m_Database(database)
{
}

SqliteTransaction::~SqliteTransaction()
{
    static_cast<void>(Rollback());
}

Result<void> SqliteTransaction::Begin()
{
    const Result<void> begun = m_Database.Exec("BEGIN IMMEDIATE;");
    if (begun.ok())
    {
        m_Active = true;
    }
    return begun;
}

Result<void> SqliteTransaction::Commit()
{
    if (!m_Active)
    {
        return Result<void>::Ok();
    }
    const Result<void> committed = m_Database.Exec("COMMIT;");
    // A failed COMMIT does not tell us whether SQLite kept the transaction
    // open. Ask the connection instead of assuming either outcome.
    m_Active = sqlite3_get_autocommit(m_Database.Handle()) == 0;
    return committed;
}

Result<void> SqliteTransaction::Rollback()
{
    if (!m_Active)
    {
        return Result<void>::Ok();
    }
    const Result<void> rolled = m_Database.Exec("ROLLBACK;");
    m_Active = sqlite3_get_autocommit(m_Database.Handle()) == 0;
    return rolled;
}

SqliteStores::SqliteStores(std::shared_ptr<SqliteDatabase> database)
    : m_Database(std::move(database))
{
}

SqliteStores::~SqliteStores() = default;

Result<std::shared_ptr<SqliteStores>> SqliteStores::Open(
    const std::string& path)
{
    auto database = SqliteDatabase::Open(path);
    if (!database.ok())
    {
        return Result<std::shared_ptr<SqliteStores>>::Err(
            database.GetError());
    }
    const Result<void> migrated = Migrate(*database.Value());
    if (!migrated.ok())
    {
        return Result<std::shared_ptr<SqliteStores>>::Err(
            migrated.GetError());
    }
    return Result<std::shared_ptr<SqliteStores>>::Ok(
        std::shared_ptr<SqliteStores>(
            new SqliteStores(database.Value())));
}

// ---------------------------------------------------------------------------
// Audit
// ---------------------------------------------------------------------------

Result<domain::AuditId> SqliteStores::InsertAudit(
    const security::AuditRecord& record)
{
    Statement statement(
        m_Database->Handle(),
        "INSERT INTO audit_logs (audit_id, phase, command_record_id, "
        "attempt_id, tool_call_id, idempotency_key, submission_id, "
        "principal_id, task_id, correlation_id, tool_id, summary, detail, "
        "created_at) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?);");
    if (!statement.ok())
    {
        return Result<domain::AuditId>::Err(statement.ErrorFor("prepare"));
    }
    statement.BindText(1, IdText(record.audit_id));
    statement.BindInt(2, static_cast<int>(record.phase));
    statement.BindText(3, IdText(record.command_record_id));
    statement.BindText(4, IdText(record.attempt_id));
    statement.BindText(5, IdText(record.tool_call_id));
    statement.BindText(6, IdText(record.idempotency_key));
    statement.BindText(7, IdText(record.submission_id));
    statement.BindText(8, IdText(record.principal_id));
    statement.BindText(9, IdText(record.task_id));
    statement.BindText(10, IdText(record.correlation_id));
    statement.BindText(11, record.tool_id);
    statement.BindText(12, record.summary);
    statement.BindText(13, record.detail);
    statement.BindInt(14, UnixMillis(record.created_at));
    const int status = statement.Step();
    if (status != SQLITE_DONE)
    {
        if (ConstraintFailure(status))
        {
            return Result<domain::AuditId>::Err(
                MakeError(ErrorCode::Conflict, "duplicate audit id"));
        }
        return Result<domain::AuditId>::Err(statement.ErrorFor("insert"));
    }
    return Result<domain::AuditId>::Ok(record.audit_id);
}

Result<domain::AuditId> SqliteStores::Write(security::AuditRecord record)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    if (record.audit_id.IsNil())
    {
        record.audit_id = domain::AuditId(common::Uuid::Generate());
    }
    if (UnixMillis(record.created_at) == 0)
    {
        record.created_at = common::Now();
    }
    return InsertAudit(record);
}

std::vector<security::AuditRecord> SqliteStores::FindByCommand(
    domain::CommandRecordId command_record_id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "SELECT audit_id, phase, command_record_id, attempt_id, tool_call_id, "
        "idempotency_key, submission_id, principal_id, task_id, "
        "correlation_id, tool_id, summary, detail, created_at FROM audit_logs "
        "WHERE command_record_id = ? ORDER BY created_at, rowid;");
    std::vector<security::AuditRecord> rows;
    if (!statement.ok())
    {
        return rows;
    }
    statement.BindText(1, IdText(command_record_id));
    while (statement.Step() == SQLITE_ROW)
    {
        security::AuditRecord row;
        row.audit_id = IdFromText<domain::AuditId>(statement.Text(0));
        row.phase = static_cast<AuditPhase>(statement.Int(1));
        row.command_record_id =
            IdFromText<domain::CommandRecordId>(statement.Text(2));
        row.attempt_id = IdFromText<domain::AttemptId>(statement.Text(3));
        row.tool_call_id =
            IdFromText<domain::ToolCallId>(statement.Text(4));
        row.idempotency_key =
            IdFromText<domain::IdempotencyKey>(statement.Text(5));
        row.submission_id =
            IdFromText<domain::SubmissionId>(statement.Text(6));
        row.principal_id =
            IdFromText<domain::PrincipalId>(statement.Text(7));
        row.task_id = IdFromText<domain::TaskId>(statement.Text(8));
        row.correlation_id =
            IdFromText<domain::CorrelationId>(statement.Text(9));
        row.tool_id = statement.Text(10);
        row.summary = statement.Text(11);
        row.detail = statement.Text(12);
        row.created_at = TimestampFrom(statement.Int(13));
        rows.push_back(std::move(row));
    }
    return rows;
}

// ---------------------------------------------------------------------------
// Command journal
// ---------------------------------------------------------------------------

Result<void> SqliteStores::InsertAttempt(
    domain::CommandRecordId command_record_id,
    const security::CommandAttempt& attempt)
{
    Statement statement(
        m_Database->Handle(),
        "INSERT INTO command_attempts (attempt_id, command_record_id, "
        "attempt_no, state, failure_class, entered_sending, bytes_written, "
        "provably_unsent, evidence_kind, message, detail, verified, "
        "created_at, updated_at) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?);");
    if (!statement.ok())
    {
        return Result<void>::Err(statement.ErrorFor("prepare"));
    }
    statement.BindText(1, IdText(attempt.id));
    statement.BindText(2, IdText(command_record_id));
    statement.BindInt(3, attempt.attempt_no);
    statement.BindInt(4, static_cast<int>(attempt.state));
    statement.BindInt(5, static_cast<int>(attempt.failure));
    statement.BindInt(6, attempt.entered_sending ? 1 : 0);
    statement.BindInt(7, attempt.bytes_written ? 1 : 0);
    statement.BindInt(8, attempt.provably_unsent ? 1 : 0);
    statement.BindText(9, attempt.evidence_kind);
    statement.BindText(10, attempt.message);
    statement.BindText(11, attempt.detail);
    statement.BindInt(12, attempt.verified ? 1 : 0);
    statement.BindInt(13, UnixMillis(attempt.created_at));
    statement.BindInt(14, UnixMillis(attempt.updated_at));
    const int status = statement.Step();
    if (status != SQLITE_DONE)
    {
        if (ConstraintFailure(status))
        {
            return Result<void>::Err(
                MakeError(ErrorCode::Conflict, "duplicate attempt"));
        }
        return Result<void>::Err(statement.ErrorFor("insert"));
    }
    return Result<void>::Ok();
}

Result<void> SqliteStores::InsertRecord(
    const security::CommandRecord& record)
{
    Statement statement(
        m_Database->Handle(),
        "INSERT INTO command_records (id, idempotency_key, submission_id, "
        "retry_request_id, request_fingerprint, principal_id, tool_call_id, "
        "task_id, turn_id, session_id, correlation_id, tool_id, "
        "schema_version, arguments_json, state, attempt_count, last_message, "
        "last_detail, created_at, updated_at) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);");
    if (!statement.ok())
    {
        return Result<void>::Err(statement.ErrorFor("prepare"));
    }
    statement.BindText(1, IdText(record.id));
    statement.BindText(2, IdText(record.idempotency_key));
    statement.BindText(3, IdText(record.submission_id));
    if (record.retry_request_id.IsNil())
    {
        statement.BindNull(4);
    }
    else
    {
        statement.BindText(4, IdText(record.retry_request_id));
    }
    statement.BindText(5, record.request_fingerprint);
    statement.BindText(6, IdText(record.principal_id));
    statement.BindText(7, IdText(record.tool_call_id));
    statement.BindText(8, IdText(record.task_id));
    statement.BindText(9, IdText(record.turn_id));
    statement.BindText(10, IdText(record.session_id));
    statement.BindText(11, IdText(record.correlation_id));
    statement.BindText(12, record.tool_id);
    statement.BindText(13, record.schema_version);
    statement.BindText(14, ArgumentsToJson(record.arguments));
    statement.BindInt(15, static_cast<int>(record.state));
    statement.BindInt(16, record.attempt_count);
    statement.BindText(17, record.last_message);
    statement.BindText(18, record.last_detail);
    statement.BindInt(19, UnixMillis(record.created_at));
    statement.BindInt(20, UnixMillis(record.updated_at));
    const int status = statement.Step();
    if (status != SQLITE_DONE)
    {
        if (ConstraintFailure(status))
        {
            return Result<void>::Err(MakeError(
                ErrorCode::Conflict, "command record already exists"));
        }
        return Result<void>::Err(statement.ErrorFor("insert"));
    }
    for (const security::CommandAttempt& attempt : record.attempts)
    {
        const Result<void> inserted = InsertAttempt(record.id, attempt);
        if (!inserted.ok())
        {
            return inserted;
        }
    }
    return Result<void>::Ok();
}

Result<void> SqliteStores::UpdateRecord(
    const security::CommandRecord& record)
{
    Statement select(
        m_Database->Handle(),
        "SELECT idempotency_key, submission_id, request_fingerprint FROM "
        "command_records WHERE id = ?;");
    if (!select.ok())
    {
        return Result<void>::Err(select.ErrorFor("prepare"));
    }
    select.BindText(1, IdText(record.id));
    const int found = select.Step();
    if (found != SQLITE_ROW)
    {
        return Result<void>::Err(
            MakeError(ErrorCode::NotFound, "unknown command record"));
    }
    if (IdFromText<domain::IdempotencyKey>(select.Text(0))
            != record.idempotency_key
        || IdFromText<domain::SubmissionId>(select.Text(1))
            != record.submission_id
        || select.Text(2) != record.request_fingerprint)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::Conflict, "command identity cannot change"));
    }

    Statement update(
        m_Database->Handle(),
        "UPDATE command_records SET retry_request_id = ?, state = ?, "
        "attempt_count = ?, last_message = ?, last_detail = ?, updated_at = ? "
        "WHERE id = ?;");
    if (!update.ok())
    {
        return Result<void>::Err(update.ErrorFor("prepare"));
    }
    if (record.retry_request_id.IsNil())
    {
        update.BindNull(1);
    }
    else
    {
        update.BindText(1, IdText(record.retry_request_id));
    }
    update.BindInt(2, static_cast<int>(record.state));
    update.BindInt(3, record.attempt_count);
    update.BindText(4, record.last_message);
    update.BindText(5, record.last_detail);
    update.BindInt(6, UnixMillis(record.updated_at));
    update.BindText(7, IdText(record.id));
    const int status = update.Step();
    if (status != SQLITE_DONE)
    {
        if (ConstraintFailure(status))
        {
            return Result<void>::Err(MakeError(
                ErrorCode::Conflict, "retry request id already used"));
        }
        return Result<void>::Err(update.ErrorFor("update"));
    }

    // The record carries the full attempt history; replacing the rows keeps
    // every attempt and is a no-op for unchanged ones.
    Statement clear(
        m_Database->Handle(),
        "DELETE FROM command_attempts WHERE command_record_id = ?;");
    if (!clear.ok())
    {
        return Result<void>::Err(clear.ErrorFor("prepare"));
    }
    clear.BindText(1, IdText(record.id));
    if (clear.Step() != SQLITE_DONE)
    {
        return Result<void>::Err(clear.ErrorFor("delete"));
    }
    for (const security::CommandAttempt& attempt : record.attempts)
    {
        const Result<void> inserted = InsertAttempt(record.id, attempt);
        if (!inserted.ok())
        {
            return inserted;
        }
    }
    return Result<void>::Ok();
}

Result<security::CommandRecord> SqliteStores::Create(
    const security::CommandRecord& record)
{
    if (record.id.IsNil() || record.idempotency_key.IsNil()
        || record.submission_id.IsNil())
    {
        return Result<security::CommandRecord>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "command record needs id, key and submission"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return Result<security::CommandRecord>::Err(begun.GetError());
    }
    const Result<void> inserted = InsertRecord(record);
    if (!inserted.ok())
    {
        return Result<security::CommandRecord>::Err(
            inserted.GetError());
    }
    const Result<void> committed = transaction.Commit();
    if (!committed.ok())
    {
        return Result<security::CommandRecord>::Err(
            committed.GetError());
    }
    return Result<security::CommandRecord>::Ok(record);
}

Result<void> SqliteStores::Update(const security::CommandRecord& record)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return begun;
    }
    const Result<void> updated = UpdateRecord(record);
    if (!updated.ok())
    {
        return updated;
    }
    return transaction.Commit();
}

std::optional<security::CommandRecord> SqliteStores::LoadRecord(
    const std::string& id) const
{
    Statement statement(
        m_Database->Handle(),
        "SELECT id, idempotency_key, submission_id, retry_request_id, "
        "request_fingerprint, principal_id, tool_call_id, task_id, turn_id, "
        "session_id, correlation_id, tool_id, schema_version, "
        "arguments_json, state, attempt_count, last_message, last_detail, "
        "created_at, updated_at FROM command_records WHERE id = ?;");
    if (!statement.ok())
    {
        return std::nullopt;
    }
    statement.BindText(1, id);
    if (statement.Step() != SQLITE_ROW)
    {
        return std::nullopt;
    }
    security::CommandRecord record;
    record.id = IdFromText<domain::CommandRecordId>(statement.Text(0));
    record.idempotency_key =
        IdFromText<domain::IdempotencyKey>(statement.Text(1));
    record.submission_id =
        IdFromText<domain::SubmissionId>(statement.Text(2));
    if (!statement.IsNull(3))
    {
        record.retry_request_id =
            IdFromText<domain::RetryRequestId>(statement.Text(3));
    }
    record.request_fingerprint = statement.Text(4);
    record.principal_id =
        IdFromText<domain::PrincipalId>(statement.Text(5));
    record.tool_call_id =
        IdFromText<domain::ToolCallId>(statement.Text(6));
    record.task_id = IdFromText<domain::TaskId>(statement.Text(7));
    record.turn_id = IdFromText<domain::TurnId>(statement.Text(8));
    record.session_id = IdFromText<domain::SessionId>(statement.Text(9));
    record.correlation_id =
        IdFromText<domain::CorrelationId>(statement.Text(10));
    record.tool_id = statement.Text(11);
    record.schema_version = statement.Text(12);
    record.arguments = ArgumentsFromJson(statement.Text(13));
    record.state = static_cast<CommandState>(statement.Int(14));
    record.attempt_count =
        static_cast<domain::AttemptNo>(statement.Int(15));
    record.last_message = statement.Text(16);
    record.last_detail = statement.Text(17);
    record.created_at = TimestampFrom(statement.Int(18));
    record.updated_at = TimestampFrom(statement.Int(19));

    Statement attempts(
        m_Database->Handle(),
        "SELECT attempt_id, attempt_no, state, failure_class, "
        "entered_sending, bytes_written, provably_unsent, evidence_kind, "
        "message, detail, verified, created_at, updated_at FROM "
        "command_attempts WHERE command_record_id = ? ORDER BY attempt_no;");
    if (!attempts.ok())
    {
        return std::nullopt;
    }
    attempts.BindText(1, id);
    while (attempts.Step() == SQLITE_ROW)
    {
        security::CommandAttempt attempt;
        attempt.id = IdFromText<domain::AttemptId>(attempts.Text(0));
        attempt.attempt_no =
            static_cast<domain::AttemptNo>(attempts.Int(1));
        attempt.state = static_cast<AttemptState>(attempts.Int(2));
        attempt.failure =
            static_cast<domain::FailureClass>(attempts.Int(3));
        attempt.entered_sending = attempts.Int(4) != 0;
        attempt.bytes_written = attempts.Int(5) != 0;
        attempt.provably_unsent = attempts.Int(6) != 0;
        attempt.evidence_kind = attempts.Text(7);
        attempt.message = attempts.Text(8);
        attempt.detail = attempts.Text(9);
        attempt.verified = attempts.Int(10) != 0;
        attempt.created_at = TimestampFrom(attempts.Int(11));
        attempt.updated_at = TimestampFrom(attempts.Int(12));
        record.attempts.push_back(std::move(attempt));
    }
    return record;
}

std::optional<security::CommandRecord> SqliteStores::FindByText(
    const char* sql, const std::string& value) const
{
    Statement statement(m_Database->Handle(), sql);
    if (!statement.ok())
    {
        return std::nullopt;
    }
    statement.BindText(1, value);
    if (statement.Step() != SQLITE_ROW)
    {
        return std::nullopt;
    }
    return LoadRecord(statement.Text(0));
}

std::optional<security::CommandRecord> SqliteStores::FindByKey(
    domain::IdempotencyKey key) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    return FindByText(
        "SELECT id FROM command_records WHERE idempotency_key = ?;",
        IdText(key));
}

std::optional<security::CommandRecord> SqliteStores::FindBySubmission(
    domain::SubmissionId submission_id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    return FindByText(
        "SELECT id FROM command_records WHERE submission_id = ?;",
        IdText(submission_id));
}

std::optional<security::CommandRecord> SqliteStores::Find(
    domain::CommandRecordId id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    return LoadRecord(IdText(id));
}

std::optional<security::CommandRecord> SqliteStores::FindByRetryRequest(
    domain::RetryRequestId retry_request_id) const
{
    if (retry_request_id.IsNil())
    {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    return FindByText(
        "SELECT id FROM command_records WHERE retry_request_id = ?;",
        IdText(retry_request_id));
}

// ---------------------------------------------------------------------------
// Saga ledger
// ---------------------------------------------------------------------------

std::optional<security::SagaEntry> SqliteStores::LoadSaga(
    const std::string& attempt_id) const
{
    Statement statement(
        m_Database->Handle(),
        "SELECT attempt_id, command_record_id, state, created_at, updated_at "
        "FROM recovery_ledger WHERE attempt_id = ?;");
    if (!statement.ok())
    {
        return std::nullopt;
    }
    statement.BindText(1, attempt_id);
    if (statement.Step() != SQLITE_ROW)
    {
        return std::nullopt;
    }
    security::SagaEntry entry;
    entry.attempt_id = IdFromText<domain::AttemptId>(statement.Text(0));
    entry.command_record_id =
        IdFromText<domain::CommandRecordId>(statement.Text(1));
    entry.state = static_cast<SagaState>(statement.Int(2));
    entry.created_at = TimestampFrom(statement.Int(3));
    entry.updated_at = TimestampFrom(statement.Int(4));
    return entry;
}

std::optional<security::SagaEntry> SqliteStores::Find(
    domain::AttemptId attempt_id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    return LoadSaga(IdText(attempt_id));
}

Result<void> SqliteStores::Begin(
    domain::AttemptId attempt_id, domain::CommandRecordId command_record_id)
{
    if (attempt_id.IsNil() || command_record_id.IsNil())
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "saga entry needs an attempt and a command record"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    const std::optional<security::SagaEntry> existing =
        LoadSaga(IdText(attempt_id));
    if (existing.has_value())
    {
        if (existing->command_record_id != command_record_id)
        {
            return Result<void>::Err(MakeError(
                ErrorCode::Conflict,
                "attempt already belongs to another command"));
        }
        return Result<void>::Ok();
    }
    const Timestamp now = common::Now();
    Statement statement(
        m_Database->Handle(),
        "INSERT INTO recovery_ledger (attempt_id, command_record_id, state, "
        "created_at, updated_at) VALUES (?,?,?,?,?);");
    if (!statement.ok())
    {
        return Result<void>::Err(statement.ErrorFor("prepare"));
    }
    statement.BindText(1, IdText(attempt_id));
    statement.BindText(2, IdText(command_record_id));
    statement.BindInt(3, static_cast<int>(SagaState::Started));
    statement.BindInt(4, UnixMillis(now));
    statement.BindInt(5, UnixMillis(now));
    if (statement.Step() != SQLITE_DONE)
    {
        return Result<void>::Err(statement.ErrorFor("insert"));
    }
    return Result<void>::Ok();
}

Result<void> SqliteStores::Advance(domain::AttemptId attempt_id,
                                   SagaState next)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    const std::optional<security::SagaEntry> found =
        LoadSaga(IdText(attempt_id));
    if (!found.has_value())
    {
        return Result<void>::Err(
            MakeError(ErrorCode::NotFound, "unknown saga entry"));
    }
    const SagaState current = found->state;
    if (current == SagaState::Resolved)
    {
        return Result<void>::Err(
            MakeError(ErrorCode::Conflict, "saga entry is resolved"));
    }
    if (next == SagaState::Resolved)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "use Resolve to complete a saga entry"));
    }
    if (static_cast<int>(next) != static_cast<int>(current) + 1)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::Conflict,
            "saga state must advance one step at a time"));
    }
    Statement update(
        m_Database->Handle(),
        "UPDATE recovery_ledger SET state = ?, updated_at = ? WHERE "
        "attempt_id = ?;");
    if (!update.ok())
    {
        return Result<void>::Err(update.ErrorFor("prepare"));
    }
    update.BindInt(1, static_cast<int>(next));
    update.BindInt(2, UnixMillis(common::Now()));
    update.BindText(3, IdText(attempt_id));
    if (update.Step() != SQLITE_DONE)
    {
        return Result<void>::Err(update.ErrorFor("update"));
    }
    return Result<void>::Ok();
}

Result<void> SqliteStores::Resolve(domain::AttemptId attempt_id)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    const std::optional<security::SagaEntry> found =
        LoadSaga(IdText(attempt_id));
    if (!found.has_value())
    {
        return Result<void>::Err(
            MakeError(ErrorCode::NotFound, "unknown saga entry"));
    }
    if (found->state == SagaState::Resolved)
    {
        return Result<void>::Ok();
    }
    if (found->state != SagaState::Ready)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::Conflict, "saga entry is not ready to resolve"));
    }
    Statement update(
        m_Database->Handle(),
        "UPDATE recovery_ledger SET state = ?, updated_at = ? WHERE "
        "attempt_id = ?;");
    if (!update.ok())
    {
        return Result<void>::Err(update.ErrorFor("prepare"));
    }
    update.BindInt(1, kSagaResolved);
    update.BindInt(2, UnixMillis(common::Now()));
    update.BindText(3, IdText(attempt_id));
    if (update.Step() != SQLITE_DONE)
    {
        return Result<void>::Err(update.ErrorFor("update"));
    }
    return Result<void>::Ok();
}

std::vector<security::SagaEntry> SqliteStores::FindUnresolved() const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    std::vector<security::SagaEntry> entries;
    Statement statement(
        m_Database->Handle(),
        "SELECT attempt_id, command_record_id, state, created_at, updated_at "
        "FROM recovery_ledger WHERE state != ? ORDER BY created_at;");
    if (!statement.ok())
    {
        return entries;
    }
    statement.BindInt(1, kSagaResolved);
    while (statement.Step() == SQLITE_ROW)
    {
        security::SagaEntry entry;
        entry.attempt_id =
            IdFromText<domain::AttemptId>(statement.Text(0));
        entry.command_record_id =
            IdFromText<domain::CommandRecordId>(statement.Text(1));
        entry.state = static_cast<SagaState>(statement.Int(2));
        entry.created_at = TimestampFrom(statement.Int(3));
        entry.updated_at = TimestampFrom(statement.Int(4));
        entries.push_back(std::move(entry));
    }
    return entries;
}

Result<void> SqliteStores::ReconcileInTransaction(
    const std::string& attempt_id, bool audit_present, bool command_present,
    std::optional<SagaState>* state)
{
    Statement select(
        m_Database->Handle(),
        "SELECT state FROM recovery_ledger WHERE attempt_id = ?;");
    if (!select.ok())
    {
        return Result<void>::Err(select.ErrorFor("prepare"));
    }
    select.BindText(1, attempt_id);
    if (select.Step() != SQLITE_ROW)
    {
        return Result<void>::Err(
            MakeError(ErrorCode::NotFound, "unknown saga entry"));
    }
    const SagaState current = static_cast<SagaState>(select.Int(0));
    if (current == SagaState::Resolved)
    {
        if (state != nullptr)
        {
            *state = current;
        }
        return Result<void>::Ok();
    }

    const int ordinal = static_cast<int>(current);
    if (ordinal >= static_cast<int>(SagaState::AuditWritten)
        && !audit_present)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::RecoveryRequired,
            "saga ledger claims an audit row that is missing"));
    }
    if (ordinal >= static_cast<int>(SagaState::CommandWritten)
        && !command_present)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::RecoveryRequired,
            "saga ledger claims a command record that is missing"));
    }

    SagaState implied = SagaState::Started;
    if (audit_present && command_present)
    {
        implied = SagaState::Ready;
    }
    else if (audit_present)
    {
        implied = SagaState::AuditWritten;
    }
    else if (command_present)
    {
        implied = SagaState::CommandWritten;
    }
    if (static_cast<int>(implied) < ordinal)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::RecoveryRequired,
            "saga ledger claims progress missing from storage"));
    }
    if (implied != current)
    {
        Statement update(
            m_Database->Handle(),
            "UPDATE recovery_ledger SET state = ?, updated_at = ? WHERE "
            "attempt_id = ?;");
        if (!update.ok())
        {
            return Result<void>::Err(update.ErrorFor("prepare"));
        }
        update.BindInt(1, static_cast<int>(implied));
        update.BindInt(2, UnixMillis(common::Now()));
        update.BindText(3, attempt_id);
        if (update.Step() != SQLITE_DONE)
        {
            return Result<void>::Err(update.ErrorFor("update"));
        }
    }
    if (state != nullptr)
    {
        *state = implied;
    }
    return Result<void>::Ok();
}

Result<void> SqliteStores::Reconcile(domain::AttemptId attempt_id,
                                     bool audit_present,
                                     bool command_present)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return begun;
    }
    const Result<void> reconciled = ReconcileInTransaction(
        IdText(attempt_id), audit_present, command_present, nullptr);
    if (!reconciled.ok())
    {
        return reconciled;
    }
    return transaction.Commit();
}

// ---------------------------------------------------------------------------
// Atomic preparation
// ---------------------------------------------------------------------------

Result<void> SqliteStores::CommitPreparation(
    const security::CommandRecord& record,
    const security::AuditRecord& prepared_audit, bool new_command)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return begun;
    }
    const Result<void> record_written =
        new_command ? InsertRecord(record) : UpdateRecord(record);
    if (!record_written.ok())
    {
        return record_written;
    }
    security::AuditRecord audit_row = prepared_audit;
    if (audit_row.audit_id.IsNil())
    {
        audit_row.audit_id = domain::AuditId(common::Uuid::Generate());
    }
    if (UnixMillis(audit_row.created_at) == 0)
    {
        audit_row.created_at = common::Now();
    }
    const Result<domain::AuditId> audit = InsertAudit(audit_row);
    if (!audit.ok())
    {
        return Result<void>::Err(audit.GetError());
    }
    if (new_command)
    {
        const Timestamp now = common::Now();
        Statement ledger(
            m_Database->Handle(),
            "INSERT INTO recovery_ledger (attempt_id, command_record_id, "
            "state, created_at, updated_at) VALUES (?,?,?,?,?);");
        if (!ledger.ok())
        {
            return Result<void>::Err(ledger.ErrorFor("prepare"));
        }
        ledger.BindText(1, IdText(audit_row.attempt_id));
        ledger.BindText(2, IdText(record.id));
        ledger.BindInt(3, static_cast<int>(SagaState::Ready));
        ledger.BindInt(4, UnixMillis(now));
        ledger.BindInt(5, UnixMillis(now));
        if (ledger.Step() != SQLITE_DONE)
        {
            return Result<void>::Err(ledger.ErrorFor("insert"));
        }
    }
    return transaction.Commit();
}

// ---------------------------------------------------------------------------
// Startup reconciliation
// ---------------------------------------------------------------------------

ReconciliationReport SqliteStores::ReconcileStartup()
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    ReconciliationReport report;
    SqliteTransaction transaction(*m_Database);
    if (!transaction.Begin().ok())
    {
        report.inconsistent.push_back(domain::AttemptId());
        return report;
    }
    report.checked = true;

    struct Pending
    {
        std::string attempt_id;
        std::string command_id;
        SagaState state;
        bool audit_present = false;
        bool command_present = false;
    };
    std::vector<Pending> pending;
    {
        Statement select(
            m_Database->Handle(),
            "SELECT attempt_id, command_record_id, state FROM recovery_ledger "
            "WHERE state != ? ORDER BY created_at;");
        if (!select.ok())
        {
            report.checked = false;
            report.inconsistent.push_back(domain::AttemptId());
            return report;
        }
        select.BindInt(1, kSagaResolved);
        while (select.Step() == SQLITE_ROW)
        {
            Pending row;
            row.attempt_id = select.Text(0);
            row.command_id = select.Text(1);
            row.state = static_cast<SagaState>(select.Int(2));
            pending.push_back(std::move(row));
        }
    }

    for (Pending& row : pending)
    {
        ++report.inspected;
        Statement audit(
            m_Database->Handle(),
            "SELECT 1 FROM audit_logs WHERE command_record_id = ? AND "
            "phase = ? LIMIT 1;");
        if (!audit.ok())
        {
            report.inconsistent.push_back(
                IdFromText<domain::AttemptId>(row.attempt_id));
            continue;
        }
        audit.BindText(1, row.command_id);
        audit.BindInt(2, static_cast<int>(AuditPhase::Prepared));
        row.audit_present = audit.Step() == SQLITE_ROW;

        Statement command(
            m_Database->Handle(),
            "SELECT 1 FROM command_records WHERE id = ? LIMIT 1;");
        if (!command.ok())
        {
            report.inconsistent.push_back(
                IdFromText<domain::AttemptId>(row.attempt_id));
            continue;
        }
        command.BindText(1, row.command_id);
        row.command_present = command.Step() == SQLITE_ROW;

        std::optional<SagaState> state;
        const Result<void> reconciled = ReconcileInTransaction(
            row.attempt_id, row.audit_present, row.command_present, &state);
        if (!reconciled.ok() || !state.has_value())
        {
            report.inconsistent.push_back(
                IdFromText<domain::AttemptId>(row.attempt_id));
            continue;
        }
        if (*state == SagaState::Ready)
        {
            Statement resolve(
                m_Database->Handle(),
                "UPDATE recovery_ledger SET state = ?, updated_at = ? WHERE "
                "attempt_id = ?;");
            if (!resolve.ok())
            {
                report.inconsistent.push_back(
                    IdFromText<domain::AttemptId>(row.attempt_id));
                continue;
            }
            resolve.BindInt(1, kSagaResolved);
            resolve.BindInt(2, UnixMillis(common::Now()));
            resolve.BindText(3, row.attempt_id);
            if (resolve.Step() != SQLITE_DONE)
            {
                report.inconsistent.push_back(
                    IdFromText<domain::AttemptId>(row.attempt_id));
                continue;
            }
            ++report.resolved;
        }
        else
        {
            report.inconsistent.push_back(
                IdFromText<domain::AttemptId>(row.attempt_id));
        }
    }

    // Commands without a PREPARED audit are impossible with atomic
    // preparation. Presence indicates corruption or a writer older than the
    // current schema.
    Statement orphan(
        m_Database->Handle(),
        "SELECT a.attempt_id FROM command_records c "
        "JOIN command_attempts a ON a.command_record_id = c.id "
        "AND a.attempt_no = 1 "
        "WHERE NOT EXISTS (SELECT 1 FROM audit_logs l WHERE "
        "l.command_record_id = c.id AND l.phase = ?);");
    if (orphan.ok())
    {
        orphan.BindInt(1, static_cast<int>(AuditPhase::Prepared));
        while (orphan.Step() == SQLITE_ROW)
        {
            report.inconsistent.push_back(
                IdFromText<domain::AttemptId>(orphan.Text(0)));
        }
    }
    else
    {
        report.inconsistent.push_back(domain::AttemptId());
    }

    if (report.inconsistent.empty())
    {
        const Result<void> committed = transaction.Commit();
        report.persisted = committed.ok();
        if (!committed.ok())
        {
            report.persistence_error = committed.GetError().message;
        }
    }
    else
    {
        const Result<void> rolled = transaction.Rollback();
        if (!rolled.ok())
        {
            report.persistence_error = rolled.GetError().message;
        }
    }
    return report;
}

std::size_t SqliteStores::AuditRowCount() const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(m_Database->Handle(),
                        "SELECT COUNT(*) FROM audit_logs;");
    if (!statement.ok() || statement.Step() != SQLITE_ROW)
    {
        return 0;
    }
    return static_cast<std::size_t>(statement.Int(0));
}

std::size_t SqliteStores::CommandCount() const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(m_Database->Handle(),
                        "SELECT COUNT(*) FROM command_records;");
    if (!statement.ok() || statement.Step() != SQLITE_ROW)
    {
        return 0;
    }
    return static_cast<std::size_t>(statement.Int(0));
}

// ---------------------------------------------------------------------------
// Agent task/event storage.
// ---------------------------------------------------------------------------

namespace
{

constexpr int kTaskStatusQueued = static_cast<int>(domain::TaskStatus::Queued);
constexpr int kTaskStatusCompleted =
    static_cast<int>(domain::TaskStatus::Completed);
constexpr int kTaskStatusFailed = static_cast<int>(domain::TaskStatus::Failed);
constexpr int kTaskStatusCancelled =
    static_cast<int>(domain::TaskStatus::Cancelled);
constexpr int kTaskStatusRecovery =
    static_cast<int>(domain::TaskStatus::RecoveryRequired);

domain::TaskStatus TaskStatusFrom(int value)
{
    if (value < kTaskStatusQueued || value > kTaskStatusRecovery)
    {
        return domain::TaskStatus::RecoveryRequired;
    }
    return static_cast<domain::TaskStatus>(value);
}

std::string TaskResultJson(const domain::AgentTask& task)
{
    const common::JsonValue::Object object{
        {"error_code", common::JsonValue(static_cast<std::int64_t>(
                           task.error.code))},
        {"error_kind", common::JsonValue(static_cast<std::int64_t>(
                           task.error.kind))},
        {"error_message", common::JsonValue(task.error.message)},
        {"error_retryable", common::JsonValue(task.error.retryable)},
        {"reply", common::JsonValue(task.reply)},
    };
    return common::JsonValue(object).Dump();
}

void ApplyResultJson(const std::string& text, const std::string& error_message,
                     domain::AgentTask& task)
{
    common::JsonValue value;
    if (!common::JsonValue::TryParse(text, value) || !value.IsObject())
    {
        // A corrupt result must never look like a completed task.
        task.status = domain::TaskStatus::RecoveryRequired;
        task.reply.clear();
        task.error.kind = domain::ExecutionErrorKind::Internal;
        task.error.code = common::ErrorCode::Internal;
        task.error.message = error_message.empty()
            ? "task result is corrupt"
            : "task result is corrupt: " + error_message;
        task.error.retryable = false;
        return;
    }
    task.reply = value.StringOr("reply", "");
    const common::JsonValue* kind = value.Find("error_kind");
    const common::JsonValue* code = value.Find("error_code");
    if (kind != nullptr && kind->IsInt() && kind->AsInt() >= 0
        && kind->AsInt() <= static_cast<std::int64_t>(
               domain::ExecutionErrorKind::Internal))
    {
        task.error.kind =
            static_cast<domain::ExecutionErrorKind>(kind->AsInt());
    }
    if (code != nullptr && code->IsInt() && code->AsInt() >= 0
        && code->AsInt() <= static_cast<std::int64_t>(
               common::ErrorCode::WriteGateClosed))
    {
        task.error.code = static_cast<common::ErrorCode>(code->AsInt());
    }
    task.error.message = value.StringOr("error_message", "");
    task.error.retryable = value.BoolOr("error_retryable", false);
}

const char* kTaskColumns =
    "task_id, session_id, turn_id, correlation_id, request_text, agent_id, "
    "status, attempts, result_json, error_code, error_message, selection, "
    "created_at, updated_at";

domain::AgentTask TaskFromRow(const Statement& statement)
{
    domain::AgentTask task;
    task.task_id = IdFromText<domain::TaskId>(statement.Text(0));
    task.session_id = IdFromText<domain::SessionId>(statement.Text(1));
    task.turn_id = IdFromText<domain::TurnId>(statement.Text(2));
    task.correlation_id = IdFromText<domain::CorrelationId>(statement.Text(3));
    task.request_text = statement.Text(4);
    task.agent_id = statement.Text(5);
    task.status = TaskStatusFrom(static_cast<int>(statement.Int(6)));
    task.attempts = static_cast<std::uint32_t>(statement.Int(7));
    ApplyResultJson(statement.Text(8), statement.Text(10), task);
    task.selection_explanation = statement.Text(11);
    task.created_at = TimestampFrom(statement.Int(12));
    task.updated_at = TimestampFrom(statement.Int(13));
    return task;
}

std::optional<domain::AgentTask> LoadTaskLocked(SqliteDatabase& database,
                                                const std::string& task_id)
{
    Statement statement(
        database.Handle(),
        (std::string("SELECT ") + kTaskColumns
         + " FROM agent_tasks WHERE task_id = ?;").c_str());
    if (!statement.ok())
    {
        return std::nullopt;
    }
    statement.BindText(1, task_id);
    if (statement.Step() != SQLITE_ROW)
    {
        return std::nullopt;
    }
    return TaskFromRow(statement);
}

bool TryKindFromText(const std::string& text, domain::TaskEventKind& kind)
{
    if (text == "accepted")
    {
        kind = domain::TaskEventKind::Accepted;
        return true;
    }
    if (text == "status_changed")
    {
        kind = domain::TaskEventKind::StatusChanged;
        return true;
    }
    if (text == "tool_result")
    {
        kind = domain::TaskEventKind::ToolResult;
        return true;
    }
    if (text == "completed")
    {
        kind = domain::TaskEventKind::Completed;
        return true;
    }
    if (text == "failed")
    {
        kind = domain::TaskEventKind::Failed;
        return true;
    }
    if (text == "cancelled")
    {
        kind = domain::TaskEventKind::Cancelled;
        return true;
    }
    if (text == "tool_call_started")
    {
        kind = domain::TaskEventKind::ToolCallStarted;
        return true;
    }
    if (text == "tool_call_progress")
    {
        kind = domain::TaskEventKind::ToolCallProgress;
        return true;
    }
    if (text == "tool_call_finished")
    {
        kind = domain::TaskEventKind::ToolCallFinished;
        return true;
    }
    if (text == "agent_process_started")
    {
        kind = domain::TaskEventKind::AgentProcessStarted;
        return true;
    }
    if (text == "agent_process_exited")
    {
        kind = domain::TaskEventKind::AgentProcessExited;
        return true;
    }
    if (text == "agent_process_crashed")
    {
        kind = domain::TaskEventKind::AgentProcessCrashed;
        return true;
    }
    return false;
}

} // namespace

Result<void> SqliteStores::CreateTask(const domain::AgentTask& task,
                                      const domain::TaskEvent& accepted)
{
    if (task.task_id.IsNil() || accepted.event_id.IsNil()
        || accepted.task_id != task.task_id)
    {
        return Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "task and accepted event do not agree"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return begun;
    }

    Statement insert(
        m_Database->Handle(),
        "INSERT INTO agent_tasks (task_id, session_id, turn_id, "
        "correlation_id, request_text, agent_id, status, attempts, "
        "result_json, error_code, error_message, selection, created_at, "
        "updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);");
    if (!insert.ok())
    {
        return Result<void>::Err(insert.ErrorFor("task insert prepare"));
    }
    insert.BindText(1, IdText(task.task_id));
    insert.BindText(2, IdText(task.session_id));
    insert.BindText(3, IdText(task.turn_id));
    insert.BindText(4, IdText(task.correlation_id));
    insert.BindText(5, task.request_text);
    insert.BindText(6, task.agent_id);
    insert.BindInt(7, static_cast<int>(task.status));
    insert.BindInt(8, static_cast<int>(task.attempts));
    insert.BindText(9, TaskResultJson(task));
    insert.BindText(10, common::ErrorCodeName(task.error.code));
    insert.BindText(11, task.error.message);
    insert.BindText(12, task.selection_explanation);
    insert.BindInt(13, UnixMillis(task.created_at));
    insert.BindInt(14, UnixMillis(task.updated_at));
    const int inserted = insert.Step();
    if (inserted != SQLITE_DONE)
    {
        transaction.Rollback();
        return Result<void>::Err(common::MakeError(
            ConstraintFailure(inserted) ? common::ErrorCode::Conflict
                                        : common::ErrorCode::Internal,
            std::string("sqlite task insert: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }

    Statement event(
        m_Database->Handle(),
        "INSERT INTO agent_events (event_id, task_id, turn_id, sequence, "
        "kind, payload_json, created_at) VALUES (?, ?, ?, ?, ?, ?, ?);");
    if (!event.ok())
    {
        transaction.Rollback();
        return Result<void>::Err(event.ErrorFor("task event prepare"));
    }
    event.BindText(1, IdText(accepted.event_id));
    event.BindText(2, IdText(accepted.task_id));
    event.BindText(3, IdText(accepted.turn_id));
    event.BindInt(4, static_cast<std::int64_t>(accepted.sequence));
    event.BindText(5, domain::TaskEventKindName(accepted.kind));
    event.BindText(6, accepted.payload_json);
    event.BindInt(7, UnixMillis(accepted.created_at));
    const int event_status = event.Step();
    if (event_status != SQLITE_DONE)
    {
        transaction.Rollback();
        return Result<void>::Err(common::MakeError(
            ConstraintFailure(event_status) ? common::ErrorCode::Conflict
                                            : common::ErrorCode::Internal,
            std::string("sqlite task event insert: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }
    return transaction.Commit();
}

Result<void> SqliteStores::SaveTask(const domain::AgentTask& task,
                                    const domain::TaskEvent& event)
{
    if (task.task_id.IsNil() || event.event_id.IsNil()
        || event.task_id != task.task_id)
    {
        return Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "task and event do not agree"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return begun;
    }

    Statement update(
        m_Database->Handle(),
        "UPDATE agent_tasks SET agent_id = ?, status = ?, attempts = ?, "
        "result_json = ?, error_code = ?, error_message = ?, selection = ?, "
        "updated_at = ? WHERE task_id = ?;");
    if (!update.ok())
    {
        return Result<void>::Err(update.ErrorFor("task update prepare"));
    }
    update.BindText(1, task.agent_id);
    update.BindInt(2, static_cast<int>(task.status));
    update.BindInt(3, static_cast<int>(task.attempts));
    update.BindText(4, TaskResultJson(task));
    update.BindText(5, common::ErrorCodeName(task.error.code));
    update.BindText(6, task.error.message);
    update.BindText(7, task.selection_explanation);
    update.BindInt(8, UnixMillis(task.updated_at));
    update.BindText(9, IdText(task.task_id));
    if (update.Step() != SQLITE_DONE)
    {
        transaction.Rollback();
        return Result<void>::Err(update.ErrorFor("task update"));
    }
    if (sqlite3_changes(m_Database->Handle()) == 0)
    {
        transaction.Rollback();
        return Result<void>::Err(common::MakeError(
            common::ErrorCode::NotFound, "task does not exist"));
    }

    Statement insert(
        m_Database->Handle(),
        "INSERT INTO agent_events (event_id, task_id, turn_id, sequence, "
        "kind, payload_json, created_at) VALUES (?, ?, ?, ?, ?, ?, ?);");
    if (!insert.ok())
    {
        transaction.Rollback();
        return Result<void>::Err(insert.ErrorFor("task event prepare"));
    }
    insert.BindText(1, IdText(event.event_id));
    insert.BindText(2, IdText(event.task_id));
    insert.BindText(3, IdText(event.turn_id));
    insert.BindInt(4, static_cast<std::int64_t>(event.sequence));
    insert.BindText(5, domain::TaskEventKindName(event.kind));
    insert.BindText(6, event.payload_json);
    insert.BindInt(7, UnixMillis(event.created_at));
    const int status = insert.Step();
    if (status != SQLITE_DONE)
    {
        transaction.Rollback();
        return Result<void>::Err(common::MakeError(
            ConstraintFailure(status) ? common::ErrorCode::Conflict
                                      : common::ErrorCode::Internal,
            std::string("sqlite task event insert: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }
    return transaction.Commit();
}

Result<void> SqliteStores::AppendEvent(const domain::TaskEvent& event)
{
    if (event.event_id.IsNil() || event.task_id.IsNil()
        || event.turn_id.IsNil() || event.sequence == 0)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event is incomplete"));
    }
    common::JsonValue payload;
    if (!common::JsonValue::TryParse(event.payload_json, payload)
        || !payload.IsObject())
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "task event payload is not a JSON object"));
    }
    // Progress events are metadata, not display payloads. Keep the append path
    // bounded so a bridge cannot grow the durable event log without limit.
    constexpr std::size_t kMaxAppendedPayload = 8 * 1024;
    if (event.payload_json.size() > kMaxAppendedPayload)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event payload is too large"));
    }

    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return begun;
    }

    Statement task(
        m_Database->Handle(),
        "SELECT turn_id, status FROM agent_tasks WHERE task_id = ?;");
    if (!task.ok())
    {
        transaction.Rollback();
        return Result<void>::Err(task.ErrorFor("task lookup prepare"));
    }
    task.BindText(1, IdText(event.task_id));
    if (task.Step() != SQLITE_ROW)
    {
        transaction.Rollback();
        return Result<void>::Err(
            MakeError(ErrorCode::NotFound, "task does not exist"));
    }
    if (task.Text(0) != IdText(event.turn_id))
    {
        transaction.Rollback();
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "task event turn does not belong to the task"));
    }
    const int status = static_cast<int>(task.Int(1));
    if (status < 0
        || status > static_cast<int>(domain::TaskStatus::RecoveryRequired))
    {
        transaction.Rollback();
        return Result<void>::Err(
            MakeError(ErrorCode::Internal, "task status is invalid"));
    }
    if (domain::IsTerminalTaskStatus(
            static_cast<domain::TaskStatus>(status)))
    {
        transaction.Rollback();
        return Result<void>::Err(MakeError(
            ErrorCode::Conflict,
            "cannot append an event after the terminal event"));
    }

    Statement last(
        m_Database->Handle(),
        "SELECT COALESCE(MAX(sequence), 0) FROM agent_events "
        "WHERE task_id = ?;");
    if (!last.ok())
    {
        transaction.Rollback();
        return Result<void>::Err(last.ErrorFor("task sequence prepare"));
    }
    last.BindText(1, IdText(event.task_id));
    if (last.Step() != SQLITE_ROW)
    {
        transaction.Rollback();
        return Result<void>::Err(
            last.ErrorFor("task sequence read"));
    }
    const std::uint64_t last_sequence =
        static_cast<std::uint64_t>(last.Int(0));
    if (event.sequence != last_sequence + 1)
    {
        transaction.Rollback();
        return Result<void>::Err(MakeError(
            ErrorCode::Conflict,
            "task event sequence is not the next value"));
    }

    Statement insert(
        m_Database->Handle(),
        "INSERT INTO agent_events (event_id, task_id, turn_id, sequence, "
        "kind, payload_json, created_at) VALUES (?, ?, ?, ?, ?, ?, ?);");
    if (!insert.ok())
    {
        transaction.Rollback();
        return Result<void>::Err(insert.ErrorFor("task event prepare"));
    }
    insert.BindText(1, IdText(event.event_id));
    insert.BindText(2, IdText(event.task_id));
    insert.BindText(3, IdText(event.turn_id));
    insert.BindInt(4, static_cast<std::int64_t>(event.sequence));
    insert.BindText(5, domain::TaskEventKindName(event.kind));
    insert.BindText(6, event.payload_json);
    insert.BindInt(7, UnixMillis(event.created_at));
    const int inserted = insert.Step();
    if (inserted != SQLITE_DONE)
    {
        transaction.Rollback();
        return Result<void>::Err(MakeError(
            ConstraintFailure(inserted) ? ErrorCode::Conflict
                                        : ErrorCode::Internal,
            std::string("sqlite appended event insert: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }
    return transaction.Commit();
}

std::optional<domain::AgentTask> SqliteStores::FindTask(
    const domain::TaskId& task_id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    return LoadTaskLocked(*m_Database, IdText(task_id));
}

std::vector<domain::AgentTask> SqliteStores::ListUnfinished(
    std::size_t limit) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        (std::string("SELECT ") + kTaskColumns
         + " FROM agent_tasks WHERE status NOT IN (?, ?, ?, ?) "
           "ORDER BY created_at ASC, task_id ASC LIMIT ?;")
            .c_str());
    if (!statement.ok())
    {
        return {};
    }
    statement.BindInt(1, kTaskStatusCompleted);
    statement.BindInt(2, kTaskStatusFailed);
    statement.BindInt(3, kTaskStatusCancelled);
    statement.BindInt(4, kTaskStatusRecovery);
    statement.BindInt(5, static_cast<std::int64_t>(limit));
    std::vector<domain::AgentTask> tasks;
    while (statement.Step() == SQLITE_ROW)
    {
        tasks.push_back(TaskFromRow(statement));
    }
    return tasks;
}

common::Result<void> SqliteStores::CreateSession(
    const domain::ConversationSession& session)
{
    if (session.session_id.IsNil())
    {
        return Result<void>::Err(MakeError(ErrorCode::InvalidArgument,
                                           "session id is required"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "INSERT INTO sessions (session_id, title, created_at, updated_at) "
        "VALUES (?, ?, ?, ?);");
    if (!statement.ok())
    {
        return Result<void>::Err(statement.ErrorFor("session insert prepare"));
    }
    statement.BindText(1, IdText(session.session_id));
    statement.BindText(2, session.title);
    statement.BindInt(3, UnixMillis(session.created_at));
    statement.BindInt(4, UnixMillis(session.updated_at));
    const int status = statement.Step();
    if (status != SQLITE_DONE)
    {
        return Result<void>::Err(MakeError(
            ConstraintFailure(status) ? ErrorCode::Conflict
                                      : ErrorCode::Internal,
            std::string("sqlite session insert: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }
    return Result<void>::Ok();
}

common::Result<void> SqliteStores::AppendMessage(
    const domain::ConversationMessage& message)
{
    if (message.message_id.IsNil() || message.session_id.IsNil()
        || message.text.empty())
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "message needs an id, a session and text"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    SqliteTransaction transaction(*m_Database);
    const Result<void> begun = transaction.Begin();
    if (!begun.ok())
    {
        return begun;
    }

    // Report a missing session as NotFound rather than surfacing the foreign
    // key constraint as a conflict.
    Statement exists(
        m_Database->Handle(),
        "SELECT 1 FROM sessions WHERE session_id = ?;");
    if (!exists.ok())
    {
        transaction.Rollback();
        return Result<void>::Err(exists.ErrorFor("session lookup prepare"));
    }
    exists.BindText(1, IdText(message.session_id));
    if (exists.Step() != SQLITE_ROW)
    {
        transaction.Rollback();
        return Result<void>::Err(
            MakeError(ErrorCode::NotFound, "session does not exist"));
    }

    Statement insert(
        m_Database->Handle(),
        "INSERT INTO messages (message_id, session_id, turn_id, role, text, "
        "created_at) VALUES (?, ?, ?, ?, ?, ?);");
    if (!insert.ok())
    {
        return Result<void>::Err(insert.ErrorFor("message insert prepare"));
    }
    insert.BindText(1, IdText(message.message_id));
    insert.BindText(2, IdText(message.session_id));
    insert.BindText(3, IdText(message.turn_id));
    insert.BindInt(4, static_cast<int>(message.role));
    insert.BindText(5, message.text);
    insert.BindInt(6, UnixMillis(message.created_at));
    const int status = insert.Step();
    if (status != SQLITE_DONE)
    {
        transaction.Rollback();
        return Result<void>::Err(MakeError(
            ConstraintFailure(status) ? ErrorCode::Conflict
                                      : ErrorCode::Internal,
            std::string("sqlite message insert: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }

    Statement touch(
        m_Database->Handle(),
        "UPDATE sessions SET updated_at = ? WHERE session_id = ?;");
    if (!touch.ok())
    {
        transaction.Rollback();
        return Result<void>::Err(touch.ErrorFor("session touch prepare"));
    }
    touch.BindInt(1, UnixMillis(message.created_at));
    touch.BindText(2, IdText(message.session_id));
    if (touch.Step() != SQLITE_DONE)
    {
        transaction.Rollback();
        return Result<void>::Err(touch.ErrorFor("session touch"));
    }
    if (sqlite3_changes(m_Database->Handle()) == 0)
    {
        transaction.Rollback();
        return Result<void>::Err(MakeError(ErrorCode::NotFound,
                                           "session does not exist"));
    }
    return transaction.Commit();
}

std::optional<domain::ConversationSession> SqliteStores::FindSession(
    const domain::SessionId& session_id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "SELECT session_id, title, created_at, updated_at FROM sessions "
        "WHERE session_id = ?;");
    if (!statement.ok())
    {
        return std::nullopt;
    }
    statement.BindText(1, IdText(session_id));
    if (statement.Step() != SQLITE_ROW)
    {
        return std::nullopt;
    }
    domain::ConversationSession session;
    session.session_id = IdFromText<domain::SessionId>(statement.Text(0));
    session.title = statement.Text(1);
    session.created_at = TimestampFrom(statement.Int(2));
    session.updated_at = TimestampFrom(statement.Int(3));
    return session;
}

common::Result<void> SqliteStores::UpdateSessionTitle(
    const domain::SessionId& session_id, std::string title)
{
    if (session_id.IsNil())
    {
        return Result<void>::Err(MakeError(ErrorCode::InvalidArgument,
                                           "session id is required"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "UPDATE sessions SET title = ?, updated_at = ? WHERE session_id = ?;");
    if (!statement.ok())
    {
        return Result<void>::Err(
            statement.ErrorFor("session title update prepare"));
    }
    statement.BindText(1, title);
    statement.BindInt(2, UnixMillis(common::Now()));
    statement.BindText(3, IdText(session_id));
    if (statement.Step() != SQLITE_DONE)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::Internal,
            std::string("sqlite session update: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }
    if (sqlite3_changes(m_Database->Handle()) == 0)
    {
        return Result<void>::Err(
            MakeError(ErrorCode::NotFound, "session does not exist"));
    }
    return Result<void>::Ok();
}

std::vector<domain::ConversationMessage> SqliteStores::ListMessages(
    const domain::SessionId& session_id, std::size_t limit) const
{
    std::vector<domain::ConversationMessage> messages;
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        // rowid is the insertion order of this append-only table, so it keeps
        // a user message ahead of the assistant reply even when both rows
        // share a millisecond timestamp. A random message_id tie-break would
        // scramble the turn's chronology.
        "SELECT message_id, session_id, turn_id, role, text, created_at FROM "
        "(SELECT message_id, session_id, turn_id, role, text, created_at, "
        "rowid AS insertion_order FROM messages WHERE session_id = ? "
        "ORDER BY created_at DESC, rowid DESC LIMIT ?) "
        "ORDER BY created_at ASC, insertion_order ASC;");
    if (!statement.ok())
    {
        return messages;
    }
    statement.BindText(1, IdText(session_id));
    statement.BindInt(2, static_cast<std::int64_t>(limit));
    while (statement.Step() == SQLITE_ROW)
    {
        domain::ConversationMessage message;
        message.message_id =
            IdFromText<domain::MessageId>(statement.Text(0));
        message.session_id =
            IdFromText<domain::SessionId>(statement.Text(1));
        message.turn_id = IdFromText<domain::TurnId>(statement.Text(2));
        const int role = static_cast<int>(statement.Int(3));
        if (role < 0
            || role > static_cast<int>(domain::MessageRole::System))
        {
            continue;
        }
        message.role = static_cast<domain::MessageRole>(role);
        message.text = statement.Text(4);
        message.created_at = TimestampFrom(statement.Int(5));
        messages.push_back(std::move(message));
    }
    return messages;
}

bool SqliteStores::HasTurnMessage(const domain::SessionId& session_id,
                                  const domain::TurnId& turn_id,
                                  domain::MessageRole role) const
{
    if (session_id.IsNil() || turn_id.IsNil())
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "SELECT 1 FROM messages WHERE session_id = ? AND turn_id = ? "
        "AND role = ? LIMIT 1;");
    if (!statement.ok())
    {
        return false;
    }
    statement.BindText(1, IdText(session_id));
    statement.BindText(2, IdText(turn_id));
    statement.BindInt(3, static_cast<std::int64_t>(role));
    return statement.Step() == SQLITE_ROW;
}

namespace
{

std::string EncodeTags(const std::vector<std::string>& tags)
{
    common::JsonValue::Array array;
    for (const std::string& tag : tags)
    {
        array.emplace_back(tag);
    }
    return common::JsonValue(std::move(array)).Dump();
}

std::vector<std::string> DecodeTags(const std::string& text)
{
    std::vector<std::string> tags;
    common::JsonValue parsed;
    if (!common::JsonValue::TryParse(text, parsed) || !parsed.IsArray())
    {
        return tags;
    }
    for (const common::JsonValue& item : parsed.Items())
    {
        if (item.IsString())
        {
            tags.push_back(item.AsString());
        }
    }
    return tags;
}

domain::MemoryKind KindFromInt(std::int64_t value)
{
    const int kind = static_cast<int>(value);
    if (kind < static_cast<int>(domain::MemoryKind::Preference)
        || kind > static_cast<int>(domain::MemoryKind::Environment))
    {
        return domain::MemoryKind::Preference;
    }
    return static_cast<domain::MemoryKind>(kind);
}

domain::MemorySource SourceFromInt(std::int64_t value)
{
    const int source = static_cast<int>(value);
    if (source < static_cast<int>(domain::MemorySource::UserExplicit)
        || source > static_cast<int>(domain::MemorySource::ModelInference))
    {
        return domain::MemorySource::UserExplicit;
    }
    return static_cast<domain::MemorySource>(source);
}

domain::MemoryValidation ValidationFromInt(std::int64_t value)
{
    const int validation = static_cast<int>(value);
    if (validation < static_cast<int>(domain::MemoryValidation::Unverified)
        || validation > static_cast<int>(domain::MemoryValidation::Rejected))
    {
        return domain::MemoryValidation::Unverified;
    }
    return static_cast<domain::MemoryValidation>(validation);
}

} // namespace

common::Result<void> SqliteStores::Save(const domain::MemoryRecord& record)
{
    if (record.memory_id.IsNil() || record.owner_id.IsNil()
        || record.key.empty() || record.value.empty())
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "memory record needs id, owner, key and value"));
    }
    if (!record.AllowedWithoutUserApproval())
    {
        return Result<void>::Err(MakeError(
            ErrorCode::PermissionDenied,
            "memory writes require explicit user approval"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "INSERT INTO memory_records (memory_id, owner_id, project_id, kind, "
        "key, value, tags, source_type, source_id, validation_status, "
        "user_approved, created_at, updated_at, last_used_at, expires_at, "
        "version, supersedes, legacy) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);");
    if (!statement.ok())
    {
        return Result<void>::Err(statement.ErrorFor("memory insert prepare"));
    }
    statement.BindText(1, IdText(record.memory_id));
    statement.BindText(2, IdText(record.owner_id));
    statement.BindText(3, record.project_id);
    statement.BindInt(4, static_cast<int>(record.kind));
    statement.BindText(5, record.key);
    statement.BindText(6, record.value);
    statement.BindText(7, EncodeTags(record.tags));
    statement.BindInt(8, static_cast<int>(record.source_type));
    statement.BindText(9, record.source_id);
    statement.BindInt(10, static_cast<int>(record.validation_status));
    statement.BindInt(11, record.user_approved ? 1 : 0);
    statement.BindInt(12, UnixMillis(record.created_at));
    statement.BindInt(13, UnixMillis(record.updated_at));
    statement.BindInt(14, UnixMillis(record.last_used_at));
    statement.BindInt(15, UnixMillis(record.expires_at));
    statement.BindInt(16, static_cast<std::int64_t>(record.version));
    statement.BindText(17, record.supersedes.IsNil()
                              ? std::string()
                              : IdText(record.supersedes));
    statement.BindInt(18, record.legacy ? 1 : 0);
    const int status = statement.Step();
    if (status != SQLITE_DONE)
    {
        return Result<void>::Err(MakeError(
            ConstraintFailure(status) ? ErrorCode::Conflict
                                      : ErrorCode::Internal,
            std::string("sqlite memory insert: ")
                + sqlite3_errmsg(m_Database->Handle())));
    }
    return Result<void>::Ok();
}

common::Result<void> SqliteStores::Update(const domain::MemoryRecord& record)
{
    if (record.memory_id.IsNil() || record.owner_id.IsNil())
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument, "memory update needs id and owner"));
    }
    if (!record.AllowedWithoutUserApproval())
    {
        return Result<void>::Err(MakeError(
            ErrorCode::PermissionDenied,
            "memory writes require explicit user approval"));
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "UPDATE memory_records SET project_id = ?, kind = ?, key = ?, "
        "value = ?, tags = ?, source_type = ?, source_id = ?, "
        "validation_status = ?, user_approved = ?, created_at = ?, "
        "updated_at = ?, last_used_at = ?, expires_at = ?, version = ?, "
        "supersedes = ?, legacy = ? "
        "WHERE memory_id = ? AND owner_id = ?;");
    if (!statement.ok())
    {
        return Result<void>::Err(statement.ErrorFor("memory update prepare"));
    }
    statement.BindText(1, record.project_id);
    statement.BindInt(2, static_cast<int>(record.kind));
    statement.BindText(3, record.key);
    statement.BindText(4, record.value);
    statement.BindText(5, EncodeTags(record.tags));
    statement.BindInt(6, static_cast<int>(record.source_type));
    statement.BindText(7, record.source_id);
    statement.BindInt(8, static_cast<int>(record.validation_status));
    statement.BindInt(9, record.user_approved ? 1 : 0);
    statement.BindInt(10, UnixMillis(record.created_at));
    statement.BindInt(11, UnixMillis(record.updated_at));
    statement.BindInt(12, UnixMillis(record.last_used_at));
    statement.BindInt(13, UnixMillis(record.expires_at));
    statement.BindInt(14, static_cast<std::int64_t>(record.version));
    statement.BindText(15, record.supersedes.IsNil()
                               ? std::string()
                               : IdText(record.supersedes));
    statement.BindInt(16, record.legacy ? 1 : 0);
    statement.BindText(17, IdText(record.memory_id));
    statement.BindText(18, IdText(record.owner_id));
    if (statement.Step() != SQLITE_DONE)
    {
        return Result<void>::Err(statement.ErrorFor("memory update"));
    }
    if (sqlite3_changes(m_Database->Handle()) == 0)
    {
        return Result<void>::Err(MakeError(ErrorCode::NotFound,
                                           "memory not found"));
    }
    return Result<void>::Ok();
}

namespace
{

domain::MemoryRecord MemoryFromRow(const Statement& statement)
{
    domain::MemoryRecord record;
    record.memory_id = IdFromText<domain::MemoryId>(statement.Text(0));
    record.owner_id = IdFromText<domain::PrincipalId>(statement.Text(1));
    record.project_id = statement.Text(2);
    record.kind = KindFromInt(statement.Int(3));
    record.key = statement.Text(4);
    record.value = statement.Text(5);
    record.tags = DecodeTags(statement.Text(6));
    record.source_type = SourceFromInt(statement.Int(7));
    record.source_id = statement.Text(8);
    record.validation_status = ValidationFromInt(statement.Int(9));
    record.user_approved = statement.Int(10) != 0;
    record.created_at = TimestampFrom(statement.Int(11));
    record.updated_at = TimestampFrom(statement.Int(12));
    record.last_used_at = TimestampFrom(statement.Int(13));
    record.expires_at = TimestampFrom(statement.Int(14));
    record.version = static_cast<std::uint32_t>(statement.Int(15));
    const std::string supersedes = statement.Text(16);
    if (!supersedes.empty())
    {
        record.supersedes = IdFromText<domain::MemoryId>(supersedes);
    }
    record.legacy = statement.Int(17) != 0;
    return record;
}

const char* kMemoryColumns =
    "memory_id, owner_id, project_id, kind, key, value, tags, source_type, "
    "source_id, validation_status, user_approved, created_at, updated_at, "
    "last_used_at, expires_at, version, supersedes, legacy";

} // namespace

std::optional<domain::MemoryRecord> SqliteStores::Find(
    const domain::MemoryId& memory_id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        (std::string("SELECT ") + kMemoryColumns
         + " FROM memory_records WHERE memory_id = ?;")
            .c_str());
    if (!statement.ok())
    {
        return std::nullopt;
    }
    statement.BindText(1, IdText(memory_id));
    if (statement.Step() != SQLITE_ROW)
    {
        return std::nullopt;
    }
    return MemoryFromRow(statement);
}

std::optional<domain::MemoryRecord> SqliteStores::FindLatest(
    const domain::PrincipalId& owner_id, const std::string& project_id,
    domain::MemoryKind kind, const std::string& key) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        (std::string("SELECT ") + kMemoryColumns
         + " FROM memory_records WHERE owner_id = ? AND project_id = ? "
           "AND kind = ? AND key = ? AND validation_status != ? "
           "ORDER BY version DESC, created_at DESC, memory_id DESC LIMIT 1;")
            .c_str());
    if (!statement.ok())
    {
        return std::nullopt;
    }
    statement.BindText(1, IdText(owner_id));
    statement.BindText(2, project_id);
    statement.BindInt(3, static_cast<int>(kind));
    statement.BindText(4, key);
    statement.BindInt(5,
                      static_cast<int>(domain::MemoryValidation::Rejected));
    if (statement.Step() != SQLITE_ROW)
    {
        return std::nullopt;
    }
    return MemoryFromRow(statement);
}

std::vector<domain::MemoryRecord> SqliteStores::ListByOwner(
    const domain::PrincipalId& owner_id, std::size_t limit) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        (std::string("SELECT ") + kMemoryColumns
         + " FROM memory_records WHERE owner_id = ? "
           "ORDER BY created_at DESC, memory_id DESC LIMIT ?;")
            .c_str());
    if (!statement.ok())
    {
        return {};
    }
    statement.BindText(1, IdText(owner_id));
    statement.BindInt(2, static_cast<std::int64_t>(limit));
    std::vector<domain::MemoryRecord> records;
    while (statement.Step() == SQLITE_ROW)
    {
        records.push_back(MemoryFromRow(statement));
    }
    return records;
}

std::vector<domain::MemoryRecord> SqliteStores::ListCandidates(
    const domain::MemoryQuery& query) const
{
    std::vector<domain::MemoryRecord> records;
    if (query.owner_id.IsNil() || query.limit == 0)
    {
        return records;
    }
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    // Narrowing stays in SQL so recall never loads an owner's full history:
    // expiry, rejection and supersession are decided by the store, while
    // approval and scoring remain manager policy.
    std::string sql = std::string("SELECT ") + kMemoryColumns
        + " FROM memory_records m WHERE m.owner_id = ?"
          " AND (m.expires_at = 0 OR m.expires_at > ?)"
          " AND m.validation_status != ?"
          " AND NOT EXISTS (SELECT 1 FROM memory_records s"
          "                 WHERE s.supersedes = m.memory_id)";
    if (!query.include_unverified)
    {
        sql += " AND m.validation_status != ?";
    }
    if (!query.project_id.empty())
    {
        sql += " AND (m.project_id = '' OR m.project_id = ?)";
    }
    sql += " ORDER BY m.updated_at DESC, m.memory_id DESC LIMIT ? OFFSET ?;";

    Statement statement(m_Database->Handle(), sql.c_str());
    if (!statement.ok())
    {
        return records;
    }
    int index = 1;
    statement.BindText(index++, IdText(query.owner_id));
    statement.BindInt(index++, UnixMillis(query.now));
    statement.BindInt(index++, static_cast<std::int64_t>(
                               domain::MemoryValidation::Rejected));
    if (!query.include_unverified)
    {
        statement.BindInt(index++, static_cast<std::int64_t>(
                                   domain::MemoryValidation::Unverified));
    }
    if (!query.project_id.empty())
    {
        statement.BindText(index++, query.project_id);
    }
    statement.BindInt(index++, static_cast<std::int64_t>(query.limit));
    statement.BindInt(index++, static_cast<std::int64_t>(query.offset));
    while (statement.Step() == SQLITE_ROW)
    {
        records.push_back(MemoryFromRow(statement));
    }
    return records;
}

common::Result<void> SqliteStores::Erase(const domain::MemoryId& memory_id)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(m_Database->Handle(),
                        "DELETE FROM memory_records WHERE memory_id = ?;");
    if (!statement.ok())
    {
        return Result<void>::Err(statement.ErrorFor("memory erase prepare"));
    }
    statement.BindText(1, IdText(memory_id));
    if (statement.Step() != SQLITE_DONE)
    {
        return Result<void>::Err(statement.ErrorFor("memory erase"));
    }
    if (sqlite3_changes(m_Database->Handle()) == 0)
    {
        return Result<void>::Err(MakeError(ErrorCode::NotFound,
                                           "memory not found"));
    }
    return Result<void>::Ok();
}

common::Result<void> SqliteStores::Touch(const std::vector<domain::MemoryId>& ids,
                                         common::Timestamp now)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    for (const domain::MemoryId& id : ids)
    {
        Statement statement(
            m_Database->Handle(),
            "UPDATE memory_records SET last_used_at = ? "
            "WHERE memory_id = ? AND last_used_at < ?;");
        if (!statement.ok())
        {
            return Result<void>::Err(
                statement.ErrorFor("memory touch prepare"));
        }
        statement.BindInt(1, UnixMillis(now));
        statement.BindText(2, IdText(id));
        statement.BindInt(3, UnixMillis(now));
        if (statement.Step() != SQLITE_DONE)
        {
            return Result<void>::Err(statement.ErrorFor("memory touch"));
        }
    }
    return Result<void>::Ok();
}

common::Result<std::size_t> SqliteStores::PurgeExpired(
    common::Timestamp now)
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "DELETE FROM memory_records WHERE expires_at != 0 AND expires_at <= ?;");
    if (!statement.ok())
    {
        return Result<std::size_t>::Err(
            statement.ErrorFor("memory purge prepare"));
    }
    statement.BindInt(1, UnixMillis(now));
    if (statement.Step() != SQLITE_DONE)
    {
        return Result<std::size_t>::Err(statement.ErrorFor("memory purge"));
    }
    return Result<std::size_t>::Ok(
        static_cast<std::size_t>(sqlite3_changes(m_Database->Handle())));
}

std::vector<domain::TaskEvent> SqliteStores::ListEvents(
    const domain::TaskId& task_id) const
{
    std::lock_guard<std::mutex> lock(m_Database->Mutex());
    Statement statement(
        m_Database->Handle(),
        "SELECT event_id, task_id, turn_id, sequence, kind, payload_json, "
        "created_at FROM agent_events WHERE task_id = ? "
        "ORDER BY sequence ASC;");
    if (!statement.ok())
    {
        return {};
    }
    statement.BindText(1, IdText(task_id));
    std::vector<domain::TaskEvent> events;
    while (statement.Step() == SQLITE_ROW)
    {
        domain::TaskEvent event;
        event.event_id = IdFromText<domain::EventId>(statement.Text(0));
        event.task_id = IdFromText<domain::TaskId>(statement.Text(1));
        event.turn_id = IdFromText<domain::TurnId>(statement.Text(2));
        event.sequence = static_cast<std::uint64_t>(statement.Int(3));
        if (!TryKindFromText(statement.Text(4), event.kind))
        {
            continue;
        }
        event.payload_json = statement.Text(5);
        event.created_at = TimestampFrom(statement.Int(6));
        events.push_back(std::move(event));
    }
    return events;
}

} // namespace klina::storage
