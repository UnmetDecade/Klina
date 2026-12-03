#pragma once

#include <string>
#include <vector>

#include "apps/assistant/control/HomeController.h"
#include "apps/assistant/protocol/Message.h"

namespace klina::control
{

// Stand-in for a real device gateway. It speaks the same protocol messages a
// future MQTT bridge would, so the upper layers are already wired correctly.
class DeviceSimulator
{
public:
    DeviceSimulator();

    protocol::Reply Handle(const protocol::Message& message);

private:
    struct State
    {
        Device info;
        bool power = false;
        int brightness = 70;
    };

    std::vector<State> m_Devices;
};

} // namespace klina::control
