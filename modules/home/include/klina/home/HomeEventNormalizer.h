#pragma once

#include <optional>
#include <string>

#include "klina/common/Json.h"
#include "klina/common/Result.h"
#include "klina/home/Home.h"

namespace klina::home
{

// Turns Home Assistant state pushes into DeviceState snapshots. The event
// stream is an accelerator, not a source of truth: every normalized snapshot
// still carries revision/observed_at, and a payload that cannot be mapped is
// reported as an error instead of being guessed at.
class HomeEventNormalizer
{
public:
    HomeEventNormalizer(DeviceRegistry& registry, DeviceStateStore& states);

    // Accepts {"entity_id": "...", "state": "...", "attributes": {...}}.
    common::Result<DeviceState> FromState(const common::JsonValue& state);

    // Accepts a state_changed event:
    // {"event_type": "state_changed",
    //  "data": {"entity_id": "...", "new_state": {...}}}
    common::Result<DeviceState> FromEvent(const common::JsonValue& event);

private:
    common::Result<DeviceState> Apply(const common::JsonValue& state);

    DeviceRegistry& m_Registry;
    DeviceStateStore& m_States;
};

} // namespace klina::home
