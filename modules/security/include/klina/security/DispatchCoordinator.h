#pragma once

#include <cstddef>
#include <cstdint>

#include "klina/common/Result.h"
#include "klina/domain/ids.h"

namespace klina::security
{

enum class PermitState
{
    Authorized = 0,
    Sending,
    Completed,
    Failed,
    UnknownOutcome,
    Revoked,
};

inline const char* PermitStateName(PermitState state)
{
    switch (state)
    {
    case PermitState::Authorized:
        return "authorized";
    case PermitState::Sending:
        return "sending";
    case PermitState::Completed:
        return "completed";
    case PermitState::Failed:
        return "failed";
    case PermitState::UnknownOutcome:
        return "unknown_outcome";
    case PermitState::Revoked:
        return "revoked";
    }
    return "unknown";
}

struct DispatchPermit
{
    domain::DispatchPermitId id;
    domain::DispatchGeneration generation = 0;
};

// Proof that the attempt passed TryBeginSend. Holding a SendToken means the
// permit was Authorized and the generation was current at the linearization
// point; it is not a promise that the device accepted the command.
struct SendToken
{
    domain::DispatchPermitId permit_id;
    domain::DispatchGeneration generation = 0;
};

// Single linearization point for "may this attempt write now?".
// AUTHORIZED -> SENDING happens exactly once, under the coordinator lock.
// Emergency stop and revocation close acceptance, bump the generation and
// revoke unsent permits; in-flight attempts may finish, but their result is
// reported as UnknownOutcome if completion races the barrier.
class IDispatchCoordinator
{
public:
    virtual ~IDispatchCoordinator() = default;

    virtual common::Result<DispatchPermit> Acquire(
        domain::AttemptId attempt_id,
        domain::PrincipalId principal_id,
        std::uint64_t permission_version) = 0;

    virtual common::Result<SendToken> TryBeginSend(
        domain::DispatchPermitId permit_id,
        domain::DispatchGeneration generation) = 0;

    virtual common::Result<void> Complete(
        domain::DispatchPermitId permit_id,
        PermitState terminal_state) = 0;

    // Stop barrier: close acceptance, invalidate every authorized permit and
    // bump the generation. Never performs network I/O under the lock.
    virtual void CloseAndRevoke() = 0;

    // Explicit recovery only. Refuses while stop is active.
    virtual common::Result<void> Reopen() = 0;

    // False after CloseAndRevoke until Reopen. Admission checks use this so a
    // closed barrier rejects before a command/audit row is created.
    virtual bool IsAccepting() const = 0;

    virtual domain::DispatchGeneration Generation() const = 0;
    virtual PermitState State(domain::DispatchPermitId permit_id) const = 0;
    virtual std::size_t ActivePermitCount() const = 0;
    virtual std::size_t SendingCount() const = 0;
};

} // namespace klina::security
