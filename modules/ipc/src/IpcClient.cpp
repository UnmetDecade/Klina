#include "klina/ipc/IpcClient.h"

#include <chrono>
#include <mutex>
#include <utility>

#include <sys/socket.h>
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

constexpr auto kSendTimeout = std::chrono::milliseconds(2000);

} // namespace

struct IpcClient::Impl
{
    ~Impl()
    {
        std::lock_guard<std::mutex> lock(mutex);
        CloseLocked();
    }

    void CloseLocked()
    {
        if (fd >= 0)
        {
            ::close(fd);
            fd = -1;
        }
    }

    void FailLocked(ErrorCode code, std::string message)
    {
        CloseLocked();
        last_error = MakeError(code, std::move(message));
    }

    mutable std::mutex mutex;
    int fd = -1;
    std::optional<common::Error> last_error;
};

IpcClient::IpcClient()
    : m_Impl(std::make_unique<Impl>())
{
}

IpcClient::~IpcClient() = default;

common::Result<void> IpcClient::Connect(const std::string& socket_path,
                                        const std::string& access_token,
                                        std::chrono::milliseconds timeout)
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    m_Impl->CloseLocked();
    m_Impl->last_error.reset();

    if (socket_path.empty() || access_token.empty())
    {
        m_Impl->last_error = MakeError(ErrorCode::InvalidArgument,
                                       "ipc client needs a socket and token");
        return common::Result<void>::Err(*m_Impl->last_error);
    }
    sockaddr_un address{};
    if (socket_path.size() >= sizeof(address.sun_path))
    {
        m_Impl->last_error =
            MakeError(ErrorCode::InvalidArgument, "ipc socket path is too long");
        return common::Result<void>::Err(*m_Impl->last_error);
    }
    address.sun_family = AF_UNIX;
    socket_path.copy(address.sun_path, sizeof(address.sun_path) - 1);

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
    {
        m_Impl->last_error =
            MakeError(ErrorCode::Internal, "cannot create the ipc socket");
        return common::Result<void>::Err(*m_Impl->last_error);
    }
    detail::ConfigureSocket(fd, static_cast<int>(kSendTimeout.count()));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address))
        != 0)
    {
        ::close(fd);
        m_Impl->last_error = MakeError(ErrorCode::Unavailable,
                                       "daemon is not running");
        return common::Result<void>::Err(*m_Impl->last_error);
    }

    protocol::IpcEnvelope hello;
    hello.request_id = common::Uuid::Generate().ToString();
    hello.kind = protocol::IpcKind::Hello;
    hello.payload_json = protocol::EncodeHelloPayload(access_token, "desktop");
    const common::Result<std::string> encoded =
        protocol::EncodeIpcEnvelope(hello);
    if (!encoded.ok()
        || !detail::WriteFrame(fd, encoded.Value(), kSendTimeout))
    {
        ::close(fd);
        m_Impl->last_error =
            MakeError(ErrorCode::Unavailable, "cannot greet the daemon");
        return common::Result<void>::Err(*m_Impl->last_error);
    }

    std::string frame;
    const detail::IoStatus status =
        detail::ReadFrame(fd, frame, protocol::kMaxIpcPayload + 4096, timeout);
    if (status != detail::IoStatus::Ok)
    {
        ::close(fd);
        m_Impl->last_error = MakeError(
            status == detail::IoStatus::Timeout ? ErrorCode::Timeout
                                                : ErrorCode::Unavailable,
            "daemon handshake failed");
        return common::Result<void>::Err(*m_Impl->last_error);
    }
    const common::Result<protocol::IpcEnvelope> welcome =
        protocol::DecodeIpcEnvelope(frame);
    if (!welcome.ok()
        || welcome.Value().request_id != hello.request_id)
    {
        ::close(fd);
        m_Impl->last_error =
            MakeError(ErrorCode::Unavailable, "daemon handshake is invalid");
        return common::Result<void>::Err(*m_Impl->last_error);
    }
    if (welcome.Value().kind == protocol::IpcKind::Error)
    {
        common::Error error;
        if (!protocol::TryDecodeErrorPayload(welcome.Value().payload_json,
                                             error))
        {
            error = MakeError(ErrorCode::PermissionDenied,
                              "daemon rejected the access token");
        }
        ::close(fd);
        m_Impl->last_error = std::move(error);
        return common::Result<void>::Err(*m_Impl->last_error);
    }
    if (welcome.Value().kind != protocol::IpcKind::Welcome)
    {
        ::close(fd);
        m_Impl->last_error =
            MakeError(ErrorCode::Unavailable, "daemon did not welcome the client");
        return common::Result<void>::Err(*m_Impl->last_error);
    }

    m_Impl->fd = fd;
    return common::Result<void>::Ok();
}

common::Result<protocol::IpcEnvelope> IpcClient::Request(
    protocol::IpcKind kind, std::string payload_json,
    std::chrono::milliseconds timeout)
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    if (m_Impl->fd < 0)
    {
        m_Impl->last_error =
            MakeError(ErrorCode::Unavailable, "daemon is not connected");
        return common::Result<protocol::IpcEnvelope>::Err(*m_Impl->last_error);
    }

    protocol::IpcEnvelope request;
    request.request_id = common::Uuid::Generate().ToString();
    request.kind = kind;
    request.payload_json = std::move(payload_json);
    const common::Result<std::string> encoded =
        protocol::EncodeIpcEnvelope(request);
    if (!encoded.ok())
    {
        m_Impl->last_error = encoded.GetError();
        return common::Result<protocol::IpcEnvelope>::Err(encoded.GetError());
    }
    if (!detail::WriteFrame(m_Impl->fd, encoded.Value(), kSendTimeout))
    {
        m_Impl->FailLocked(ErrorCode::Unavailable,
                           "lost the daemon connection while sending");
        return common::Result<protocol::IpcEnvelope>::Err(*m_Impl->last_error);
    }

    std::string frame;
    const detail::IoStatus status = detail::ReadFrame(
        m_Impl->fd, frame, protocol::kMaxIpcPayload + 4096, timeout);
    if (status != detail::IoStatus::Ok)
    {
        m_Impl->FailLocked(
            status == detail::IoStatus::Timeout ? ErrorCode::Timeout
                                                : ErrorCode::Unavailable,
            "lost the daemon connection while waiting for a reply");
        return common::Result<protocol::IpcEnvelope>::Err(*m_Impl->last_error);
    }
    const common::Result<protocol::IpcEnvelope> decoded =
        protocol::DecodeIpcEnvelope(frame);
    if (!decoded.ok())
    {
        m_Impl->FailLocked(ErrorCode::ProtocolVersionMismatch,
                           decoded.GetError().message);
        return common::Result<protocol::IpcEnvelope>::Err(*m_Impl->last_error);
    }
    if (decoded.Value().request_id != request.request_id)
    {
        m_Impl->FailLocked(ErrorCode::Internal,
                           "daemon replied to a different request");
        return common::Result<protocol::IpcEnvelope>::Err(*m_Impl->last_error);
    }
    if (decoded.Value().kind == protocol::IpcKind::Error)
    {
        common::Error error;
        if (!protocol::TryDecodeErrorPayload(decoded.Value().payload_json,
                                             error))
        {
            error = MakeError(ErrorCode::Internal,
                              "daemon returned a malformed error");
        }
        m_Impl->last_error = error;
        return common::Result<protocol::IpcEnvelope>::Err(std::move(error));
    }
    const protocol::IpcKind expected =
        kind == protocol::IpcKind::Ping ? protocol::IpcKind::Pong : kind;
    if (decoded.Value().kind != expected)
    {
        m_Impl->FailLocked(ErrorCode::Internal,
                           "daemon replied with the wrong kind");
        return common::Result<protocol::IpcEnvelope>::Err(*m_Impl->last_error);
    }

    m_Impl->last_error.reset();
    return common::Result<protocol::IpcEnvelope>::Ok(decoded.Value());
}

void IpcClient::Disconnect()
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    m_Impl->CloseLocked();
}

bool IpcClient::Connected() const
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    return m_Impl->fd >= 0;
}

std::optional<common::Error> IpcClient::LastError() const
{
    std::lock_guard<std::mutex> lock(m_Impl->mutex);
    return m_Impl->last_error;
}

} // namespace klina::ipc
