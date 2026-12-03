#pragma once

namespace klina::client
{

enum class ConnectionState
{
    Disconnected = 0,
    Connecting,
    Connected,
    Failed,
};

const char* ConnectionStateName(ConnectionState state);

} // namespace klina::client
