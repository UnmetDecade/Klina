#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/AgentStore.h"
#include "klina/domain/Conversation.h"
#include "klina/domain/Memory.h"
#include "klina/security/Audit.h"
#include "klina/security/CommandJournal.h"
#include "klina/security/CommandPreparation.h"
#include "klina/security/SagaRecoveryLedger.h"
#include "klina/storage/SqliteDatabase.h"

namespace klina::storage
{

struct ReconciliationReport
{
    // Ledger entries examined because they were not Resolved.
    std::size_t inspected = 0;
    // Entries the stores proved complete and which were resolved.
    std::size_t resolved = 0;
    // Entries that claim more than the stores prove, or that cannot reach
    // Ready. Any entry here keeps the write gate closed.
    std::vector<domain::AttemptId> inconsistent;
    // True only when the check ran to completion and its resolution writes
    // were committed. A failed check or a failed COMMIT is not "clean" even
    // when no inconsistent rows were observed.
    bool checked = false;
    bool persisted = false;
    // Populated when the reconciliation transaction could not be committed.
    // Kept separate from inconsistent so the original evidence is not lost.
    std::string persistence_error;

    bool Clean() const { return checked && persisted && inconsistent.empty(); }
};

// Durable stores: audit repository, command journal, saga recovery
// ledger, atomic command preparation and agent task/event storage. One class
// so the preparation transaction can touch all related tables under one Mutex
// and one SQLite transaction.
class SqliteStores final : public security::IAuditRepository,
                           public security::ICommandJournal,
                           public security::ISagaRecoveryLedger,
                           public security::IAtomicCommandPreparer,
                           public domain::IAgentStore,
                           public domain::IConversationStore,
                           public domain::IMemoryStore
{
public:
    // Opens, migrates and returns ready stores. The database is durable only
    // when the path is a file; ":memory:" is accepted for ephemeral stores.
    static common::Result<std::shared_ptr<SqliteStores>> Open(
        const std::string& path);

    explicit SqliteStores(std::shared_ptr<SqliteDatabase> database);
    ~SqliteStores() override;

    SqliteStores(const SqliteStores&) = delete;
    SqliteStores& operator=(const SqliteStores&) = delete;

    const std::shared_ptr<SqliteDatabase>& Database() const
    {
        return m_Database;
    }

    // IAuditRepository.
    common::Result<domain::AuditId> Write(
        security::AuditRecord record) override;
    std::vector<security::AuditRecord> FindByCommand(
        domain::CommandRecordId command_record_id) const override;

    // ICommandJournal.
    common::Result<security::CommandRecord> Create(
        const security::CommandRecord& record) override;
    common::Result<void> Update(
        const security::CommandRecord& record) override;
    std::optional<security::CommandRecord> FindByKey(
        domain::IdempotencyKey key) const override;
    std::optional<security::CommandRecord> FindBySubmission(
        domain::SubmissionId submission_id) const override;
    std::optional<security::CommandRecord> Find(
        domain::CommandRecordId id) const override;
    std::optional<security::CommandRecord> FindByRetryRequest(
        domain::RetryRequestId retry_request_id) const override;

    // ISagaRecoveryLedger.
    common::Result<void> Begin(
        domain::AttemptId attempt_id,
        domain::CommandRecordId command_record_id) override;
    common::Result<void> Advance(domain::AttemptId attempt_id,
                                 security::SagaState next) override;
    common::Result<void> Resolve(domain::AttemptId attempt_id) override;
    std::optional<security::SagaEntry> Find(
        domain::AttemptId attempt_id) const override;
    std::vector<security::SagaEntry> FindUnresolved() const override;
    common::Result<void> Reconcile(domain::AttemptId attempt_id,
                                   bool audit_present,
                                   bool command_present) override;

    // IAtomicCommandPreparer.
    common::Result<void> CommitPreparation(
        const security::CommandRecord& record,
        const security::AuditRecord& prepared_audit,
        bool new_command) override;

    // domain::IAgentStore. The task row and its event are written in one
    // transaction.
    common::Result<void> CreateTask(const domain::AgentTask& task,
                                    const domain::TaskEvent& accepted) override;
    common::Result<void> SaveTask(const domain::AgentTask& task,
                                  const domain::TaskEvent& event) override;
    common::Result<void> AppendEvent(
        const domain::TaskEvent& event) override;
    std::optional<domain::AgentTask> FindTask(
        const domain::TaskId& task_id) const override;
    std::vector<domain::AgentTask> ListUnfinished(
        std::size_t limit) const override;
    std::vector<domain::TaskEvent> ListEvents(
        const domain::TaskId& task_id) const override;

    // domain::IConversationStore.
    common::Result<void> CreateSession(
        const domain::ConversationSession& session) override;
    common::Result<void> AppendMessage(
        const domain::ConversationMessage& message) override;
    std::optional<domain::ConversationSession> FindSession(
        const domain::SessionId& session_id) const override;
    common::Result<void> UpdateSessionTitle(
        const domain::SessionId& session_id, std::string title) override;
    std::vector<domain::ConversationMessage> ListMessages(
        const domain::SessionId& session_id, std::size_t limit) const override;
    bool HasTurnMessage(const domain::SessionId& session_id,
                        const domain::TurnId& turn_id,
                        domain::MessageRole role) const override;

    // domain::IMemoryStore.
    common::Result<void> Save(const domain::MemoryRecord& record) override;
    common::Result<void> Update(const domain::MemoryRecord& record) override;
    std::optional<domain::MemoryRecord> Find(
        const domain::MemoryId& memory_id) const override;
    std::optional<domain::MemoryRecord> FindLatest(
        const domain::PrincipalId& owner_id, const std::string& project_id,
        domain::MemoryKind kind, const std::string& key) const override;
    std::vector<domain::MemoryRecord> ListByOwner(
        const domain::PrincipalId& owner_id, std::size_t limit) const override;
    std::vector<domain::MemoryRecord> ListCandidates(
        const domain::MemoryQuery& query) const override;
    common::Result<void> Erase(const domain::MemoryId& memory_id) override;
    common::Result<void> Touch(const std::vector<domain::MemoryId>& ids,
                               common::Timestamp now) override;
    common::Result<std::size_t> PurgeExpired(
        common::Timestamp now) override;

    // Startup scan. Resolves every entry the stores can prove Ready and
    // reports the rest. Callers must not enable real writes unless Clean().
    ReconciliationReport ReconcileStartup();

    // Diagnostics for crash/reopen recovery.
    std::size_t AuditRowCount() const;
    std::size_t CommandCount() const;

private:
    common::Result<void> InsertRecord(const security::CommandRecord& record);
    common::Result<void> UpdateRecord(const security::CommandRecord& record);
    std::optional<security::CommandRecord> LoadRecord(
        const std::string& id) const;
    std::optional<security::CommandRecord> FindByText(
        const char* sql, const std::string& value) const;
    std::optional<security::SagaEntry> LoadSaga(
        const std::string& attempt_id) const;
    common::Result<void> InsertAttempt(
        domain::CommandRecordId command_record_id,
        const security::CommandAttempt& attempt);
    common::Result<domain::AuditId> InsertAudit(
        const security::AuditRecord& record);
    common::Result<void> ReconcileInTransaction(
        const std::string& attempt_id, bool audit_present,
        bool command_present, std::optional<security::SagaState>* state);

    std::shared_ptr<SqliteDatabase> m_Database;
};

// Small transaction helper for the SQLite call sites.
class SqliteTransaction
{
public:
    explicit SqliteTransaction(SqliteDatabase& database);
    ~SqliteTransaction();
    SqliteTransaction(const SqliteTransaction&) = delete;
    SqliteTransaction& operator=(const SqliteTransaction&) = delete;

    common::Result<void> Begin();
    common::Result<void> Commit();
    // Returns the ROLLBACK error when the attempt fails. Callers that cannot
    // act on it may ignore the result, but the transaction keeps its active
    // state whenever SQLite still reports an open transaction.
    common::Result<void> Rollback();

private:
    SqliteDatabase& m_Database;
    bool m_Active = false;
};

} // namespace klina::storage
