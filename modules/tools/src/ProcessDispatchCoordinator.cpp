#include "klina/tools/ProcessDispatchCoordinator.h"

#include "klina/common/Uuid.h"

namespace klina::tools
{

namespace
{

bool IsTerminal(security::PermitState state)
{
    return state == security::PermitState::Completed
        || state == security::PermitState::Failed
        || state == security::PermitState::UnknownOutcome
        || state == security::PermitState::Revoked;
}

} // namespace

ProcessDispatchCoordinator::ProcessDispatchCoordinator(
    security::IEmergencyStop& stop,
    security::IPermissionRevocation& revocation)
    : m_Stop(stop)
    , m_Revocation(revocation)
{
}

common::Result<security::DispatchPermit> ProcessDispatchCoordinator::Acquire(
    domain::AttemptId attempt_id,
    domain::PrincipalId principal_id,
    std::uint64_t permission_version)
{
    if (m_Stop.IsStopped())
    {
        return common::Result<security::DispatchPermit>::Err(
            common::MakeError(common::ErrorCode::EmergencyStop,
                              "emergency stop is active"));
    }
    if (m_Revocation.IsRevoked(principal_id))
    {
        return common::Result<security::DispatchPermit>::Err(
            common::MakeError(common::ErrorCode::PermissionRevoked,
                              "principal permission is revoked"));
    }
    if (m_Revocation.Version(principal_id) != permission_version)
    {
        return common::Result<security::DispatchPermit>::Err(
            common::MakeError(common::ErrorCode::PermissionRevoked,
                              "stale principal permission version"));
    }

    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Accepting)
    {
        return common::Result<security::DispatchPermit>::Err(
            common::MakeError(common::ErrorCode::EmergencyStop,
                              "dispatch barrier is closed"));
    }

    Entry entry;
    entry.permit.id =
        domain::DispatchPermitId(common::Uuid::Generate());
    entry.permit.generation = m_Generation;
    entry.attempt_id = attempt_id;
    entry.principal_id = principal_id;
    entry.permission_version = permission_version;
    entry.state = security::PermitState::Authorized;
    m_Permits.emplace(entry.permit.id, entry);
    ++m_Active;
    return common::Result<security::DispatchPermit>::Ok(entry.permit);
}

common::Result<security::SendToken> ProcessDispatchCoordinator::TryBeginSend(
    domain::DispatchPermitId permit_id,
    domain::DispatchGeneration generation)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_Permits.find(permit_id);
    if (it == m_Permits.end())
    {
        return common::Result<security::SendToken>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "unknown dispatch permit"));
    }
    Entry& entry = it->second;
    // A closed generation is the stronger fact: even an already-revoked
    // permit must report the stop/barrier, not a generic state conflict.
    if (!m_Accepting || generation != m_Generation)
    {
        if (entry.state == security::PermitState::Authorized)
        {
            entry.state = security::PermitState::Revoked;
            --m_Active;
        }
        return common::Result<security::SendToken>::Err(
            common::MakeError(common::ErrorCode::EmergencyStop,
                              "permit generation was closed"));
    }
    if (entry.state != security::PermitState::Authorized)
    {
        return common::Result<security::SendToken>::Err(
            common::MakeError(common::ErrorCode::Conflict,
                              "permit is not authorized"));
    }
    if (m_Stop.IsStopped())
    {
        entry.state = security::PermitState::Revoked;
        --m_Active;
        return common::Result<security::SendToken>::Err(
            common::MakeError(common::ErrorCode::EmergencyStop,
                              "emergency stop is active"));
    }
    if (m_Revocation.IsRevoked(entry.principal_id)
        || m_Revocation.Version(entry.principal_id)
            != entry.permission_version)
    {
        entry.state = security::PermitState::Revoked;
        --m_Active;
        return common::Result<security::SendToken>::Err(
            common::MakeError(common::ErrorCode::PermissionRevoked,
                              "principal permission changed"));
    }

    entry.state = security::PermitState::Sending;
    ++m_Sending;
    security::SendToken token;
    token.permit_id = permit_id;
    token.generation = generation;
    return common::Result<security::SendToken>::Ok(token);
}

common::Result<void> ProcessDispatchCoordinator::Complete(
    domain::DispatchPermitId permit_id,
    security::PermitState terminal_state)
{
    if (!IsTerminal(terminal_state))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "completion needs a terminal state"));
    }

    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_Permits.find(permit_id);
    if (it == m_Permits.end())
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "unknown dispatch permit"));
    }
    Entry& entry = it->second;
    if (IsTerminal(entry.state))
    {
        // Completion is idempotent; a second report must not double-count.
        return common::Result<void>::Ok();
    }
    if (entry.state == security::PermitState::Sending)
    {
        --m_Sending;
    }
    if (entry.state == security::PermitState::Authorized
        || entry.state == security::PermitState::Sending)
    {
        --m_Active;
    }
    entry.state = terminal_state;
    return common::Result<void>::Ok();
}

void ProcessDispatchCoordinator::CloseAndRevoke()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Accepting = false;
    ++m_Generation;
    for (auto& entry : m_Permits)
    {
        if (entry.second.state == security::PermitState::Authorized)
        {
            entry.second.state = security::PermitState::Revoked;
            --m_Active;
        }
    }
}

common::Result<void> ProcessDispatchCoordinator::Reopen()
{
    if (m_Stop.IsStopped())
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::EmergencyStop,
                              "cannot reopen while stopped"));
    }
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Accepting)
    {
        m_Accepting = true;
        // Every permit from the closed generation is dead, even if it was
        // never explicitly revoked.
        ++m_Generation;
    }
    return common::Result<void>::Ok();
}

bool ProcessDispatchCoordinator::IsAccepting() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Accepting;
}

domain::DispatchGeneration ProcessDispatchCoordinator::Generation() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Generation;
}

security::PermitState ProcessDispatchCoordinator::State(
    domain::DispatchPermitId permit_id) const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_Permits.find(permit_id);
    if (it == m_Permits.end())
    {
        return security::PermitState::Revoked;
    }
    return it->second.state;
}

std::size_t ProcessDispatchCoordinator::ActivePermitCount() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Active;
}

std::size_t ProcessDispatchCoordinator::SendingCount() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Sending;
}

} // namespace klina::tools
