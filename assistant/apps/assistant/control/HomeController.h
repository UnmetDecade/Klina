#pragma once

#include <memory>
#include <string>
#include <vector>

#include "apps/assistant/protocol/Transport.h"

namespace klina::control
{

struct Device
{
    std::string id;
    std::string name;
    std::string type;
    bool online = true;
};

// Business-facing device API. Skills only see this interface.
class IHomeController
{
public:
    virtual ~IHomeController() = default;

    virtual std::vector<Device> Devices() const = 0;
    virtual bool SetPower(const std::string& deviceId, bool on) = 0;
    virtual bool SetBrightness(const std::string& deviceId, int percent) = 0;
};

// Routes commands through the protocol layer. Swapping the loopback transport
// for MQTT later does not change any skill code.
class ProtocolHomeController final : public IHomeController
{
public:
    explicit ProtocolHomeController(std::shared_ptr<protocol::ITransport> transport);

    std::vector<Device> Devices() const override;
    bool SetPower(const std::string& deviceId, bool on) override;
    bool SetBrightness(const std::string& deviceId, int percent) override;

private:
    protocol::Reply Request(const std::string& action,
                            const std::string& deviceId,
                            const std::string& extraKey = {},
                            const std::string& extraValue = {});

    std::shared_ptr<protocol::ITransport> m_Transport;
};

} // namespace klina::control
