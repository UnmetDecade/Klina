#pragma once

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "klina/common/Error.h"
#include "klina/common/Result.h"
#include "klina/protocol/IpcProtocol.h"

namespace klina::ipc
{

// Synchronous local client. Connect performs the Hello/Welcome handshake;
// Request sends one envelope and waits for the matching response. The class
// is thread-safe, but callers should still keep it off the UI thread.
class IpcClient
{
public:
    IpcClient();
    ~IpcClient();

    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;

    common::Result<void> Connect(const std::string& socket_path,
                                 const std::string& access_token,
                                 std::chrono::milliseconds timeout);

    // Builds a request with a fresh request id.
    common::Result<protocol::IpcEnvelope> Request(
        protocol::IpcKind kind, std::string payload_json,
        std::chrono::milliseconds timeout);

    void Disconnect();

    bool Connected() const;

    std::optional<common::Error> LastError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace klina::ipc
