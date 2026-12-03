#include "klina/home/HomeAssistantAdapter.h"

#include <cstddef>
#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "klina/home/HomeAssistantMapping.h"

namespace klina::home
{

namespace
{

std::string EntityDomain(const Device& device)
{
    const std::string& id = device.external_id.empty() ? device.id.Value()
                                                       : device.external_id;
    const std::size_t dot = id.find('.');
    return dot == std::string::npos ? std::string() : id.substr(0, dot);
}

std::string EntityId(const Device& device)
{
    return device.external_id.empty() ? device.id.Value() : device.external_id;
}

std::string StatusText(int status_code)
{
    return "HTTP " + std::to_string(status_code);
}

bool IsActionRejection(int status_code)
{
    return status_code == 400 || status_code == 401 || status_code == 403
        || status_code == 404 || status_code == 409 || status_code == 422;
}

common::ErrorCode RejectionCode(int status_code)
{
    if (status_code == 401 || status_code == 403)
    {
        return common::ErrorCode::PermissionDenied;
    }
    if (status_code == 404)
    {
        return common::ErrorCode::NotFound;
    }
    return common::ErrorCode::InvalidArgument;
}

// Home Assistant does not expose the area registry over REST; templates are
// the read-only interface. One request returns entity -> area for every
// entity, so the console can group devices by area like HA itself does.
constexpr std::int64_t kAreaCacheMs = 60 * 1000;
const char* kAreaTemplate =
    "{% for s in states %}{{ s.entity_id }}|{{ area_id(s.entity_id) or '' }}|"
    "{{ area_name(s.entity_id) or '' }}\n{% endfor %}";

void TrimAreaField(std::string& value)
{
    while (!value.empty()
           && (value.back() == '\r' || value.back() == ' '))
    {
        value.pop_back();
    }
    std::size_t start = 0;
    while (start < value.size() && value[start] == ' ')
    {
        ++start;
    }
    if (start != 0)
    {
        value.erase(0, start);
    }
}

std::map<std::string, std::string> ParseAreaLines(const std::string& text)
{
    std::map<std::string, std::string> areas;
    std::size_t start = 0;
    while (start < text.size())
    {
        const std::size_t end = text.find('\n', start);
        std::string line = text.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? text.size() : end + 1;
        const std::size_t first = line.find('|');
        if (first == std::string::npos)
        {
            continue;
        }
        const std::size_t second = line.find('|', first + 1);
        if (second == std::string::npos)
        {
            continue;
        }
        std::string entity_id = line.substr(0, first);
        std::string area_id = line.substr(first + 1, second - first - 1);
        std::string area_name = line.substr(second + 1);
        TrimAreaField(entity_id);
        TrimAreaField(area_id);
        TrimAreaField(area_name);
        if (entity_id.empty())
        {
            continue;
        }
        // Prefer the human-facing name, fall back to the id when an area has
        // no name.
        const std::string& area = area_name.empty() ? area_id : area_name;
        if (!area.empty())
        {
            areas[entity_id] = area;
        }
    }
    return areas;
}

} // namespace

HomeAssistantAdapter::HomeAssistantAdapter(HomeAssistantClient& client,
                                           DeviceRegistry& registry,
                                           DeviceStateStore& states,
                                           bool resolve_areas)
    : m_Client(client)
    , m_Registry(registry)
    , m_States(states)
    , m_ResolveAreas(resolve_areas)
{
}

HomeWriteOutcome HomeAssistantAdapter::Failure(
    common::Error error, domain::FailureClass failure, bool bytes_written,
    bool provably_unsent, std::string evidence) const
{
    HomeWriteOutcome outcome;
    outcome.succeeded = false;
    outcome.error = std::move(error);
    outcome.failure = failure;
    outcome.bytes_written = bytes_written;
    outcome.provably_unsent = provably_unsent && !bytes_written;
    outcome.evidence_kind = std::move(evidence);
    return outcome;
}

common::Result<std::vector<Device>> HomeAssistantAdapter::Discover()
{
    const common::Result<HttpResponse> response = m_Client.GetStates();
    if (!response.ok())
    {
        return common::Result<std::vector<Device>>::Err(response.GetError());
    }
    if (!HomeAssistantClient::IsSuccess(response.Value()))
    {
        return common::Result<std::vector<Device>>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "Home Assistant states request failed with "
                + StatusText(response.Value().status_code)));
    }

    common::JsonValue document;
    common::Error parse_error;
    if (!common::JsonValue::TryParse(response.Value().body, document,
                                    &parse_error))
    {
        return common::Result<std::vector<Device>>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "Home Assistant states response is not valid JSON"));
    }
    if (!document.IsArray())
    {
        return common::Result<std::vector<Device>>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "Home Assistant states response is not an array"));
    }

    std::vector<HomeAssistantEntity> entities;
    for (const common::JsonValue& item : document.Items())
    {
        std::optional<HomeAssistantEntity> entity =
            ParseHomeAssistantEntity(item);
        if (!entity.has_value()
            || !IsSupportedHomeAssistantDomain(entity->domain))
        {
            // Unsupported entities (sensors, switches, ...) are ignored. A
            // malformed entity is skipped rather than failing the whole
            // discovery; one bad entity must not hide the others.
            continue;
        }
        entities.push_back(std::move(*entity));
    }
    // Areas come from the registry, not from /api/states attributes. Applying
    // them before ToDevice keeps the agent's area-based device resolution and
    // the console's area grouping in sync with HA.
    ApplyAreas(entities);

    std::vector<Device> devices;
    devices.reserve(entities.size());
    for (const HomeAssistantEntity& entity : entities)
    {
        Device device = ToDevice(entity);
        m_Registry.Add(device);
        m_States.Update(ToDeviceState(entity));
        devices.push_back(std::move(device));
    }
    return common::Result<std::vector<Device>>::Ok(std::move(devices));
}

common::Result<std::vector<HomeAssistantEntity>>
HomeAssistantAdapter::Snapshot()
{
    const common::Result<HttpResponse> response = m_Client.GetStates();
    if (!response.ok())
    {
        return common::Result<std::vector<HomeAssistantEntity>>::Err(
            response.GetError());
    }
    if (!HomeAssistantClient::IsSuccess(response.Value()))
    {
        return common::Result<std::vector<HomeAssistantEntity>>::Err(
            common::MakeError(
                common::ErrorCode::Unavailable,
                "Home Assistant states request failed with "
                    + StatusText(response.Value().status_code)));
    }
    common::JsonValue document;
    if (!common::JsonValue::TryParse(response.Value().body, document)
        || !document.IsArray())
    {
        return common::Result<std::vector<HomeAssistantEntity>>::Err(
            common::MakeError(
                common::ErrorCode::InvalidArgument,
                "Home Assistant states response is not a JSON array"));
    }
    std::vector<HomeAssistantEntity> entities;
    entities.reserve(document.Items().size());
    for (const common::JsonValue& item : document.Items())
    {
        std::optional<HomeAssistantEntity> entity =
            ParseHomeAssistantEntity(item);
        if (entity.has_value())
        {
            entities.push_back(std::move(*entity));
        }
    }
    ApplyAreas(entities);
    return common::Result<std::vector<HomeAssistantEntity>>::Ok(
        std::move(entities));
}

void HomeAssistantAdapter::ApplyAreas(
    std::vector<HomeAssistantEntity>& entities)
{
    if (!m_ResolveAreas || entities.empty())
    {
        return;
    }
    EnsureAreas();
    std::lock_guard<std::mutex> lock(m_AreaMutex);
    if (m_Areas.empty())
    {
        return;
    }
    for (HomeAssistantEntity& entity : entities)
    {
        const auto it = m_Areas.find(entity.entity_id);
        if (it != m_Areas.end() && !it->second.empty())
        {
            // A registry name is more useful than the area_id some custom
            // integrations copy into attributes.
            entity.area = it->second;
        }
    }
}

void HomeAssistantAdapter::EnsureAreas()
{
    if (!m_ResolveAreas)
    {
        return;
    }
    const std::int64_t now = common::UnixMillis(common::Now());
    {
        std::lock_guard<std::mutex> lock(m_AreaMutex);
        if (m_AreasFetchedAtMs != 0 && now - m_AreasFetchedAtMs < kAreaCacheMs)
        {
            return;
        }
    }

    const common::Result<HttpResponse> response =
        m_Client.RenderTemplate(kAreaTemplate);
    std::map<std::string, std::string> areas;
    if (response.ok() && HomeAssistantClient::IsSuccess(response.Value()))
    {
        areas = ParseAreaLines(response.Value().body);
    }

    std::lock_guard<std::mutex> lock(m_AreaMutex);
    // Stamp even a failed lookup so an unreachable HA is retried once per
    // window instead of on every 2.5 s console refresh.
    m_AreasFetchedAtMs = now;
    if (!areas.empty())
    {
        m_Areas = std::move(areas);
    }
}

common::Result<DeviceState> HomeAssistantAdapter::ReadState(
    const Device& device)
{
    const common::Result<HttpResponse> response =
        m_Client.GetState(EntityId(device));
    if (!response.ok())
    {
        return common::Result<DeviceState>::Err(response.GetError());
    }
    if (!HomeAssistantClient::IsSuccess(response.Value()))
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "Home Assistant state read failed with "
                + StatusText(response.Value().status_code)));
    }

    common::JsonValue document;
    common::Error parse_error;
    if (!common::JsonValue::TryParse(response.Value().body, document,
                                    &parse_error))
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "Home Assistant state response is not valid JSON"));
    }
    const std::optional<HomeAssistantEntity> entity =
        ParseHomeAssistantEntity(document, &parse_error);
    if (!entity.has_value())
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            parse_error.message.empty() ? "Home Assistant entity is malformed"
                                        : parse_error.message));
    }
    DeviceState state = ToDeviceState(*entity);
    m_States.Update(state);
    return common::Result<DeviceState>::Ok(std::move(state));
}

common::Result<DeviceState> HomeAssistantAdapter::GetState(
    const domain::DeviceId& device_id)
{
    const std::optional<Device> device = m_Registry.Find(device_id);
    if (!device.has_value())
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::NotFound, "unknown home device"));
    }
    return ReadState(*device);
}

HomeWriteOutcome HomeAssistantAdapter::Write(
    const domain::DeviceId& device_id, const char* service,
    int brightness_percent, bool has_brightness)
{
    const std::optional<Device> device = m_Registry.Find(device_id);
    if (!device.has_value())
    {
        return Failure(common::MakeError(common::ErrorCode::NotFound,
                                         "unknown home device"),
                       domain::FailureClass::DeviceRejected, false, true,
                       "ha_unknown_device");
    }
    if (device->external_id.empty())
    {
        return Failure(common::MakeError(
                           common::ErrorCode::InvalidArgument,
                           "device has no Home Assistant entity id"),
                       domain::FailureClass::DeviceRejected, false, true,
                       "ha_missing_external_id");
    }
    const std::string domain = EntityDomain(*device);
    if (has_brightness && domain != "light" && domain != "fan")
    {
        return Failure(common::MakeError(common::ErrorCode::InvalidArgument,
                                         "device does not support brightness"),
                       domain::FailureClass::DeviceRejected, false, true,
                       "ha_capability_unsupported");
    }

    common::JsonValue::Object fields{
        {"entity_id", common::JsonValue(EntityId(*device))}};
    std::string actual_service = service;
    if (has_brightness)
    {
        if (domain == "fan")
        {
            actual_service = "set_percentage";
            fields.emplace("percentage",
                           common::JsonValue(brightness_percent));
        }
        else
        {
            fields.emplace("brightness",
                           common::JsonValue(PercentToBrightness(
                               brightness_percent)));
        }
    }

    const common::Result<HttpResponse> response =
        m_Client.CallService(domain, actual_service, common::JsonValue(fields));
    if (!response.ok())
    {
        // IHttpClient::Err is reserved for a local failure before any byte was
        // sent, so this is safe retry evidence.
        return Failure(response.GetError(),
                       domain::FailureClass::ConnectionFailed, false, true,
                       "ha_local_failure_before_send");
    }

    const HttpResponse& http = response.Value();
    if (!http.transport_ok)
    {
        if (!http.request_sent)
        {
            return Failure(common::MakeError(
                               common::ErrorCode::Unavailable,
                               "Home Assistant request was not sent"),
                           domain::FailureClass::ConnectionFailed, false,
                           true, "ha_transport_before_send");
        }
        return Failure(common::MakeError(
                           common::ErrorCode::Unavailable,
                           "Home Assistant transport failed after the request "
                           "was sent"),
                       domain::FailureClass::TransportUnknown, true, false,
                       "ha_transport_after_send");
    }

    if (IsActionRejection(http.status_code))
    {
        return Failure(common::MakeError(
                           RejectionCode(http.status_code),
                           "Home Assistant rejected the service call with "
                               + StatusText(http.status_code)),
                       domain::FailureClass::DeviceRejected, false, true,
                       "ha_rejected_request_before_action");
    }
    if (!HomeAssistantClient::IsSuccess(http))
    {
        return Failure(common::MakeError(
                           common::ErrorCode::Unavailable,
                           "Home Assistant returned an indeterminate status "
                               + StatusText(http.status_code)),
                       domain::FailureClass::TransportUnknown, true, false,
                       "ha_http_indeterminate");
    }

    return has_brightness
        ? VerifyBrightness(*device, brightness_percent)
        : VerifyPower(*device, std::string(service) == "turn_on");
}

HomeWriteOutcome HomeAssistantAdapter::VerifyPower(const Device& device,
                                                   bool on)
{
    // Real devices apply state asynchronously (a fan can take ~2 s), so a
    // single immediate read would report a false mismatch.
    bool saw_state = false;
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        if (attempt > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
        const common::Result<DeviceState> state = ReadState(device);
        if (!state.ok())
        {
            continue;
        }
        saw_state = true;
        if (state.Value().available && state.Value().power == on)
        {
            HomeWriteOutcome outcome;
            outcome.succeeded = true;
            outcome.state = state.Value();
            outcome.failure = domain::FailureClass::None;
            outcome.bytes_written = true;
            outcome.provably_unsent = false;
            outcome.evidence_kind = "ha_service_call_verified";
            return outcome;
        }
    }
    if (!saw_state)
    {
        return Failure(common::MakeError(
                           common::ErrorCode::Unavailable,
                           "write was sent but verification read failed"),
                       domain::FailureClass::TransportUnknown, true, false,
                       "ha_write_verification_failed");
    }
    return Failure(common::MakeError(
                       common::ErrorCode::Unavailable,
                       "Home Assistant reports a different state after the "
                       "service call"),
                   domain::FailureClass::TransportUnknown, true, false,
                   "ha_state_mismatch_after_write");
}

HomeWriteOutcome HomeAssistantAdapter::VerifyBrightness(const Device& device,
                                                        int percent)
{
    // Fans are often quantized to a few speeds (this one reports 66% for a 40%
    // request and 100% for 80%). Accept any powered speed for a fan and report
    // the device's actual percentage instead of failing on the exact value.
    const bool is_fan = EntityDomain(device) == "fan";
    bool saw_state = false;
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        if (attempt > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
        const common::Result<DeviceState> state = ReadState(device);
        if (!state.ok())
        {
            continue;
        }
        saw_state = true;
        if (state.Value().available
            && (state.Value().brightness == percent
                || (is_fan && state.Value().power
                    && state.Value().brightness > 0)))
        {
            HomeWriteOutcome outcome;
            outcome.succeeded = true;
            outcome.state = state.Value();
            outcome.failure = domain::FailureClass::None;
            outcome.bytes_written = true;
            outcome.provably_unsent = false;
            outcome.evidence_kind = "ha_service_call_verified";
            return outcome;
        }
    }
    if (!saw_state)
    {
        return Failure(common::MakeError(
                           common::ErrorCode::Unavailable,
                           "write was sent but verification read failed"),
                       domain::FailureClass::TransportUnknown, true, false,
                       "ha_write_verification_failed");
    }
    return Failure(common::MakeError(
                       common::ErrorCode::Unavailable,
                       "Home Assistant reports a different brightness after "
                       "the service call"),
                   domain::FailureClass::TransportUnknown, true, false,
                   "ha_state_mismatch_after_write");
}

HomeWriteOutcome HomeAssistantAdapter::SetPower(
    const domain::DeviceId& device_id, bool on)
{
    return Write(device_id, on ? "turn_on" : "turn_off", 0, false);
}

HomeWriteOutcome HomeAssistantAdapter::SetBrightness(
    const domain::DeviceId& device_id, int percent)
{
    if (percent < 0 || percent > 100)
    {
        return Failure(common::MakeError(
                           common::ErrorCode::InvalidArgument,
                           "brightness must be within 0..100"),
                       domain::FailureClass::SchemaInvalid, false, true,
                       "ha_invalid_brightness");
    }
    return Write(device_id, "turn_on", percent, true);
}

} // namespace klina::home
