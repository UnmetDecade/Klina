#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "klina/common/Result.h"
#include "klina/common/Time.h"
#include "klina/domain/Principal.h"
#include "klina/domain/ToolCall.h"
#include "klina/domain/ToolResult.h"
#include "klina/domain/ids.h"

namespace klina::security
{

// Aggregate state of one logical command (one idempotency key). Attempts are
// separate ledger rows: a retry appends an attempt, it never rewrites the
// original attempt's evidence.
//
// State semantics (K-003). The journal and the local SQLite transaction are
// one atomic unit; the remote device, Home Assistant or subprocess is not.
// No state below claims a distributed transaction:
//
//   Prepared   The command row, PREPARED audit and (when durable) the saga
//              row are committed locally. No handler has run and no byte has
//              been written. This is the only state from which replaying the
//              request is provably safe.
//   Dispatched The local send barrier opened: a permit was granted and
//              TryBeginSend succeeded, so the local side has entered the
//              dispatch phase. This proves intent to send, not that the
//              remote side received or executed anything. A crash here is
//              "possibly sent".
//   Confirmed  A handler returned success and the result audit is durable.
//              The remote side accepted the request; the journal still does
//              not prove the physical effect persisted beyond what the
//              handler verified.
//   Failed     The handler returned a definitive failure before the remote
//              side could have acted (rejected before send, policy denial,
//              schema error). Only this state is safe to retry automatically.
//   UnknownOutcome
//              The request may have been sent but no definitive result was
//              observed (transport failure after send, crash between
//              Dispatched and Confirmed, verification timeout, missing
//              handler). It must never be replayed automatically; recovery
//              either reads the remote state back or asks the user.
//   RecoveryRequired
//              Startup reconciliation found the row unfinished and cannot
//              tell whether the side effect happened. Same handling as
//              UnknownOutcome, but terminal for the owning task.
//
// Startup recovery therefore distinguishes "definitely not sent" (Prepared)
// from "possibly sent" (Dispatched/UnknownOutcome) and never invents a
// missing result.
enum class CommandState
{
    Prepared = 0,
    Dispatched,
    Confirmed,
    Failed,
    UnknownOutcome,
    RecoveryRequired,
};

inline const char* CommandStateName(CommandState state)
{
    switch (state)
    {
    case CommandState::Prepared:
        return "prepared";
    case CommandState::Dispatched:
        return "dispatched";
    case CommandState::Confirmed:
        return "confirmed";
    case CommandState::Failed:
        return "failed";
    case CommandState::UnknownOutcome:
        return "unknown_outcome";
    case CommandState::RecoveryRequired:
        return "recovery_required";
    }
    return "unknown";
}

enum class AttemptState
{
    Created = 0,
    Authorized,
    Sent,
    Confirmed,
    Failed,
    UnknownOutcome,
    Revoked,
};

inline const char* AttemptStateName(AttemptState state)
{
    switch (state)
    {
    case AttemptState::Created:
        return "created";
    case AttemptState::Authorized:
        return "authorized";
    case AttemptState::Sent:
        return "sent";
    case AttemptState::Confirmed:
        return "confirmed";
    case AttemptState::Failed:
        return "failed";
    case AttemptState::UnknownOutcome:
        return "unknown_outcome";
    case AttemptState::Revoked:
        return "revoked";
    }
    return "unknown";
}

// entered_sending is set only after TryBeginSend succeeds. bytes_written and
// provably_unsent are evidence reported by the handler, not supplied by the
// model or the retry requester.
struct CommandAttempt
{
    domain::AttemptId id;
    domain::AttemptNo attempt_no = 1;
    AttemptState state = AttemptState::Created;
    domain::FailureClass failure = domain::FailureClass::None;
    bool entered_sending = false;
    bool bytes_written = false;
    bool provably_unsent = false;
    std::string evidence_kind;
    std::string message;
    std::string detail;
    bool verified = false;
    common::Timestamp created_at{};
    common::Timestamp updated_at{};
};

struct CommandRecord
{
    domain::CommandRecordId id;
    domain::IdempotencyKey idempotency_key;
    domain::SubmissionId submission_id;
    std::string request_fingerprint;
    domain::PrincipalId principal_id;
    domain::ToolCallId tool_call_id;
    domain::TaskId task_id;
    domain::TurnId turn_id;
    domain::SessionId session_id;
    domain::CorrelationId correlation_id;
    std::string tool_id;
    std::string schema_version;
    // Canonical arguments are kept so a retry re-evaluates policy against the
    // same command rather than trusting a caller-supplied replay.
    domain::ToolArguments arguments;
    CommandState state = CommandState::Prepared;
    domain::AttemptNo attempt_count = 0;
    std::vector<CommandAttempt> attempts;
    domain::RetryRequestId retry_request_id;
    std::string last_message;
    std::string last_detail;
    common::Timestamp created_at{};
    common::Timestamp updated_at{};
};

// In-memory journal. Create is atomic on (idempotency_key,
// submission_id); Update replaces the aggregate and keeps the indexes
// consistent. Durable implementations must use one storage transaction for
// command + attempt + PREPARED audit.
class ICommandJournal
{
public:
    virtual ~ICommandJournal() = default;

    virtual common::Result<CommandRecord> Create(
        const CommandRecord& record) = 0;
    virtual common::Result<void> Update(const CommandRecord& record) = 0;

    virtual std::optional<CommandRecord> FindByKey(
        domain::IdempotencyKey key) const = 0;
    virtual std::optional<CommandRecord> FindBySubmission(
        domain::SubmissionId submission_id) const = 0;
    virtual std::optional<CommandRecord> Find(
        domain::CommandRecordId id) const = 0;
    virtual std::optional<CommandRecord> FindByRetryRequest(
        domain::RetryRequestId retry_request_id) const = 0;
};

class InMemoryCommandJournal final : public ICommandJournal
{
public:
    common::Result<CommandRecord> Create(
        const CommandRecord& record) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (record.id.IsNil() || record.idempotency_key.IsNil()
            || record.submission_id.IsNil())
        {
            return common::Result<CommandRecord>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "command record needs id, key and submission"));
        }
        if (m_ById.count(record.id) != 0
            || m_ByKey.count(record.idempotency_key) != 0
            || m_BySubmission.count(record.submission_id) != 0)
        {
            return common::Result<CommandRecord>::Err(
                common::MakeError(common::ErrorCode::Conflict,
                                  "command record already exists"));
        }
        m_ById.emplace(record.id, record);
        m_ByKey.emplace(record.idempotency_key, record);
        m_BySubmission.emplace(record.submission_id, record);
        if (!record.retry_request_id.IsNil())
        {
            m_ByRetry.emplace(record.retry_request_id, record);
        }
        return common::Result<CommandRecord>::Ok(record);
    }

    common::Result<void> Update(const CommandRecord& record) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto existing = m_ById.find(record.id);
        if (existing == m_ById.end())
        {
            return common::Result<void>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "unknown command record"));
        }
        // Identity columns are immutable. Only state/attempts/messages change.
        if (existing->second.idempotency_key != record.idempotency_key
            || existing->second.submission_id != record.submission_id
            || existing->second.request_fingerprint
                != record.request_fingerprint)
        {
            return common::Result<void>::Err(
                common::MakeError(common::ErrorCode::Conflict,
                                  "command identity cannot change"));
        }
        existing->second = record;
        m_ByKey[record.idempotency_key] = record;
        m_BySubmission[record.submission_id] = record;
        if (!record.retry_request_id.IsNil())
        {
            m_ByRetry[record.retry_request_id] = record;
        }
        return common::Result<void>::Ok();
    }

    std::optional<CommandRecord> FindByKey(
        domain::IdempotencyKey key) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_ByKey.find(key);
        if (it == m_ByKey.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    std::optional<CommandRecord> FindBySubmission(
        domain::SubmissionId submission_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_BySubmission.find(submission_id);
        if (it == m_BySubmission.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    std::optional<CommandRecord> Find(
        domain::CommandRecordId id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_ById.find(id);
        if (it == m_ById.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    std::optional<CommandRecord> FindByRetryRequest(
        domain::RetryRequestId retry_request_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_ByRetry.find(retry_request_id);
        if (it == m_ByRetry.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    std::size_t Size() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_ById.size();
    }

private:
    mutable std::mutex m_Mutex;
    std::unordered_map<domain::CommandRecordId, CommandRecord> m_ById;
    std::unordered_map<domain::IdempotencyKey, CommandRecord> m_ByKey;
    std::unordered_map<domain::SubmissionId, CommandRecord> m_BySubmission;
    std::unordered_map<domain::RetryRequestId, CommandRecord> m_ByRetry;
};

} // namespace klina::security
