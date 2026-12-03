#include "apps/assistant/control/DeviceSimulator.h"

#include <sstream>

namespace klina::control
{

DeviceSimulator::DeviceSimulator()
{
    m_Devices.push_back({{"living_room_light", "客厅灯", "light", true}, false, 70});
    m_Devices.push_back({{"bedroom_lamp", "卧室台灯", "light", true}, false, 45});
    m_Devices.push_back({{"living_room_ac", "客厅空调", "climate", true}, false, 0});
}

protocol::Reply DeviceSimulator::Handle(const protocol::Message& message)
{
    if (message.action == "list")
    {
        std::ostringstream devices;
        for (std::size_t i = 0; i < m_Devices.size(); ++i)
        {
            const State& state = m_Devices[i];
            if (i > 0)
            {
                devices << ';';
            }
            devices << state.info.id << '|' << state.info.name << '|'
                    << state.info.type << '|'
                    << (state.info.online ? '1' : '0');
        }
        return {true, {}, {{"devices", devices.str()}}};
    }

    const auto deviceIt = message.params.find("device");
    if (deviceIt == message.params.end())
    {
        return {false, "missing device id", {}};
    }

    State* target = nullptr;
    for (State& state : m_Devices)
    {
        if (state.info.id == deviceIt->second)
        {
            target = &state;
            break;
        }
    }
    if (target == nullptr || !target->info.online)
    {
        return {false, "device unavailable", {}};
    }

    if (message.action == "setPower")
    {
        const auto onIt = message.params.find("on");
        if (onIt == message.params.end())
        {
            return {false, "missing power state", {}};
        }
        target->power = onIt->second != "0";
        return {true, {}, {{"power", target->power ? "1" : "0"}}};
    }

    if (message.action == "setBrightness")
    {
        const auto valueIt = message.params.find("percent");
        if (valueIt == message.params.end())
        {
            return {false, "missing brightness", {}};
        }
        target->brightness = std::stoi(valueIt->second);
        target->power = true;
        return {true, {}, {{"brightness", std::to_string(target->brightness)}}};
    }

    return {false, "unknown action", {}};
}

} // namespace klina::control
