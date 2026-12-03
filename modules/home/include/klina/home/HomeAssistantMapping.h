#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "klina/common/Error.h"
#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/home/Home.h"

namespace klina::home
{

// One Home Assistant entity mapped onto Klina's device vocabulary. Domain
// values are Home Assistant's: brightness is 0..255 and lock state is
// "locked"/"unlocked".
struct HomeAssistantEntity
{
    std::string entity_id;
    std::string domain;
    std::string name;
    std::string area;
    // Raw HA state string ("on", "off", "23.4", "locked", ...). This is what
    // the console shows for domains Klina cannot control.
    std::string state;
    // Optional display hints from attributes; never the full attribute bag.
    std::string unit;
    std::string device_class;
    bool available = false;
    bool power = false;
    bool locked = false;
    bool supports_brightness = false;
    int brightness = 0; // Klina 0..100
    // Fan speed hints from attributes; empty for lights.
    double percentage_step = 0.0;
    std::vector<std::string> speed_list;
    std::vector<std::string> preset_modes;
    std::int64_t supported_features = 0;
    std::uint64_t revision = 0;
    common::Timestamp last_changed{};
};

// Parses a single state object as returned by /api/states or
// /api/states/<entity_id>. Returns nullopt with an Error for a malformed
// payload; an entity from an unsupported domain parses successfully and lets
// the caller decide whether to keep it.
std::optional<HomeAssistantEntity> ParseHomeAssistantEntity(
    const common::JsonValue& value, common::Error* error = nullptr);

// Supported domains are those Klina has tools for. Discovery ignores others.
bool IsSupportedHomeAssistantDomain(const std::string& domain);

Device ToDevice(const HomeAssistantEntity& entity);
DeviceState ToDeviceState(const HomeAssistantEntity& entity);

// Home Assistant publishes brightness as 0..255; Klina exposes 0..100.
int BrightnessToPercent(int brightness_255);
int PercentToBrightness(int percent);

// Parses an RFC 3339 timestamp ("2026-01-02T03:04:05.123+00:00" or "...Z")
// into epoch milliseconds. Returns 0 when the value is missing or malformed,
// which tells DeviceStateStore to assign its own revision.
std::int64_t ParseRfc3339Millis(std::string_view text);

} // namespace klina::home
