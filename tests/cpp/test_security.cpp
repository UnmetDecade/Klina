#include "doctest.h"

#include <cstddef>
#include <cstdint>

#include "klina/security/DispatchCoordinator.h"
#include "klina/security/EmergencyStop.h"

using klina::common::Result;
using klina::domain::AttemptId;
using klina::domain::DispatchGeneration;
using klina::domain::DispatchPermitId;
using klina::domain::PrincipalId;
using klina::security::DispatchPermit;
using klina::security::EmergencyStopController;
using klina::security::IDispatchCoordinator;
using klina::security::PermitState;
using klina::security::SendToken;

namespace
{

class FakeCoordinator final : public IDispatchCoordinator
{
public:
    Result<DispatchPermit> Acquire(AttemptId, PrincipalId,
                                   std::uint64_t) override
    {
        return Result<DispatchPermit>::Err(
            klina::common::MakeError(klina::common::ErrorCode::Unavailable,
                                     "fake"));
    }

    Result<SendToken> TryBeginSend(DispatchPermitId,
                                   DispatchGeneration) override
    {
        return Result<SendToken>::Err(
            klina::common::MakeError(klina::common::ErrorCode::Unavailable,
                                     "fake"));
    }

    Result<void> Complete(DispatchPermitId, PermitState) override
    {
        return Result<void>::Ok();
    }

    void CloseAndRevoke() override
    {
        ++close_count;
        accepting = false;
        ++generation;
    }

    Result<void> Reopen() override
    {
        accepting = true;
        return Result<void>::Ok();
    }

    bool IsAccepting() const override { return accepting; }
    DispatchGeneration Generation() const override { return generation; }
    PermitState State(DispatchPermitId) const override
    {
        return PermitState::Authorized;
    }
    std::size_t ActivePermitCount() const override { return 0; }
    std::size_t SendingCount() const override { return 0; }

    int close_count = 0;
    bool accepting = true;
    DispatchGeneration generation = 0;
};

} // namespace

TEST_CASE("Emergency stop closes the dispatch barrier exactly once")
{
    FakeCoordinator coordinator;
    EmergencyStopController stop;
    stop.Attach(&coordinator);

    CHECK_FALSE(stop.IsStopped());
    CHECK(stop.Generation() == 0);
    CHECK(coordinator.IsAccepting());

    stop.Stop();
    CHECK(stop.IsStopped());
    CHECK(stop.Generation() == 1);
    CHECK(coordinator.close_count == 1);
    CHECK_FALSE(coordinator.IsAccepting());

    // Stop is idempotent: a second call must not rebump the generation or
    // close an already closed barrier.
    stop.Stop();
    CHECK(stop.Generation() == 1);
    CHECK(coordinator.close_count == 1);

    stop.Detach(&coordinator);
}

TEST_CASE("Resume clears the stop flag but never reopens dispatch implicitly")
{
    FakeCoordinator coordinator;
    EmergencyStopController stop;
    stop.Attach(&coordinator);

    stop.Stop();
    stop.Resume();

    CHECK_FALSE(stop.IsStopped());
    CHECK(stop.Generation() == 2);
    // Recovery remains an explicit coordinator operation.
    CHECK_FALSE(coordinator.IsAccepting());
    CHECK(coordinator.close_count == 1);

    stop.Detach(&coordinator);
}
