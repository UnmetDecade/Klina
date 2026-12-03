// Device control for the local console. Both listing and writing are thin:
// this class never talks HTTP and never bypasses ToolExecutor.

#include "klina/daemon/DeviceService.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/domain/ToolCall.h"
#include "klina/home/HomeAssistantAdapter.h"
#include "klina/home/HomeAssistantMapping.h"

namespace klina::daemon
{

namespace
{

protocol::IpcDeviceSummary Summarize(const home::Device& device,
                                     const std::optional<home::DeviceState>& state){
    protocol::IpcDeviceSummary summary;
    summary.device_id = device.id.Value();
    summary.name = device.name;
    summary.area = device.area;
    summary.external_id = device.external_id;
    for (const home::Capability capability : device.capabilities)
    {
        summary.capabilities.emplace_back(home::CapabilityName(capability));
    }
    summary.online = device.online;
    summary.available = device.available;
    summary.domain = device.domain;
    summary.device_class = device.device_class;
    summary.percentage_step = device.percentage_step;
    summary.speed_list = device.speed_list;
    summary.preset_modes = device.preset_modes;
    if (state.has_value())
    {
        summary.has_state = true;
        summary.power = state->power;
        summary.brightness = state->brightness;
        summary.locked = state->locked;
        summary.target_temperature = state->target_temperature;
        summary.available = state->available;
        summary.stale = state->stale;
        summary.observed_at = common::UnixMillis(state->observed_at);
    }
    return summary;
}

} // namespace

std::optional<domain::DeviceId> ResolveDeviceByText(
    const home::DeviceRegistry& registry, const std::string& text)
{
    if (text.empty())
    {
        return std::nullopt;
    }
    const std::vector<home::Device> devices = registry.All();
    for (const home::Device& device : devices)
    {
        if (!device.available
            || device.capabilities.count(home::Capability::Power) == 0)
        {
            continue;
        }
        if (!device.area.empty()
            && text.find(device.area) != std::string::npos)
        {
            return device.id;
        }
    }
    // A two-character fragment ("台灯", "主灯", "风扇") is enough to identify a
    // device in a spoken sentence like "打开卧室台灯".
    for (const home::Device& device : devices)
    {
        if (!device.available
            || device.capabilities.count(home::Capability::Power) == 0)
        {
            continue;
        }
        const std::string& name = device.name;
        for (std::size_t index = 0; index + 6 <= name.size(); ++index)
        {
            if (text.find(name.substr(index, 6)) != std::string::npos)
            {
                return device.id;
            }
        }
    }
    return std::nullopt;
}

DeviceService::DeviceService(home::DeviceRegistry& registry,
                             home::DeviceStateStore& states,
                             home::IHomeGateway& gateway,
                             domain::IToolInvoker& invoker,
                             domain::Principal principal,
                             home::HomeAssistantAdapter* ha_adapter)
    : m_Registry(registry)
    , m_States(states)
    , m_Gateway(gateway)
    , m_Invoker(invoker)
    , m_Principal(std::move(principal))
    , m_HaAdapter(ha_adapter)
{
}

common::Result<std::vector<protocol::IpcDeviceSummary>> DeviceService::List(
    bool refresh)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const std::int64_t now = common::UnixMillis(common::Now());
    // The console polls this list every 2.5 s. Without a periodic re-read the
    // page would only ever show the state captured at startup or by a console
    // write, so a change made directly in Home Assistant never appeared.
    // A one-second window keeps polling cheap while staying live; a strict
    // manual refresh still surfaces errors.
    const bool live = refresh
        || (m_HaAdapter != nullptr
            && (m_LastLiveListMs == 0 || now - m_LastLiveListMs >= 1000));
    if (live)
    {
        const common::Result<std::vector<home::Device>> discovered =
            m_Gateway.Discover();
        if (!discovered.ok())
        {
            if (refresh)
            {
                return common::Result<
                    std::vector<protocol::IpcDeviceSummary>>::Err(
                    discovered.GetError());
            }
            // Background refresh failed: serve the last known snapshot rather
            // than blanking the device page on a transient HA hiccup.
        }
        else
        {
            // The Home Assistant adapter already merges into the registry it
            // was built with; merging again is idempotent and lets other
            // gateways participate without knowing about the registry.
            for (const home::Device& device : discovered.Value())
            {
                m_Registry.Add(device);
            }
            m_LastLiveListMs = now;
        }
    }
    std::vector<home::Device> devices = m_Registry.All();
    std::sort(devices.begin(), devices.end(),
              [](const home::Device& left, const home::Device& right) {
                  if (left.area != right.area)
                  {
                      return left.area < right.area;
                  }
                  if (left.name != right.name)
                  {
                      return left.name < right.name;
                  }
                  return left.id.Value() < right.id.Value();
              });
    std::vector<protocol::IpcDeviceSummary> summaries;
    summaries.reserve(devices.size());
    for (const home::Device& device : devices)
    {
        // HA populates the state store; the simulator keeps its state inside
        // its gateway. Fall back to a live read so the console and the agent
        // see the same values in both compositions.
        std::optional<home::DeviceState> state = m_States.Get(device.id);
        if (!state.has_value())
        {
            const common::Result<home::DeviceState> live =
                m_Gateway.GetState(device.id);
            if (live.ok())
            {
                state = live.Value();
            }
        }
        summaries.push_back(Summarize(device, state));
    }
    return common::Result<std::vector<protocol::IpcDeviceSummary>>::Ok(
        std::move(summaries));
}

common::Result<std::vector<protocol::IpcHaEntitySummary>>
DeviceService::ListEntities(bool refresh)
{
    // Snapshot() always reads /api/states; the flag exists for symmetry with
    // the device list and to make the intent explicit at the call site.
    (void)refresh;
    // The adapter holds an HTTP client and is shared with the daemon's other
    // device paths; serialise snapshot reads with device listing.
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_HaAdapter == nullptr)
    {
        return common::Result<std::vector<protocol::IpcHaEntitySummary>>::Err(
            common::MakeError(
                common::ErrorCode::Unavailable,
                "Home Assistant is not configured for this daemon"));
    }
    const common::Result<std::vector<home::HomeAssistantEntity>> snapshot =
        m_HaAdapter->Snapshot();
    if (!snapshot.ok())
    {
        return common::Result<std::vector<protocol::IpcHaEntitySummary>>::Err(
            snapshot.GetError());
    }
    std::vector<protocol::IpcHaEntitySummary> entities;
    entities.reserve(snapshot.Value().size());
    for (const home::HomeAssistantEntity& entity : snapshot.Value())
    {
        protocol::IpcHaEntitySummary summary;
        summary.entity_id = entity.entity_id;
        summary.name = entity.name;
        summary.domain = entity.domain;
        summary.area = entity.area;
        summary.state = entity.state;
        summary.unit = entity.unit;
        summary.device_class = entity.device_class;
        summary.available = entity.available;
        summary.power = entity.power;
        summary.locked = entity.locked;
        summary.has_brightness = entity.supports_brightness;
        summary.brightness = entity.brightness;
        summary.percentage_step = entity.percentage_step;
        summary.speed_list = entity.speed_list;
        summary.preset_modes = entity.preset_modes;
        summary.supported_features = entity.supported_features;
        if (entity.domain == "light")
        {
            summary.capabilities.push_back("power");
            if (entity.supports_brightness)
            {
                summary.capabilities.push_back("brightness");
            }
            summary.controllable = true;
        }
        else if (entity.domain == "switch")
        {
            summary.capabilities.push_back("power");
            summary.controllable = true;
        }
        else if (entity.domain == "fan")
        {
            summary.capabilities.push_back("power");
            if (entity.supports_brightness)
            {
                summary.capabilities.push_back("brightness");
            }
            summary.controllable = true;
        }
        else if (entity.domain == "lock")
        {
            summary.capabilities.push_back("lock");
        }
        entities.push_back(std::move(summary));
    }
    std::sort(entities.begin(), entities.end(),
              [](const protocol::IpcHaEntitySummary& left,
                 const protocol::IpcHaEntitySummary& right) {
                  if (left.area != right.area)
                  {
                      return left.area < right.area;
                  }
                  if (left.domain != right.domain)
                  {
                      return left.domain < right.domain;
                  }
                  if (left.name != right.name)
                  {
                      return left.name < right.name;
                  }
                  return left.entity_id < right.entity_id;
              });
    return common::Result<std::vector<protocol::IpcHaEntitySummary>>::Ok(
        std::move(entities));
}

common::Result<domain::ToolCallReceipt> DeviceService::SetPower(    const std::string& device_id, bool on)
{
    return Run(on ? "home.turn_on" : "home.turn_off", device_id, nullptr,
               nullptr);
}

common::Result<domain::ToolCallReceipt> DeviceService::SetBrightness(
    const std::string& device_id, int percent)
{
    if (percent < 0 || percent > 100)
    {
        return common::Result<domain::ToolCallReceipt>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "brightness must be 0..100"));
    }
    return Run("home.set_brightness", device_id, "brightness",
               std::to_string(percent).c_str());
}

common::Result<domain::ToolCallReceipt> DeviceService::SetTemperature(
    const std::string& device_id, int celsius)
{
    if (celsius < 16 || celsius > 30)
    {
        return common::Result<domain::ToolCallReceipt>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "temperature must be 16..30"));
    }
    return Run("home.set_temperature", device_id, "temperature",
               std::to_string(celsius).c_str());
}

common::Result<domain::ToolCallReceipt> DeviceService::Run(
    const char* tool_id, const std::string& device_id, const char* extra_key,
    const char* extra_value)
{
    if (device_id.empty())
    {
        return common::Result<domain::ToolCallReceipt>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "device id is empty"));
    }
    const domain::DeviceId id(device_id);
    {
        // List() can merge a fresh discovery into the registry concurrently.
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Registry.Find(id).has_value())
        {
            return common::Result<domain::ToolCallReceipt>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "device is not registered: " + device_id));
        }
    }

    domain::TaskContext context;
    context.session_id = domain::SessionId(common::Uuid::Generate());
    context.task_id = domain::TaskId(common::Uuid::Generate());
    context.turn_id = domain::TurnId(common::Uuid::Generate());
    context.correlation_id =
        domain::CorrelationId(common::Uuid::Generate());

    domain::ToolCall call;
    call.tool_call_id = domain::ToolCallId(common::Uuid::Generate());
    call.idempotency_key = domain::IdempotencyKey(common::Uuid::Generate());
    call.submission_id = domain::SubmissionId(common::Uuid::Generate());
    call.task_id = context.task_id;
    call.turn_id = context.turn_id;
    call.session_id = context.session_id;
    call.correlation_id = context.correlation_id;
    call.tool_id = tool_id;
    call.arguments["device_id"] = device_id;
    if (extra_key != nullptr && extra_value != nullptr)
    {
        call.arguments[extra_key] = extra_value;
    }

    return m_Invoker.Submit(domain::ToolSubmitRequest{
        m_Principal, context, std::move(call)});
}

} // namespace klina::daemon
