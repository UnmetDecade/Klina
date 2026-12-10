#include "klina/ipc/IpcServer.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "SocketIo.h"
#include "klina/common/Error.h"
#include "klina/common/Uuid.h"

namespace klina::ipc
{

namespace
{

using common::ErrorCode;
using common::MakeError;

constexpr auto kIdleReadSlice = std::chrono::milliseconds(200);
constexpr auto kSendTimeout = std::chrono::milliseconds(2000);

bool ConstantTimeEquals(const std::string& lhs, const std::string& rhs)
{
    if (lhs.size() != rhs.size())
    {
        return false;
    }
    unsigned char different = 0;
    for (std::size_t i = 0; i < lhs.size(); ++i)
    {
        different |= static_cast<unsigned char>(lhs[i] ^ rhs[i]);
    }
    return different == 0;
}

std::string FallbackRequestId()
{
    return "00000000-0000-0000-0000-000000000000";
}

bool SendEnvelope(int fd, const protocol::IpcEnvelope& envelope)
{
    const common::Result<std::string> encoded =
        protocol::EncodeIpcEnvelope(envelope);
    if (!encoded.ok())
    {
        return false;
    }
    return detail::WriteFrame(fd, encoded.Value(), kSendTimeout);
}

bool SendError(int fd, const std::string& request_id,
               common::ErrorCode code, const std::string& message)
{
    protocol::IpcEnvelope response;
    response.request_id =
        request_id.empty() ? FallbackRequestId() : request_id;
    response.kind = protocol::IpcKind::Error;
    response.payload_json = protocol::EncodeErrorPayload(code, message);
    return SendEnvelope(fd, response);
}

} // namespace

struct IpcServer::Impl : std::enable_shared_from_this<IpcServer::Impl>
{
    explicit Impl(RequestHandler request_handler)
        : handler(std::move(request_handler))
    {
    }

    void AcceptLoop()
    {
        while (running.load())
        {
            pollfd descriptor{listen_fd, POLLIN, 0};
            const int ready = ::poll(&descriptor, 1, 100);
            if (ready < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                break;
            }
            if (ready == 0)
            {
                continue;
            }
            sockaddr_un address{};
            socklen_t length = sizeof(address);
            const int client_fd = ::accept(
                listen_fd, reinterpret_cast<sockaddr*>(&address), &length);
            if (client_fd < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                if (!running.load())
                {
                    break;
                }
                continue;
            }
            detail::ConfigureSocket(client_fd,
                                    static_cast<int>(kSendTimeout.count()));
            std::size_t active = active_connections.load();
            if (active >= options.max_connections)
            {
                SendError(client_fd, "", ErrorCode::Unavailable,
                          "daemon connection limit reached");
                ::close(client_fd);
                continue;
            }
            active_connections.fetch_add(1);
            // The thread owns a reference to Impl, so destroying IpcServer
            // while a request is still running cannot leave Serve() touching
            // freed memory. Stop() still waits for quiescence for callers
            // that need the composed handler's dependencies to stay alive.
            std::shared_ptr<Impl> self = shared_from_this();
            std::thread([self, client_fd] { self->Serve(client_fd); })
                .detach();
        }
    }

    void Serve(int fd)
    {
        bool authenticated = false;
        while (running.load())
        {
            std::string frame;
            const detail::IoStatus status = detail::ReadFrame(
                fd, frame, options.max_frame_bytes, kIdleReadSlice);
            if (status == detail::IoStatus::Timeout)
            {
                continue;
            }
            if (status != detail::IoStatus::Ok)
            {
                break;
            }

            const common::Result<protocol::IpcEnvelope> decoded =
                protocol::DecodeIpcEnvelope(frame);
            if (!decoded.ok())
            {
                const common::Error& error = decoded.GetError();
                SendError(fd, "", error.code, error.message);
                break;
            }
            const protocol::IpcEnvelope& request = decoded.Value();

            if (!authenticated)
            {
                if (request.kind != protocol::IpcKind::Hello)
                {
                    SendError(fd, request.request_id,
                              ErrorCode::PermissionDenied,
                              "daemon access token is required");
                    break;
                }
                const auto hello =
                    protocol::DecodeHelloPayload(request.payload_json);
                if (!hello.ok()
                    || !ConstantTimeEquals(hello.Value().first,
                                           options.access_token))
                {
                    SendError(fd, request.request_id,
                              ErrorCode::PermissionDenied,
                              "daemon access token is rejected");
                    break;
                }
                authenticated = true;
                protocol::IpcEnvelope welcome;
                welcome.request_id = request.request_id;
                welcome.kind = protocol::IpcKind::Welcome;
                if (!SendEnvelope(fd, welcome))
                {
                    break;
                }
                continue;
            }

            if (request.kind == protocol::IpcKind::Ping)
            {
                protocol::IpcEnvelope pong;
                pong.request_id = request.request_id;
                pong.kind = protocol::IpcKind::Pong;
                if (!SendEnvelope(fd, pong))
                {
                    break;
                }
                continue;
            }
            if (request.kind == protocol::IpcKind::Hello
                || request.kind == protocol::IpcKind::Welcome
                || request.kind == protocol::IpcKind::Error
                || request.kind == protocol::IpcKind::Pong)
            {
                SendError(fd, request.request_id, ErrorCode::InvalidArgument,
                          "request kind is not accepted from a client");
                break;
            }

            std::optional<common::Result<std::string>> response;
            const bool concurrent =
                std::find(options.concurrent_kinds.begin(),
                          options.concurrent_kinds.end(), request.kind)
                != options.concurrent_kinds.end();
            if (concurrent)
            {
                // The handler contract guarantees these kinds are safe to
                // serve while a long turn still occupies the serialized path.
                response.emplace(handler(request));
            }
            else
            {
                std::lock_guard<std::mutex> lock(handler_mutex);
                response.emplace(handler(request));
            }
            protocol::IpcEnvelope reply;
            reply.request_id = request.request_id;
            if (!response->ok())
            {
                reply.kind = protocol::IpcKind::Error;
                reply.payload_json = protocol::EncodeErrorPayload(
                    response->GetError().code, response->GetError().message);
            }
            else
            {
                reply.kind = request.kind;
                reply.payload_json = std::move(response->Value());
            }
            if (!SendEnvelope(fd, reply))
            {
                break;
            }
        }

        ::close(fd);
        if (active_connections.fetch_sub(1) == 1)
        {
            std::lock_guard<std::mutex> lock(finished_mutex);
            finished.notify_all();
        }
    }

    RequestHandler handler;
    IpcServerOptions options;
    std::atomic<bool> running{false};
    std::atomic<std::size_t> active_connections{0};
    int listen_fd = -1;
    std::thread accept_thread;
    std::mutex handler_mutex;
    std::mutex finished_mutex;
    std::condition_variable finished;
    std::string socket_path;
};

IpcServer::IpcServer(RequestHandler handler)
    : m_Impl(std::make_shared<Impl>(std::move(handler)))
{
}

IpcServer::~IpcServer()
{
    Stop();
}

common::Result<void> IpcServer::Start(IpcServerOptions options)
{
    using common::MakeError;
    if (m_Impl->running.load())
    {
        return common::Result<void>::Err(
            MakeError(common::ErrorCode::Conflict, "ipc server is running"));
    }
    if (!m_Impl->handler)
    {
        return common::Result<void>::Err(MakeError(
            common::ErrorCode::InvalidArgument, "ipc handler is required"));
    }
    if (options.socket_path.empty() || options.access_token.empty())
    {
        return common::Result<void>::Err(MakeError(
            common::ErrorCode::InvalidArgument,
            "ipc server needs a socket path and an access token"));
    }
    sockaddr_un address{};
    if (options.socket_path.size() >= sizeof(address.sun_path))
    {
        return common::Result<void>::Err(MakeError(
            common::ErrorCode::InvalidArgument, "ipc socket path is too long"));
    }
    address.sun_family = AF_UNIX;
    options.socket_path.copy(address.sun_path, sizeof(address.sun_path) - 1);

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
    {
        return common::Result<void>::Err(MakeError(
            common::ErrorCode::Internal, "cannot create the ipc socket"));
    }
    // A stale socket from a crashed daemon is expected; the runtime directory
    // is owner-only, so unlinking here does not remove another user's socket.
    ::unlink(options.socket_path.c_str());
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
    {
        ::close(fd);
        return common::Result<void>::Err(MakeError(
            common::ErrorCode::Internal, "cannot bind the ipc socket"));
    }
    ::chmod(options.socket_path.c_str(), 0600);
    if (::listen(fd, 8) != 0)
    {
        ::close(fd);
        ::unlink(options.socket_path.c_str());
        return common::Result<void>::Err(MakeError(
            common::ErrorCode::Internal, "cannot listen on the ipc socket"));
    }

    m_Impl->options = std::move(options);
    m_Impl->listen_fd = fd;
    m_Impl->socket_path = m_Impl->options.socket_path;
    m_Impl->active_connections.store(0);
    m_Impl->running.store(true);
    m_Impl->accept_thread = std::thread([this] { m_Impl->AcceptLoop(); });
    return common::Result<void>::Ok();
}

void IpcServer::Stop()
{
    if (!m_Impl->running.exchange(false))
    {
        if (m_Impl->listen_fd >= 0)
        {
            ::close(m_Impl->listen_fd);
            m_Impl->listen_fd = -1;
        }
        return;
    }
    if (m_Impl->listen_fd >= 0)
    {
        // Closing the listener wakes the accept poll.
        ::close(m_Impl->listen_fd);
        m_Impl->listen_fd = -1;
    }
    if (m_Impl->accept_thread.joinable())
    {
        m_Impl->accept_thread.join();
    }

    // Connection threads check `running` every idle slice and exit within a
    // bounded time. A handler that is still running blocks its thread until it
    // returns, so this wait is only a best effort; WaitForIdle() lets the
    // composition root distinguish "quiesced" from "gave up".
    static_cast<void>(WaitForIdle(std::chrono::seconds(3)));

    if (!m_Impl->socket_path.empty())
    {
        ::unlink(m_Impl->socket_path.c_str());
    }
}

bool IpcServer::WaitForIdle(std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(m_Impl->finished_mutex);
    return m_Impl->finished.wait_for(lock, timeout, [this] {
        return m_Impl->active_connections.load() == 0;
    });
}

bool IpcServer::Running() const
{
    return m_Impl->running.load();
}

std::string IpcServer::SocketPath() const
{
    return m_Impl->socket_path;
}

} // namespace klina::ipc
