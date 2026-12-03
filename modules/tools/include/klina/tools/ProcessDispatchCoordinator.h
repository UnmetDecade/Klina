#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>

#include "klina/security/DispatchCoordinator.h"
#include "klina/security/EmergencyStop.h"
#include "klina/security/PermissionRevocation.h"

namespace klina::tools
{

// In-process implementation of the dispatch linearization contract. All
// state transitions happen under one mutex; no network or handler call is
// made while this lock is held.
class ProcessDispatchCoordinator final : public security::IDispatchCoordinator
{
public:
    ProcessDispatchCoordinator(security::IEmergencyStop& stop,
                               security::IPermissionRevocation& revocation);

    common::Result<security::DispatchPermit> Acquire(
        domain::AttemptId attempt_id,
        domain::PrincipalId principal_id,
        std::uint64_t permission_version) override;

    common::Result<security::SendToken> TryBeginSend(
        domain::DispatchPermitId permit_id,
        domain::DispatchGeneration generation) override;

    common::Result<void> Complete(
        domain::DispatchPermitId permit_id,
        security::PermitState terminal_state) override;

    void CloseAndRevoke() override;
    common::Result<void> Reopen() override;
    bool IsAccepting() const override;

    domain::DispatchGeneration Generation() const override;
    security::PermitState State(
        domain::DispatchPermitId permit_id) const override;
    std::size_t ActivePermitCount() const override;
    std::size_t SendingCount() const override;

private:
    struct Entry
    {
        security::DispatchPermit permit;
        domain::AttemptId attempt_id;
        domain::PrincipalId principal_id;
        std::uint64_t permission_version = 0;
        security::PermitState state = security::PermitState::Authorized;
    };

    security::IEmergencyStop& m_Stop;
    security::IPermissionRevocation& m_Revocation;

    mutable std::mutex m_Mutex;
    bool m_Accepting = true;
    domain::DispatchGeneration m_Generation = 1;
    std::map<domain::DispatchPermitId, Entry> m_Permits;
    std::size_t m_Active = 0;
    std::size_t m_Sending = 0;
};

} // namespace klina::tools
