#pragma once

#include <map>
#include <mutex>

#include "klina/home/Home.h"

namespace klina::home
{

// Simulator-only gateway. It never touches a network; every write is a local
// state change. Simulator-only profiles are the only place where tool writes
// are enabled by default.
class SimulatorAdapter final : public IHomeGateway
{
public:
    // Stable development ids. They are not Home Assistant entity ids.
    static constexpr const char* kLivingRoomLight = "sim.living_room_light";
    static constexpr const char* kBedroomLamp = "sim.bedroom_lamp";
    static constexpr const char* kLivingRoomAc = "sim.living_room_ac";
    static constexpr const char* kLivingRoomHumidifier =
        "sim.living_room_humidifier";
    static constexpr const char* kLivingRoomCurtain =
        "sim.living_room_curtain";

    SimulatorAdapter();

    common::Result<std::vector<Device>> Discover() override;
    common::Result<DeviceState> GetState(
        const domain::DeviceId& device_id) override;
    HomeWriteOutcome SetPower(
        const domain::DeviceId& device_id, bool on,
        const domain::CancellationToken* cancellation = nullptr) override;
    HomeWriteOutcome SetBrightness(
        const domain::DeviceId& device_id, int percent,
        const domain::CancellationToken* cancellation = nullptr) override;
    HomeWriteOutcome SetTargetTemperature(
        const domain::DeviceId& device_id, int celsius) override;

    // Simulator diagnostics, used by the composition root.
    DeviceState Snapshot(const domain::DeviceId& device_id) const;
    common::Result<void> SetOnline(const domain::DeviceId& device_id,
                                   bool online);

private:
    common::Result<DeviceState> Require(
        const domain::DeviceId& device_id) const;

    mutable std::mutex m_Mutex;
    std::map<domain::DeviceId, Device> m_Devices;
    std::map<domain::DeviceId, DeviceState> m_States;
};

} // namespace klina::home
