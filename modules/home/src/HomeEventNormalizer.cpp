#include "klina/home/HomeEventNormalizer.h"

#include "klina/home/HomeAssistantMapping.h"

namespace klina::home
{

HomeEventNormalizer::HomeEventNormalizer(DeviceRegistry& registry,
                                         DeviceStateStore& states)
    : m_Registry(registry)
    , m_States(states)
{
}

common::Result<DeviceState> HomeEventNormalizer::Apply(
    const common::JsonValue& state)
{
    common::Error parse_error;
    const std::optional<HomeAssistantEntity> entity =
        ParseHomeAssistantEntity(state, &parse_error);
    if (!entity.has_value())
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            parse_error.message.empty() ? "Home Assistant state is malformed"
                                        : parse_error.message));
    }
    if (!IsSupportedHomeAssistantDomain(entity->domain))
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "unsupported Home Assistant entity domain"));
    }

    const std::optional<Device> device =
        m_Registry.FindByExternalId(entity->entity_id);
    if (!device.has_value())
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::NotFound,
            "Home Assistant entity is not registered"));
    }

    DeviceState normalized = ToDeviceState(*entity);
    normalized.id = device->id;
    normalized.name = device->name;
    // DeviceStateStore drops snapshots older than the stored revision, so an
    // event arriving out of order cannot roll the dashboard back.
    if (!m_States.Update(normalized))
    {
        const std::optional<DeviceState> current = m_States.Get(device->id);
        if (current.has_value())
        {
            return common::Result<DeviceState>::Ok(*current);
        }
    }
    return common::Result<DeviceState>::Ok(std::move(normalized));
}

common::Result<DeviceState> HomeEventNormalizer::FromState(
    const common::JsonValue& state)
{
    return Apply(state);
}

common::Result<DeviceState> HomeEventNormalizer::FromEvent(
    const common::JsonValue& event)
{
    if (!event.IsObject())
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "event is not a JSON object"));
    }
    const std::string event_type = event.StringOr("event_type", "");
    if (event_type != "state_changed")
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "unsupported Home Assistant event type"));
    }
    const common::JsonValue* data = event.Find("data");
    if (data == nullptr || !data->IsObject())
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "state_changed event has no data object"));
    }
    const common::JsonValue* new_state = data->Find("new_state");
    if (new_state == nullptr || new_state->IsNull())
    {
        return common::Result<DeviceState>::Err(common::MakeError(
            common::ErrorCode::NotFound,
            "entity was removed"));
    }
    return Apply(*new_state);
}

} // namespace klina::home
