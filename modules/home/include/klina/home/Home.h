#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/common/Time.h"
#include "klina/domain/Cancellation.h"
#include "klina/domain/ToolResult.h"
#include "klina/domain/ids.h"

namespace klina::home
{

enum class Capability
{
    Power = 0,
    Brightness,
    Lock,
    // Climate devices hold a set point. It is a separate capability from
    // brightness so a temperature can never be written through the light
    // percentage path.
    TargetTemperature,
};

inline const char* CapabilityName(Capability capability)
{
    switch (capability)
    {
    case Capability::Power:
        return "power";
    case Capability::Brightness:
        return "brightness";
    case Capability::Lock:
        return "lock";
    case Capability::TargetTemperature:
        return "target_temperature";
    }
    return "unknown";
}

struct Device
{
    domain::DeviceId id;
    std::string name;
    std::string area;
    std::set<Capability> capabilities;
    bool online = true;
    // Stable id in the backing system (Home Assistant entity_id). Empty for
    // devices that only exist locally.
    std::string external_id;
    bool available = true;
    std::uint64_t revision = 0;
    common::Timestamp last_changed{};
    // Display hints copied from the backing entity. They let the console show
    // HA-like cards (domain icon, fan steps) without a second registry lookup.
    // Empty/zero for devices that only exist locally.
    std::string domain;
    std::string device_class;
    double percentage_step = 0.0;
    std::vector<std::string> speed_list;
    std::vector<std::string> preset_modes;
};

struct DeviceState
{
    domain::DeviceId id;
    std::string name;
    bool online = false;
    bool power = false;
    int brightness = 0;
    bool locked = false;
    // Meaningful only for devices with Capability::TargetTemperature; 0 means
    // the device has no set point to report.
    int target_temperature = 0;
    // `stale` is derived from received_at by the state store;
    // it is carried here so callers can reason about the snapshot they hold.
    bool available = false;
    bool stale = false;
    std::uint64_t revision = 0;
    common::Timestamp observed_at{};
    common::Timestamp received_at{};
    std::string source;
};

// Result of a write. The handler maps these evidence fields directly onto
// ToolExecution, so a real gateway can never be mistaken for the simulator.
struct HomeWriteOutcome
{
    DeviceState state;
    common::Error error;
    bool succeeded = false;
    domain::FailureClass failure = domain::FailureClass::None;
    bool bytes_written = false;
    bool provably_unsent = false;
    std::string evidence_kind;

    bool ok() const { return succeeded; }
    const DeviceState& Value() const { return state; }
    const common::Error& GetError() const { return error; }
};

class IHomeGateway
{
public:
    virtual ~IHomeGateway() = default;

    virtual common::Result<std::vector<Device>> Discover() = 0;
    virtual common::Result<DeviceState> GetState(
        const domain::DeviceId& device_id) = 0;
    // The optional token never aborts a write that may already have been
    // sent: it stops read-back polling, and the outcome stays
    // UnknownOutcome if the effect cannot be verified.
    virtual HomeWriteOutcome SetPower(
        const domain::DeviceId& device_id, bool on,
        const domain::CancellationToken* cancellation = nullptr) = 0;
    virtual HomeWriteOutcome SetBrightness(
        const domain::DeviceId& device_id, int percent,
        const domain::CancellationToken* cancellation = nullptr) = 0;
    // Gateways that only speak power/brightness keep this rejection: it is
    // decided before any write leaves the process, so it is provably unsent.
    virtual HomeWriteOutcome SetTargetTemperature(const domain::DeviceId&, int)
    {
        HomeWriteOutcome outcome;
        outcome.succeeded = false;
        outcome.failure = domain::FailureClass::SchemaInvalid;
        outcome.error = common::MakeError(
            common::ErrorCode::InvalidArgument,
            "device does not support a target temperature");
        outcome.bytes_written = false;
        outcome.provably_unsent = true;
        outcome.evidence_kind = "gateway_rejected_before_write";
        return outcome;
    }
};

class DeviceRegistry
{
public:
    void Add(Device device)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto existing = m_ById.find(device.id);
        if (existing != m_ById.end() && !existing->second.external_id.empty()
            && existing->second.external_id != device.external_id)
        {
            m_ByExternal.erase(existing->second.external_id);
        }
        if (!device.external_id.empty())
        {
            m_ByExternal[device.external_id] = device.id;
        }
        m_ById[device.id] = std::move(device);
    }

    std::optional<Device> FindByExternalId(
        const std::string& external_id) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto mapping = m_ByExternal.find(external_id);
        if (mapping == m_ByExternal.end())
        {
            return std::nullopt;
        }
        const auto device = m_ById.find(mapping->second);
        return device == m_ById.end() ? std::nullopt
                                      : std::optional<Device>(device->second);
    }

    std::optional<Device> Find(const domain::DeviceId& id) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_ById.find(id);
        if (it == m_ById.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    std::vector<Device> All() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        std::vector<Device> devices;
        devices.reserve(m_ById.size());
        for (const auto& entry : m_ById)
        {
            devices.push_back(entry.second);
        }
        return devices;
    }

private:
    mutable std::mutex m_Mutex;
    std::map<domain::DeviceId, Device> m_ById;
    std::map<std::string, domain::DeviceId> m_ByExternal;
};

class DeviceStateStore
{
public:
    // Applies a snapshot. A snapshot with a lower revision than the stored one
    // is ignored, so an out-of-order event cannot roll the state back.
    bool Update(DeviceState state)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto existing = m_States.find(state.id);
        if (existing != m_States.end())
        {
            if (state.revision != 0
                && existing->second.revision != 0
                && state.revision < existing->second.revision)
            {
                return false;
            }
            if (state.revision == 0)
            {
                state.revision = existing->second.revision + 1;
            }
        }
        else if (state.revision == 0)
        {
            state.revision = 1;
        }
        if (common::UnixMillis(state.received_at) == 0)
        {
            state.received_at = common::Now();
        }
        state.stale = false;
        m_States[state.id] = std::move(state);
        return true;
    }

    std::optional<DeviceState> Get(const domain::DeviceId& id) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_States.find(id);
        if (it == m_States.end())
        {
            return std::nullopt;
        }
        return it->second;
    }

    // Marks a snapshot stale without discarding it; callers can still show the
    // last known value while refusing to plan from it.
    void MarkStale(const domain::DeviceId& id)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_States.find(id);
        if (it != m_States.end())
        {
            it->second.stale = true;
        }
    }

    bool IsFresh(const domain::DeviceId& id,
                 std::chrono::milliseconds max_age) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_States.find(id);
        if (it == m_States.end() || it->second.stale)
        {
            return false;
        }
        const std::int64_t age =
            common::UnixMillis(common::Now())
            - common::UnixMillis(it->second.received_at);
        return age >= 0 && age <= max_age.count();
    }

private:
    mutable std::mutex m_Mutex;
    std::map<domain::DeviceId, DeviceState> m_States;
};

} // namespace klina::home
