#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/Principal.h"
#include "klina/domain/ToolInvoker.h"
#include "klina/home/Home.h"
#include "klina/protocol/IpcProtocol.h"

namespace klina::home
{
class HomeAssistantAdapter;
}

namespace klina::daemon
{

// Maps a spoken/typed command to a discovered device. It looks for an area
// name ("客厅") first, then any two-character fragment of a device name
// ("台灯", "主灯"). Only devices with a power capability are candidates, so a
// sensor named "客厅温度" can never absorb a light command.
std::optional<domain::DeviceId> ResolveDeviceByText(
    const home::DeviceRegistry& registry, const std::string& text);

// Authenticated device control for the local console. It holds no transport
// and makes no policy decision of its own: every write becomes a normal tool
// call through domain::IToolInvoker (ToolExecutor), so the fixed order —
// Policy -> PREPARED audit -> dispatch permit -> handler -> RESULT audit —
// still applies. Listing is read-only.
class DeviceService
{
public:
    DeviceService(home::DeviceRegistry& registry,
                  home::DeviceStateStore& states, home::IHomeGateway& gateway,
                  domain::IToolInvoker& invoker, domain::Principal principal,
                  home::HomeAssistantAdapter* ha_adapter = nullptr);

    // refresh=true asks the gateway to rediscover (Home Assistant /api/states)
    // and merges the result into the registry before listing. With a real HA
    // adapter, List also re-reads states when the last read is older than a
    // short window, so a change made in Home Assistant reaches the console
    // without a manual refresh. A failed background read keeps the last known
    // state instead of failing the list.
    common::Result<std::vector<protocol::IpcDeviceSummary>> List(bool refresh);

    // Read-only snapshot of every HA entity, for the console's Home Assistant
    // view. Unavailable when the daemon was not composed with HA.
    common::Result<std::vector<protocol::IpcHaEntitySummary>> ListEntities(
        bool refresh);

    common::Result<domain::ToolCallReceipt> SetPower(
        const std::string& device_id, bool on);
    common::Result<domain::ToolCallReceipt> SetBrightness(
        const std::string& device_id, int percent);
    common::Result<domain::ToolCallReceipt> SetTemperature(
        const std::string& device_id, int celsius);

private:
    common::Result<domain::ToolCallReceipt> Run(
        const char* tool_id, const std::string& device_id,
        const char* extra_key, const char* extra_value);

    // The main IPC server and the device-only server share this service.
    // Writes are already serialized by ToolExecutor; this lock also keeps
    // registry refreshes and read snapshots from racing each other.
    std::mutex m_Mutex;
    home::DeviceRegistry& m_Registry;
    home::DeviceStateStore& m_States;
    home::IHomeGateway& m_Gateway;
    domain::IToolInvoker& m_Invoker;
    domain::Principal m_Principal;
    home::HomeAssistantAdapter* m_HaAdapter;
    std::int64_t m_LastLiveListMs = 0;
};

} // namespace klina::daemon
