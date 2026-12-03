#include "klina/home/HomeAssistantMapping.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <string_view>

namespace klina::home
{

namespace
{

bool IsDigits(std::string_view text)
{
    if (text.empty())
    {
        return false;
    }
    for (const char c : text)
    {
        if (c < '0' || c > '9')
        {
            return false;
        }
    }
    return true;
}

int ParseInt(std::string_view text, int fallback)
{
    if (!IsDigits(text) || text.size() > 9)
    {
        return fallback;
    }
    int value = 0;
    for (const char c : text)
    {
        value = value * 10 + (c - '0');
    }
    return value;
}

// Howard Hinnant's days-from-civil, valid for the Gregorian calendar.
std::int64_t DaysFromCivil(int year, int month, int day)
{
    year -= month <= 2 ? 1 : 0;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const int year_of_era = year - era * 400;
    const int day_of_year =
        (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int day_of_era =
        year_of_era * 365 + year_of_era / 4 - year_of_era / 100
        + day_of_year;
    return static_cast<std::int64_t>(era) * 146097 + day_of_era - 719468;
}

int ClampPercent(int percent)
{
    return std::max(0, std::min(100, percent));
}

bool ContainsSupportedColorMode(const common::JsonValue* modes)
{
    if (modes == nullptr || !modes->IsArray())
    {
        return false;
    }
    for (const common::JsonValue& mode : modes->Items())
    {
        if (mode.IsString() && mode.AsString() != "onoff")
        {
            return true;
        }
    }
    return false;
}

} // namespace

std::int64_t ParseRfc3339Millis(std::string_view text)
{
    // YYYY-MM-DDTHH:MM:SS[.frac][Z|+HH:MM|-HH:MM]
    if (text.size() < 19)
    {
        return 0;
    }
    if (text[4] != '-' || text[7] != '-' || (text[10] != 'T' && text[10] != 't')
        || text[13] != ':' || text[16] != ':')
    {
        return 0;
    }
    const int year = ParseInt(text.substr(0, 4), -1);
    const int month = ParseInt(text.substr(5, 2), -1);
    const int day = ParseInt(text.substr(8, 2), -1);
    const int hour = ParseInt(text.substr(11, 2), -1);
    const int minute = ParseInt(text.substr(14, 2), -1);
    const int second = ParseInt(text.substr(17, 2), -1);
    if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31
        || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0
        || second > 60)
    {
        return 0;
    }

    std::size_t offset = 19;
    int millis = 0;
    if (offset < text.size() && text[offset] == '.')
    {
        ++offset;
        int digits = 0;
        while (offset < text.size() && text[offset] >= '0'
               && text[offset] <= '9')
        {
            if (digits < 3)
            {
                millis = millis * 10 + (text[offset] - '0');
            }
            ++digits;
            ++offset;
        }
        if (digits == 0)
        {
            return 0;
        }
        while (digits < 3)
        {
            millis *= 10;
            ++digits;
        }
    }

    int offset_minutes = 0;
    if (offset < text.size())
    {
        const char sign = text[offset];
        if (sign == 'Z' || sign == 'z')
        {
            ++offset;
        }
        else if (sign == '+' || sign == '-')
        {
            if (text.size() < offset + 6 || text[offset + 3] != ':')
            {
                return 0;
            }
            const int off_hour = ParseInt(text.substr(offset + 1, 2), -1);
            const int off_minute = ParseInt(text.substr(offset + 4, 2), -1);
            if (off_hour < 0 || off_hour > 23 || off_minute < 0
                || off_minute > 59)
            {
                return 0;
            }
            offset_minutes = off_hour * 60 + off_minute;
            if (sign == '-')
            {
                offset_minutes = -offset_minutes;
            }
            offset += 6;
        }
        else
        {
            return 0;
        }
    }
    if (offset != text.size())
    {
        return 0;
    }

    const std::int64_t days = DaysFromCivil(year, month, day);
    const std::int64_t seconds = days * 86400 + hour * 3600 + minute * 60
        + second - static_cast<std::int64_t>(offset_minutes) * 60;
    return seconds * 1000 + millis;
}

bool IsSupportedHomeAssistantDomain(const std::string& domain)
{
    return domain == "light" || domain == "switch" || domain == "fan"
        || domain == "lock";
}

int BrightnessToPercent(int brightness_255)
{
    const int clamped = std::max(0, std::min(255, brightness_255));
    return (clamped * 100 + 127) / 255;
}

int PercentToBrightness(int percent)
{
    return (ClampPercent(percent) * 255 + 50) / 100;
}

std::optional<HomeAssistantEntity> ParseHomeAssistantEntity(
    const common::JsonValue& value, common::Error* error)
{
    if (!value.IsObject())
    {
        if (error != nullptr)
        {
            *error = common::MakeError(common::ErrorCode::InvalidArgument,
                                       "entity is not a JSON object");
        }
        return std::nullopt;
    }
    const std::string entity_id = value.StringOr("entity_id", "");
    const std::size_t dot = entity_id.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= entity_id.size())
    {
        if (error != nullptr)
        {
            *error = common::MakeError(common::ErrorCode::InvalidArgument,
                                       "entity_id is missing or malformed");
        }
        return std::nullopt;
    }
    const common::JsonValue* state_value = value.Find("state");
    if (state_value == nullptr || !state_value->IsString())
    {
        if (error != nullptr)
        {
            *error = common::MakeError(common::ErrorCode::InvalidArgument,
                                       "entity state is missing");
        }
        return std::nullopt;
    }
    const std::string state = state_value->AsString();

    HomeAssistantEntity entity;
    entity.entity_id = entity_id;
    entity.domain = entity_id.substr(0, dot);
    entity.state = state;
    entity.available = state != "unavailable" && state != "unknown";

    const common::JsonValue* attributes = value.Find("attributes");
    if (attributes != nullptr && attributes->IsObject())
    {
        entity.name = attributes->StringOr("friendly_name", "");
        if (entity.name.empty())
        {
            entity.name = entity_id;
        }
        entity.area = attributes->StringOr("area_id", "");
        if (entity.area.empty())
        {
            entity.area = attributes->StringOr("area_name", "");
        }
        entity.unit = attributes->StringOr("unit_of_measurement", "");
        entity.device_class = attributes->StringOr("device_class", "");
        const common::JsonValue* brightness = attributes->Find("brightness");
        if (brightness != nullptr && brightness->IsNumber())
        {
            entity.brightness = BrightnessToPercent(
                static_cast<int>(brightness->AsInt(0)));
        }
        const common::JsonValue* modes =
            attributes->Find("supported_color_modes");
        entity.supports_brightness =
            ContainsSupportedColorMode(modes) || brightness != nullptr;
        if (entity.domain == "fan")
        {
            const common::JsonValue* percentage =
                attributes->Find("percentage");
            if (percentage != nullptr && percentage->IsNumber())
            {
                entity.brightness = ClampPercent(
                    static_cast<int>(percentage->AsInt(0)));
            }
            const common::JsonValue* features =
                attributes->Find("supported_features");
            if (features != nullptr && features->IsNumber())
            {
                entity.supported_features = features->AsInt(0);
            }
            const bool set_speed =
                features != nullptr && features->IsNumber()
                && (features->AsInt(0) & 1) != 0;
            entity.supports_brightness = set_speed || percentage != nullptr
                || attributes->Find("percentage_step") != nullptr;
            const common::JsonValue* step =
                attributes->Find("percentage_step");
            if (step != nullptr && step->IsNumber())
            {
                entity.percentage_step = step->AsDouble();
            }
            const common::JsonValue* speeds = attributes->Find("speed_list");
            if (speeds != nullptr && speeds->IsArray())
            {
                for (const common::JsonValue& item : speeds->Items())
                {
                    if (item.IsString())
                    {
                        entity.speed_list.push_back(item.AsString());
                    }
                }
            }
            const common::JsonValue* presets =
                attributes->Find("preset_modes");
            if (presets != nullptr && presets->IsArray())
            {
                for (const common::JsonValue& item : presets->Items())
                {
                    if (item.IsString())
                    {
                        entity.preset_modes.push_back(item.AsString());
                    }
                }
            }
        }
    }
    if (entity.name.empty())
    {
        entity.name = entity_id;
    }

    if (entity.domain == "light" || entity.domain == "switch"
        || entity.domain == "fan")
    {
        entity.power = state == "on";
    }
    else if (entity.domain == "lock")
    {
        entity.locked = state == "locked";
        entity.supports_brightness = false;
    }
    else
    {
        entity.supports_brightness = false;
    }

    const std::int64_t last_changed =
        ParseRfc3339Millis(value.StringOr("last_changed", ""));
    if (last_changed > 0)
    {
        entity.revision = static_cast<std::uint64_t>(last_changed);
        entity.last_changed = common::Timestamp(std::chrono::milliseconds(
            last_changed));
    }
    return entity;
}

Device ToDevice(const HomeAssistantEntity& entity)
{
    Device device;
    device.id = domain::DeviceId(entity.entity_id);
    device.name = entity.name;
    device.area = entity.area;
    device.external_id = entity.entity_id;
    device.online = entity.available;
    device.available = entity.available;
    device.revision = entity.revision;
    device.last_changed = entity.last_changed;
    device.domain = entity.domain;
    device.device_class = entity.device_class;
    device.percentage_step = entity.percentage_step;
    device.speed_list = entity.speed_list;
    device.preset_modes = entity.preset_modes;
    if (entity.domain == "light" || entity.domain == "switch"
        || entity.domain == "fan")
    {
        device.capabilities.insert(Capability::Power);
        if (entity.domain != "switch" && entity.supports_brightness)
        {
            device.capabilities.insert(Capability::Brightness);
        }
    }
    else if (entity.domain == "lock")
    {
        device.capabilities.insert(Capability::Lock);
    }
    return device;
}

DeviceState ToDeviceState(const HomeAssistantEntity& entity)
{
    DeviceState state;
    state.id = domain::DeviceId(entity.entity_id);
    state.name = entity.name;
    state.online = entity.available;
    state.available = entity.available;
    state.power = entity.power;
    state.brightness = entity.brightness;
    state.locked = entity.locked;
    state.revision = entity.revision;
    state.observed_at = entity.last_changed;
    state.received_at = common::Now();
    state.source = "home_assistant";
    return state;
}

} // namespace klina::home
