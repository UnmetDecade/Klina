#pragma once

#include <cstddef>
#include <mutex>
#include <string>

#include "klina/domain/ToolInvoker.h"
#include "klina/security/Audit.h"
#include "klina/security/CommandJournal.h"
#include "klina/security/CommandPreparation.h"
#include "klina/security/DispatchCoordinator.h"
#include "klina/security/EmergencyStop.h"
#include "klina/security/PermissionRevocation.h"
#include "klina/security/WriteGate.h"
#include "klina/tools/PolicyEngine.h"
#include "klina/tools/ToolRegistry.h"

namespace klina::tools
{

// The only write path. It owns the fixed order:
//   schema -> principal/task -> normalize/fingerprint -> journal lookup ->
//   stop/revocation precheck -> policy -> PREPARED (+ first attempt + audit)
//   -> dispatch permit -> TryBeginSend -> handler -> RESULT audit.
// A handler can only be reached after TryBeginSend succeeded.
class ToolExecutor final : public domain::IToolInvoker
{
public:
    struct Dependencies
    {
        const domain::IToolCatalog& catalog;
        const ToolRegistry& registry;
        const PolicyEngine& policy;
        security::ICommandJournal& journal;
        security::IAuditRepository& audit;
        security::IEmergencyStop& stop;
        security::IPermissionRevocation& revocation;
        security::IDispatchCoordinator& dispatch;
        // Optional durable atomic preparation (journal + attempt + PREPARED
        // audit in one transaction). Required before real device writes.
        security::IAtomicCommandPreparer* preparation = nullptr;
        // Optional real-device write gate. When set it is checked before the
        // command is prepared and again after the permit is acquired.
        security::IWriteGate* write_gate = nullptr;
    };

    explicit ToolExecutor(Dependencies dependencies,
                          std::size_t max_attempts = 3);

    common::Result<domain::ToolCallReceipt> Submit(
        const domain::ToolSubmitRequest& request) override;

    common::Result<domain::ToolCallReceipt> RetryCommand(
        const domain::RetryCommandRequest& request) override;

private:
    common::Result<domain::ToolCallReceipt> RunAttempt(
        security::CommandRecord& record,
        security::CommandAttempt& attempt,
        const domain::Principal& principal,
        const domain::TaskContext& context);

    security::AuditRecord MakeAuditRow(
        const security::CommandRecord& record,
        const security::CommandAttempt& attempt,
        security::AuditPhase phase,
        const std::string& summary,
        const std::string& detail) const;

    common::Result<void> WriteAudit(
        const security::CommandRecord& record,
        const security::CommandAttempt& attempt,
        security::AuditPhase phase,
        const std::string& summary,
        const std::string& detail);

    common::Result<void> FailBeforeDispatch(
        security::CommandRecord& record,
        security::CommandAttempt& attempt,
        const std::string& evidence_kind,
        const std::string& message);

    common::Result<void> CheckAdmission(const domain::Principal& principal,
                                        const domain::TaskContext& context);

    Dependencies m_Deps;
    std::size_t m_MaxAttempts;
    mutable std::mutex m_Mutex;
};

} // namespace klina::tools
