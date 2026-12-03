#pragma once

#include <functional>
#include <utility>

#include "apps/assistant/protocol/Message.h"

namespace klina::protocol
{

// Request/response transport. A future MqttTransport or WebSocketTransport
// implements the same interface without touching the control layer.
class ITransport
{
public:
    virtual ~ITransport() = default;

    virtual Reply Request(const Message& message) = 0;
};

// In-process transport used by the demo device simulator. It is synchronous
// because the mock device answers immediately; real transports may block or
// complete asynchronously behind the same call.
class LoopbackTransport final : public ITransport
{
public:
    using Handler = std::function<Reply(const Message&)>;

    explicit LoopbackTransport(Handler handler)
        : m_Handler(std::move(handler))
    {
    }

    Reply Request(const Message& message) override
    {
        if (!m_Handler)
        {
            return {false, "no device service attached", {}};
        }
        return m_Handler(message);
    }

private:
    Handler m_Handler;
};

} // namespace klina::protocol
