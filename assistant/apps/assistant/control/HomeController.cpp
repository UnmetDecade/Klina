#include "apps/assistant/control/HomeController.h"

#include <sstream>

namespace klina::control
{

ProtocolHomeController::ProtocolHomeController(
    std::shared_ptr<protocol::ITransport> transport)
    : m_Transport(std::move(transport))
{
}

protocol::Reply ProtocolHomeController::Request(const std::string& action,
                                                const std::string& deviceId,
                                                const std::string& extraKey,
                                                const std::string& extraValue)
{
    protocol::Message message;
    message.topic = "home/devices";
    message.action = action;
    message.params["device"] = deviceId;
    if (!extraKey.empty())
    {
        message.params[extraKey] = extraValue;
    }
    return m_Transport->Request(message);
}

std::vector<Device> ProtocolHomeController::Devices() const
{
    const protocol::Reply reply = m_Transport->Request(
        {"", "home/devices", "list", {}});
    std::vector<Device> devices;
    if (!reply.ok)
    {
        return devices;
    }

    const auto it = reply.data.find("devices");
    if (it == reply.data.end())
    {
        return devices;
    }

    // Wire format for the mock: "id|name|type|online;id|name|type|online".
    std::istringstream rows(it->second);
    std::string row;
    while (std::getline(rows, row, ';'))
    {
        std::istringstream fields(row);
        Device device;
        std::string online;
        std::getline(fields, device.id, '|');
        std::getline(fields, device.name, '|');
        std::getline(fields, device.type, '|');
        std::getline(fields, online, '|');
        device.online = online != "0";
        devices.push_back(std::move(device));
    }
    return devices;
}

bool ProtocolHomeController::SetPower(const std::string& deviceId, bool on)
{
    return Request("setPower", deviceId, "on", on ? "1" : "0").ok;
}

bool ProtocolHomeController::SetBrightness(const std::string& deviceId,
                                          int percent)
{
    return Request("setBrightness", deviceId, "percent",
                   std::to_string(percent))
        .ok;
}

} // namespace klina::control
