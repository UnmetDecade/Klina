#pragma once

#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/domain/ids.h"

namespace klina::security
{

enum class AuditPhase
{
    Prepared = 0,
    Result,
};

inline const char* AuditPhaseName(AuditPhase phase)
{
    return phase == AuditPhase::Prepared ? "prepared" : "result";
}

// Two-phase audit. PREPARED is written before any dispatch permit exists;
// RESULT is written for every terminal command state, including failures and
// unclear outcomes. A command with a PREPARED row and no RESULT row is a
// recovery candidate after a crash.
struct AuditRecord
{
    domain::AuditId audit_id;
    AuditPhase phase = AuditPhase::Prepared;
    domain::CommandRecordId command_record_id;
    domain::AttemptId attempt_id;
    domain::ToolCallId tool_call_id;
    domain::IdempotencyKey idempotency_key;
    domain::SubmissionId submission_id;
    domain::PrincipalId principal_id;
    domain::TaskId task_id;
    domain::CorrelationId correlation_id;
    std::string tool_id;
    std::string summary;
    std::string detail;
    common::Timestamp created_at{};
};

class IAuditSink
{
public:
    virtual ~IAuditSink() = default;

    // Writes one row. Implementations assign audit_id when it is nil and must
    // not silently replace a row that already exists.
    virtual common::Result<domain::AuditId> Write(AuditRecord record) = 0;
};

class IAuditRepository : public IAuditSink
{
public:
    // Ordered by write time.
    virtual std::vector<AuditRecord> FindByCommand(
        domain::CommandRecordId command_record_id) const = 0;
};

// In-memory repository. It is not durable; the transactional storage
// implementation makes audits persist across restarts.
class InMemoryAuditRepository final : public IAuditRepository
{
public:
    common::Result<domain::AuditId> Write(AuditRecord record) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (record.audit_id.IsNil())
        {
            record.audit_id =
                domain::AuditId(common::Uuid::Generate());
        }
        if (m_ById.count(record.audit_id) != 0)
        {
            return common::Result<domain::AuditId>::Err(
                common::MakeError(common::ErrorCode::Conflict,
                                  "duplicate audit id"));
        }
        if (common::UnixMillis(record.created_at) == 0)
        {
            record.created_at = common::Now();
        }
        const domain::AuditId id = record.audit_id;
        m_Rows.push_back(std::move(record));
        m_ById.insert(id);
        return common::Result<domain::AuditId>::Ok(id);
    }

    std::vector<AuditRecord> FindByCommand(
        domain::CommandRecordId command_record_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        std::vector<AuditRecord> rows;
        for (const AuditRecord& row : m_Rows)
        {
            if (row.command_record_id == command_record_id)
            {
                rows.push_back(row);
            }
        }
        return rows;
    }

    std::vector<AuditRecord> All() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Rows;
    }

    std::size_t Size() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Rows.size();
    }

private:
    mutable std::mutex m_Mutex;
    std::vector<AuditRecord> m_Rows;
    std::set<domain::AuditId> m_ById;
};

} // namespace klina::security
