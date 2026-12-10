#include "klina/home/SimulatorAdapter.h"

#include <utility>

namespace klina::home
{

namespace
{

bool Has(const Device& device, Capability capability)
{
    return device.capabilities.count(capability) != 0;
}

domain::FailureClass ClassOf(const common::Error& error)
{
    switch (error.code)
    {
    case common::ErrorCode::Unavailable:
        return domain::FailureClass::ConnectionFailed;
    case common::ErrorCode::InvalidArgument:
        return domain::FailureClass::SchemaInvalid;
    case common::ErrorCode::NotFound:
    default:
        return domain::FailureClass::DeviceRejected;
    }
}

HomeWriteOutcome Rejected(common::Error error)
{
    HomeWriteOutcome outcome;
    outcome.succeeded = false;
    outcome.failure = ClassOf(error);
    outcome.error = std::move(error);
    outcome.bytes_written = false;
    // The simulator validates and applies under one lock, so a rejection
    // proves no state change happened.
    outcome.provably_unsent = true;
    outcome.evidence_kind = "simulator_gateway_rejected_before_write";
    return outcome;
}

HomeWriteOutcome Applied(DeviceState state)
{
    HomeWriteOutcome outcome;
    outcome.succeeded = true;
    outcome.state = std::move(state);
    outcome.failure = domain::FailureClass::None;
    outcome.bytes_written = true;
    outcome.provably_unsent = false;
    outcome.evidence_kind = "simulator_state_applied";
    return outcome;
}

} // namespace

SimulatorAdapter::SimulatorAdapter()
{
    Device living_room;
    living_room.id = domain::DeviceId(kLivingRoomLight);
    living_room.name = "客厅灯";
    living_room.area = "客厅";
    living_room.capabilities = {Capability::Power, Capability::Brightness};
    living_room.online = true;
    m_Devices[living_room.id] = living_room;

    Device bedroom;
    bedroom.id = domain::DeviceId(kBedroomLamp);
    bedroom.name = "卧室台灯";
    bedroom.area = "卧室";
    bedroom.capabilities = {Capability::Power, Capability::Brightness};
    bedroom.online = true;
    m_Devices[bedroom.id] = bedroom;

    Device ac;
    ac.id = domain::DeviceId(kLivingRoomAc);
    ac.name = "客厅空调";
    ac.area = "客厅";
    ac.capabilities = {Capability::Power, Capability::TargetTemperature};
    ac.online = true;
    ac.domain = "climate";
    m_Devices[ac.id] = ac;

    Device humidifier;
    humidifier.id = domain::DeviceId(kLivingRoomHumidifier);
    humidifier.name = "客厅加湿器";
    humidifier.area = "客厅";
    humidifier.capabilities = {Capability::Power};
    humidifier.online = true;
    humidifier.domain = "humidifier";
    m_Devices[humidifier.id] = humidifier;

    Device curtain;
    curtain.id = domain::DeviceId(kLivingRoomCurtain);
    curtain.name = "客厅窗帘";
    curtain.area = "客厅";
    // Covers are driven through power in this build: on means open.
    curtain.capabilities = {Capability::Power};
    curtain.online = true;
    curtain.domain = "cover";
    m_Devices[curtain.id] = curtain;

    for (const auto& entry : m_Devices)
    {
        DeviceState state;
        state.id = entry.first;
        state.name = entry.second.name;
        state.online = entry.second.online;
        state.power = false;
        state.brightness = 70;
        // Only climate devices carry a set point; a lamp reporting 26 would
        // imply a capability it does not have.
        state.target_temperature =
            Has(entry.second, Capability::TargetTemperature) ? 26 : 0;
        state.available = true;
        state.revision = 1;
        state.source = "simulator";
        state.observed_at = common::Now();
        state.received_at = state.observed_at;
        m_States[entry.first] = state;
    }
    // The curtain starts open so "拉上窗帘" is a visible state change.
    m_States[curtain.id].power = true;
}

common::Result<std::vector<Device>> SimulatorAdapter::Discover()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    std::vector<Device> devices;
    devices.reserve(m_Devices.size());
    for (const auto& entry : m_Devices)
    {
        devices.push_back(entry.second);
    }
    return common::Result<std::vector<Device>>::Ok(std::move(devices));
}

common::Result<DeviceState> SimulatorAdapter::Require(
    const domain::DeviceId& device_id) const
{
    const auto it = m_States.find(device_id);
    if (it == m_States.end())
    {
        return common::Result<DeviceState>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "unknown simulator device"));
    }
    if (!it->second.online)
    {
        return common::Result<DeviceState>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "simulator device is offline"));
    }
    return common::Result<DeviceState>::Ok(it->second);
}

common::Result<DeviceState> SimulatorAdapter::GetState(
    const domain::DeviceId& device_id)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return Require(device_id);
}

HomeWriteOutcome SimulatorAdapter::SetPower(
    const domain::DeviceId& device_id, bool on,
    const domain::CancellationToken*)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const common::Result<DeviceState> current = Require(device_id);
    if (!current.ok())
    {
        return Rejected(current.GetError());
    }
    const auto device = m_Devices.find(device_id);
    if (device == m_Devices.end() || !Has(device->second, Capability::Power))
    {
        return Rejected(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "device does not support power"));
    }
    DeviceState& state = m_States[device_id];
    state.power = on;
    state.source = "simulator";
    state.available = true;
    state.observed_at = common::Now();
    state.received_at = state.observed_at;
    state.revision += 1;
    return Applied(state);
}

HomeWriteOutcome SimulatorAdapter::SetBrightness(
    const domain::DeviceId& device_id, int percent,
    const domain::CancellationToken*)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (percent < 0 || percent > 100)
    {
        return Rejected(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "brightness must be within 0..100"));
    }
    const common::Result<DeviceState> current = Require(device_id);
    if (!current.ok())
    {
        return Rejected(current.GetError());
    }
    const auto device = m_Devices.find(device_id);
    if (device == m_Devices.end()
        || !Has(device->second, Capability::Brightness))
    {
        return Rejected(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "device does not support brightness"));
    }
    DeviceState& state = m_States[device_id];
    state.brightness = percent;
    state.source = "simulator";
    state.available = true;
    state.observed_at = common::Now();
    state.received_at = state.observed_at;
    state.revision += 1;
    return Applied(state);
}

HomeWriteOutcome SimulatorAdapter::SetTargetTemperature(
    const domain::DeviceId& device_id, int celsius)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (celsius < 16 || celsius > 30)
    {
        return Rejected(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "target temperature must be within 16..30"));
    }
    const common::Result<DeviceState> current = Require(device_id);
    if (!current.ok())
    {
        return Rejected(current.GetError());
    }
    const auto device = m_Devices.find(device_id);
    if (device == m_Devices.end()
        || !Has(device->second, Capability::TargetTemperature))
    {
        return Rejected(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "device does not support a target temperature"));
    }
    DeviceState& state = m_States[device_id];
    state.target_temperature = celsius;
    state.source = "simulator";
    state.available = true;
    state.observed_at = common::Now();
    state.received_at = state.observed_at;
    state.revision += 1;
    return Applied(state);
}

DeviceState SimulatorAdapter::Snapshot(const domain::DeviceId& device_id) const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_States.find(device_id);
    if (it == m_States.end())
    {
        return DeviceState{};
    }
    return it->second;
}

common::Result<void> SimulatorAdapter::SetOnline(
    const domain::DeviceId& device_id, bool online)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto device = m_Devices.find(device_id);
    if (device == m_Devices.end())
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "unknown simulator device"));
    }
    device->second.online = online;
    m_States[device_id].online = online;
    return common::Result<void>::Ok();
}

} // namespace klina::home
