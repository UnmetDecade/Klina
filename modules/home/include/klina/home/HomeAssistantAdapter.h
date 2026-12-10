#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "klina/home/Home.h"
#include "klina/home/HomeAssistantClient.h"
#include "klina/home/HomeAssistantMapping.h"

namespace klina::home
{

// Home Assistant gateway. Reads are used for discovery and write
// verification; writes go through /api/services and are only reachable when
// the executor has already admitted the command and the real-device write
// gate is open. This class itself grants nothing.
//
// Evidence rules:
//  * a credential/URL failure or a pre-connect transport failure is
//    provably unsent;
//  * a request that left the process is never reported as unsent, even when
//    the response was an error;
//  * a 4xx is treated as "the action was not executed", a 5xx or transport
//    failure after sending as UnknownOutcome;
//  * a 2xx is confirmed only after a verification read shows the requested
//    state.

// A fan/light reports a quantized value (for example 66% for an 80% request).
// Accept exactly one device step of error, and never "any powered value"; when
// the step is unknown only an exact match succeeds. Exposed for tests so the
// tolerance is verifiable without an HTTP server.
bool PercentageWithinOneStep(int requested, int reported, double step);

class HomeAssistantAdapter final : public IHomeGateway
{
public:
    // resolve_areas enables the read-only /api/template area lookup. It is off
    // by default so offline compositions never issue an extra request; the
    // daemon turns it on.
    HomeAssistantAdapter(HomeAssistantClient& client, DeviceRegistry& registry,
                         DeviceStateStore& states,
                         bool resolve_areas = false);

    common::Result<std::vector<Device>> Discover() override;
    // Read-only snapshot of every entity, including domains Klina has no tools
    // for. Used by the console's Home Assistant view; never used for writes.
    common::Result<std::vector<HomeAssistantEntity>> Snapshot();
    common::Result<DeviceState> GetState(
        const domain::DeviceId& device_id) override;
    HomeWriteOutcome SetPower(
        const domain::DeviceId& device_id, bool on,
        const domain::CancellationToken* cancellation = nullptr) override;
    HomeWriteOutcome SetBrightness(
        const domain::DeviceId& device_id, int percent,
        const domain::CancellationToken* cancellation = nullptr) override;

private:
    HomeWriteOutcome Write(const domain::DeviceId& device_id,
                           const char* service, int brightness_percent,
                           bool has_brightness,
                           const domain::CancellationToken* cancellation);
    HomeWriteOutcome VerifyPower(const Device& device, bool on,
                                 const domain::CancellationToken* cancellation);
    HomeWriteOutcome VerifyBrightness(
        const Device& device, int percent,
        const domain::CancellationToken* cancellation);
    HomeWriteOutcome Failure(common::Error error, domain::FailureClass failure,
                             bool bytes_written, bool provably_unsent,
                             std::string evidence) const;
    common::Result<DeviceState> ReadState(const Device& device);
    // Fills entity.area from HA's area registry (entity -> area name). A
    // failure is non-fatal: attributes are kept and the lookup is retried
    // after the cache window.
    void ApplyAreas(std::vector<HomeAssistantEntity>& entities);
    void EnsureAreas();

    HomeAssistantClient& m_Client;
    DeviceRegistry& m_Registry;
    DeviceStateStore& m_States;
    bool m_ResolveAreas = false;
    std::mutex m_AreaMutex;
    std::map<std::string, std::string> m_Areas;
    std::int64_t m_AreasFetchedAtMs = 0;
};

} // namespace klina::home
