#pragma once

#include <map>
#include <string>

namespace klina::protocol
{

// Transport-agnostic envelope. Adapters (loopback now, MQTT/WebSocket later)
// are responsible for their own wire encoding.
struct Message
{
    std::string id;
    std::string topic;
    std::string action;
    std::map<std::string, std::string> params;
};

struct Reply
{
    bool ok = false;
    std::string error;
    std::map<std::string, std::string> data;
};

} // namespace klina::protocol
