#pragma once

#include <functional>
#include <map>
#include <string>

#include "klina/common/Result.h"

namespace klina::home
{

// Realtime transport contract. The Home Assistant event stream is optional:
// polling state remains the source of truth, and a deployment without a
// WebSocket client keeps state verification through REST reads.
class IWebSocketClient
{
public:
    using MessageHandler = std::function<void(const std::string&)>;

    virtual ~IWebSocketClient() = default;

    virtual common::Result<void> Connect(
        const std::string& url,
        const std::map<std::string, std::string>& headers) = 0;
    virtual common::Result<void> Send(const std::string& text) = 0;
    virtual void Close() = 0;
    virtual bool IsConnected() const = 0;
    virtual void SetMessageHandler(MessageHandler handler) = 0;
};

// Used when the build has no WebSocket implementation. Connect fails closed so
// no code path assumes a live event stream.
class UnavailableWebSocketClient final : public IWebSocketClient
{
public:
    common::Result<void> Connect(
        const std::string&, const std::map<std::string, std::string>&) override
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "websocket support is not compiled in"));
    }

    common::Result<void> Send(const std::string&) override
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "websocket support is not compiled in"));
    }

    void Close() override {}
    bool IsConnected() const override { return false; }
    void SetMessageHandler(MessageHandler) override {}
};

} // namespace klina::home
