#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "klina/common/Result.h"
#include "klina/common/Time.h"
#include "klina/domain/Risk.h"
#include "klina/domain/ids.h"

namespace klina::security
{

// Approval record for a would-be high-risk write (L3). Denied L3 writes do not
// consult this store; the contract lives here so an approval flow cannot be
// bolted on inside a tool handler.
enum class ApprovalStatus
{
    Pending = 0,
    Approved,
    Denied,
    Expired,
};

inline const char* ApprovalStatusName(ApprovalStatus status)
{
    switch (status)
    {
    case ApprovalStatus::Pending:
        return "pending";
    case ApprovalStatus::Approved:
        return "approved";
    case ApprovalStatus::Denied:
        return "denied";
    case ApprovalStatus::Expired:
        return "expired";
    }
    return "unknown";
}

inline bool IsTerminalApproval(ApprovalStatus status)
{
    return status != ApprovalStatus::Pending;
}

// Identity is the command record the approval authorizes. The command id is
// generated before the approval request so a decision can never be applied to
// a different command.
struct ApprovalRecord
{
    domain::CommandRecordId command_record_id;
    domain::PrincipalId principal_id;
    domain::ToolCallId tool_call_id;
    std::string tool_id;
    domain::RiskLevel risk = domain::RiskLevel::L3;
    ApprovalStatus status = ApprovalStatus::Pending;
    std::string summary;
    std::string reason;
    common::Timestamp requested_at{};
    common::Timestamp decided_at{};
};

class IApprovalStore
{
public:
    virtual ~IApprovalStore() = default;

    // Creates a Pending record. The same command cannot have two approvals.
    virtual common::Result<void> Request(ApprovalRecord record) = 0;

    virtual std::optional<ApprovalRecord> Find(
        domain::CommandRecordId command_record_id) const = 0;

    // Only Pending records can be decided. Repeating the same terminal
    // decision is a no-op; a different decision is a conflict.
    virtual common::Result<void> Decide(
        domain::CommandRecordId command_record_id,
        ApprovalStatus decision,
        std::string reason) = 0;

    // Expires a Pending record; terminal decisions are never rewritten.
    virtual common::Result<void> Expire(
        domain::CommandRecordId command_record_id) = 0;
};

class InMemoryApprovalStore final : public IApprovalStore
{
public:
    common::Result<void> Request(ApprovalRecord record) override
    {
        if (record.command_record_id.IsNil())
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "approval needs a command record id"));
        }
        if (record.status != ApprovalStatus::Pending)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "a new approval must be pending"));
        }
        record.requested_at = common::Now();
        record.decided_at = {};

        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_ByCommand.count(record.command_record_id) != 0)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Conflict,
                "command already has an approval record"));
        }
        m_ByCommand.emplace(record.command_record_id, std::move(record));
        return common::Result<void>::Ok();
    }

    std::optional<ApprovalRecord> Find(
        domain::CommandRecordId command_record_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_ByCommand.find(command_record_id);
        if (it == m_ByCommand.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    common::Result<void> Decide(
        domain::CommandRecordId command_record_id,
        ApprovalStatus decision,
        std::string reason) override
    {
        if (decision == ApprovalStatus::Pending)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "decision must be terminal"));
        }

        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_ByCommand.find(command_record_id);
        if (it == m_ByCommand.end())
        {
            return common::Result<void>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "unknown approval"));
        }
        ApprovalRecord& record = it->second;
        if (record.status == decision && reason == record.reason)
        {
            return common::Result<void>::Ok();
        }
        if (IsTerminalApproval(record.status))
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Conflict,
                "approval already decided as "
                    + std::string(ApprovalStatusName(record.status))));
        }
        record.status = decision;
        record.reason = std::move(reason);
        record.decided_at = common::Now();
        return common::Result<void>::Ok();
    }

    common::Result<void> Expire(
        domain::CommandRecordId command_record_id) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_ByCommand.find(command_record_id);
        if (it == m_ByCommand.end())
        {
            return common::Result<void>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "unknown approval"));
        }
        ApprovalRecord& record = it->second;
        if (record.status == ApprovalStatus::Expired)
        {
            return common::Result<void>::Ok();
        }
        if (IsTerminalApproval(record.status))
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Conflict,
                "terminal approval cannot expire"));
        }
        record.status = ApprovalStatus::Expired;
        record.decided_at = common::Now();
        return common::Result<void>::Ok();
    }

private:
    mutable std::mutex m_Mutex;
    std::map<domain::CommandRecordId, ApprovalRecord> m_ByCommand;
};

} // namespace klina::security
