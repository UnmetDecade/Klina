#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/protocol/IpcProtocol.h"

namespace klina::ipc
{

struct IpcServerOptions
{
    std::string socket_path;
    // Required. The daemon creates it with 0600 permissions.
    std::string access_token;
    std::size_t max_connections = 8;
    std::size_t max_frame_bytes = protocol::kMaxIpcPayload + 4096;
    // Per-frame read timeout and the startup handshake budget.
    std::chrono::milliseconds read_timeout{2000};
    // Kinds the handler can serve while another request is still running.
    // A full assistant turn can hold the serialized dispatcher for minutes;
    // the event stream and snapshot reads must keep working during it. Only
    // list kinds whose handler touches its own locks and no shared cursors.
    std::vector<protocol::IpcKind> concurrent_kinds;
};

// Local-only AF_UNIX server. Every connection must authenticate with Hello
// before any request is dispatched. Requests of one connection are processed
// in order; handler calls are serialized across connections, so the composed
// service is not required to be re-entrant. Kinds listed in
// `concurrent_kinds` bypass that serialization.
class IpcServer
{
public:
    // Returns the response payload for an authenticated request kind. Errors
    // are sent back as an Error envelope with the same request id.
    using RequestHandler =
        std::function<common::Result<std::string>(
            const protocol::IpcEnvelope& request)>;

    explicit IpcServer(RequestHandler handler);
    ~IpcServer();

    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    common::Result<void> Start(IpcServerOptions options);

    // Stops accepting, closes the socket file and joins workers.
    void Stop();

    // True when every accepted connection thread has exited, including any
    // handler call that was still running when Stop() began. Stop() itself
    // waits a bounded time for this; callers that must destroy objects the
    // handler touches use this as the proof, with a hard exit as the fallback
    // when it times out.
    bool WaitForIdle(std::chrono::milliseconds timeout) const;

    bool Running() const;
    std::string SocketPath() const;

private:
    struct Impl;
    // Shared so a detached connection thread keeps the implementation alive
    // until its last request returns, even if the IpcServer object is gone.
    std::shared_ptr<Impl> m_Impl;
};

} // namespace klina::ipc
