#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <vector>

#include "klina/common/Result.h"
#include "klina/common/Time.h"
#include "klina/domain/ids.h"

namespace klina::security
{

// Saga protocol around the "write PREPARED audit +
// create command record + first attempt" step. Each attempt has one ledger
// entry:
//
//   Started -> AuditWritten -> CommandWritten -> Ready -> Resolved
//
// A crash can leave an entry before Resolved. Startup reconciliation compares
// the ledger against the audit repository and command journal, advances the
// entry to the state the evidence supports, and reports an entry that claims
// more progress than the stores can prove as RECOVERY_REQUIRED. Reconcile is
// idempotent: repeating it with the same evidence is a no-op.
enum class SagaState
{
    Started = 0,
    AuditWritten,
    CommandWritten,
    Ready,
    Resolved,
};

inline const char* SagaStateName(SagaState state)
{
    switch (state)
    {
    case SagaState::Started:
        return "started";
    case SagaState::AuditWritten:
        return "audit_written";
    case SagaState::CommandWritten:
        return "command_written";
    case SagaState::Ready:
        return "ready";
    case SagaState::Resolved:
        return "resolved";
    }
    return "unknown";
}

struct SagaEntry
{
    domain::AttemptId attempt_id;
    domain::CommandRecordId command_record_id;
    SagaState state = SagaState::Started;
    common::Timestamp created_at{};
    common::Timestamp updated_at{};
};

class ISagaRecoveryLedger
{
public:
    virtual ~ISagaRecoveryLedger() = default;

    // Safe to replay for the same attempt: a second Begin with the same
    // command record is a no-op, not a reset.
    virtual common::Result<void> Begin(
        domain::AttemptId attempt_id,
        domain::CommandRecordId command_record_id) = 0;

    // Moves exactly one step forward. Skipping a state, moving backwards or
    // jumping to Resolved is rejected.
    virtual common::Result<void> Advance(domain::AttemptId attempt_id,
                                         SagaState next) = 0;

    // Only a Ready entry can be resolved; resolving twice is a no-op.
    virtual common::Result<void> Resolve(domain::AttemptId attempt_id) = 0;

    virtual std::optional<SagaEntry> Find(
        domain::AttemptId attempt_id) const = 0;

    // Every entry that is not Resolved. These are the startup scan results.
    virtual std::vector<SagaEntry> FindUnresolved() const = 0;

    // Compares the entry with what the audit repository and command journal
    // actually contain, and advances or reports inconsistency.
    virtual common::Result<void> Reconcile(domain::AttemptId attempt_id,
                                           bool audit_present,
                                           bool command_present) = 0;
};

// In-memory implementation. A durable ledger backed by storage makes a crash
// between audit and command write recoverable.
class InMemorySagaRecoveryLedger final : public ISagaRecoveryLedger
{
public:
    common::Result<void> Begin(
        domain::AttemptId attempt_id,
        domain::CommandRecordId command_record_id) override
    {
        if (attempt_id.IsNil() || command_record_id.IsNil())
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "saga entry needs an attempt and a command record"));
        }

        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Entries.find(attempt_id);
        if (it != m_Entries.end())
        {
            if (it->second.command_record_id != command_record_id)
            {
                return common::Result<void>::Err(common::MakeError(
                    common::ErrorCode::Conflict,
                    "attempt already belongs to another command"));
            }
            return common::Result<void>::Ok();
        }

        SagaEntry entry;
        entry.attempt_id = attempt_id;
        entry.command_record_id = command_record_id;
        entry.state = SagaState::Started;
        entry.created_at = common::Now();
        entry.updated_at = entry.created_at;
        m_Entries.emplace(attempt_id, std::move(entry));
        return common::Result<void>::Ok();
    }

    common::Result<void> Advance(domain::AttemptId attempt_id,
                                 SagaState next) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Entries.find(attempt_id);
        if (it == m_Entries.end())
        {
            return common::Result<void>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "unknown saga entry"));
        }
        SagaEntry& entry = it->second;
        if (entry.state == SagaState::Resolved)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Conflict, "saga entry is resolved"));
        }
        if (next == SagaState::Resolved)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "use Resolve to complete a saga entry"));
        }
        if (Ordinal(next) != Ordinal(entry.state) + 1)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Conflict,
                "saga state must advance one step at a time"));
        }
        entry.state = next;
        entry.updated_at = common::Now();
        return common::Result<void>::Ok();
    }

    common::Result<void> Resolve(domain::AttemptId attempt_id) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Entries.find(attempt_id);
        if (it == m_Entries.end())
        {
            return common::Result<void>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "unknown saga entry"));
        }
        SagaEntry& entry = it->second;
        if (entry.state == SagaState::Resolved)
        {
            return common::Result<void>::Ok();
        }
        if (entry.state != SagaState::Ready)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Conflict,
                "saga entry is not ready to resolve"));
        }
        entry.state = SagaState::Resolved;
        entry.updated_at = common::Now();
        return common::Result<void>::Ok();
    }

    std::optional<SagaEntry> Find(
        domain::AttemptId attempt_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Entries.find(attempt_id);
        if (it == m_Entries.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    std::vector<SagaEntry> FindUnresolved() const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        std::vector<SagaEntry> entries;
        for (const auto& pair : m_Entries)
        {
            if (pair.second.state != SagaState::Resolved)
            {
                entries.push_back(pair.second);
            }
        }
        return entries;
    }

    common::Result<void> Reconcile(domain::AttemptId attempt_id,
                                   bool audit_present,
                                   bool command_present) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Entries.find(attempt_id);
        if (it == m_Entries.end())
        {
            return common::Result<void>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "unknown saga entry"));
        }
        SagaEntry& entry = it->second;
        if (entry.state == SagaState::Resolved)
        {
            return common::Result<void>::Ok();
        }

        // Every state at or beyond a write requires that write's evidence.
        if (Ordinal(entry.state) >= Ordinal(SagaState::AuditWritten)
            && !audit_present)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::RecoveryRequired,
                "saga ledger claims an audit row that is missing"));
        }
        if (Ordinal(entry.state) >= Ordinal(SagaState::CommandWritten)
            && !command_present)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::RecoveryRequired,
                "saga ledger claims a command record that is missing"));
        }

        const SagaState implied = ImpliedState(audit_present, command_present);
        if (Ordinal(implied) < Ordinal(entry.state))
        {
            // The ledger claims a write the stores cannot prove. Never move
            // backwards and never guess; recovery must resolve this by hand.
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::RecoveryRequired,
                "saga ledger claims progress missing from storage"));
        }
        if (implied != entry.state)
        {
            entry.state = implied;
            entry.updated_at = common::Now();
        }
        return common::Result<void>::Ok();
    }

    std::size_t Size() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Entries.size();
    }

    std::size_t UnresolvedCount() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        std::size_t count = 0;
        for (const auto& pair : m_Entries)
        {
            if (pair.second.state != SagaState::Resolved)
            {
                ++count;
            }
        }
        return count;
    }

private:
    static int Ordinal(SagaState state)
    {
        return static_cast<int>(state);
    }

    static SagaState ImpliedState(bool audit_present, bool command_present)
    {
        if (audit_present && command_present)
        {
            return SagaState::Ready;
        }
        if (audit_present)
        {
            return SagaState::AuditWritten;
        }
        if (command_present)
        {
            return SagaState::CommandWritten;
        }
        return SagaState::Started;
    }

    mutable std::mutex m_Mutex;
    std::map<domain::AttemptId, SagaEntry> m_Entries;
};

} // namespace klina::security
