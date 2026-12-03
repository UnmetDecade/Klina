#include "SocketIo.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>

#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace klina::ipc::detail
{

namespace
{

using Clock = std::chrono::steady_clock;

int RemainingMillis(Clock::time_point deadline)
{
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - Clock::now());
    if (remaining.count() <= 0)
    {
        return 0;
    }
    return static_cast<int>(
        std::min<std::int64_t>(remaining.count(), 60000));
}

void WriteBigEndian32(std::uint8_t* out, std::uint32_t value)
{
    out[0] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    out[3] = static_cast<std::uint8_t>(value & 0xFF);
}

std::uint32_t ReadBigEndian32(const std::uint8_t* in)
{
    return (static_cast<std::uint32_t>(in[0]) << 24)
        | (static_cast<std::uint32_t>(in[1]) << 16)
        | (static_cast<std::uint32_t>(in[2]) << 8)
        | static_cast<std::uint32_t>(in[3]);
}

// Reads exactly `size` bytes or reports why it could not. Enforces the
// deadline on every chunk so a stalled peer cannot pin a thread.
IoStatus ReadExact(int fd, char* buffer, std::size_t size,
                   Clock::time_point deadline)
{
    std::size_t done = 0;
    while (done < size)
    {
        const int remaining = RemainingMillis(deadline);
        if (remaining == 0)
        {
            return IoStatus::Error;
        }
        pollfd descriptor{fd, POLLIN, 0};
        const int ready = ::poll(&descriptor, 1, remaining);
        if (ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return IoStatus::Error;
        }
        if (ready == 0)
        {
            return IoStatus::Error;
        }
        if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0)
        {
            return IoStatus::Error;
        }
        const ssize_t received =
            ::recv(fd, buffer + done, size - done, 0);
        if (received == 0)
        {
            return IoStatus::Closed;
        }
        if (received < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return IoStatus::Error;
        }
        done += static_cast<std::size_t>(received);
    }
    return IoStatus::Ok;
}

} // namespace

void ConfigureSocket(int fd, int send_timeout_ms)
{
#if defined(SO_NOSIGPIPE)
    const int enabled = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#endif
    if (send_timeout_ms > 0)
    {
        timeval timeout{};
        timeout.tv_sec = send_timeout_ms / 1000;
        timeout.tv_usec = (send_timeout_ms % 1000) * 1000;
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    }
}

bool WriteFrame(int fd, std::string_view payload,
                std::chrono::milliseconds timeout)
{
    if (payload.size() > 64 * 1024 * 1024)
    {
        return false;
    }
    std::string buffer;
    buffer.resize(4 + payload.size());
    WriteBigEndian32(reinterpret_cast<std::uint8_t*>(&buffer[0]),
                     static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty())
    {
        std::copy(payload.begin(), payload.end(), buffer.begin() + 4);
    }

    const auto deadline = Clock::now() + timeout;
    std::size_t done = 0;
    while (done < buffer.size())
    {
        const int remaining = RemainingMillis(deadline);
        if (remaining == 0)
        {
            return false;
        }
        pollfd descriptor{fd, POLLOUT, 0};
        const int ready = ::poll(&descriptor, 1, remaining);
        if (ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        if (ready == 0)
        {
            return false;
        }
#if defined(MSG_NOSIGNAL)
        const ssize_t sent = ::send(fd, buffer.data() + done,
                                    buffer.size() - done, MSG_NOSIGNAL);
#else
        const ssize_t sent = ::send(fd, buffer.data() + done,
                                    buffer.size() - done, 0);
#endif
        if (sent <= 0)
        {
            if (sent < 0 && errno == EINTR)
            {
                continue;
            }
            return false;
        }
        done += static_cast<std::size_t>(sent);
    }
    return true;
}

IoStatus ReadFrame(int fd, std::string& payload,
                   std::size_t max_frame_bytes,
                   std::chrono::milliseconds timeout)
{
    const auto header_deadline = Clock::now() + timeout;
    if (RemainingMillis(header_deadline) == 0)
    {
        return IoStatus::Timeout;
    }
    pollfd descriptor{fd, POLLIN, 0};
    int ready = 0;
    do
    {
        ready = ::poll(&descriptor, 1, RemainingMillis(header_deadline));
    } while (ready < 0 && errno == EINTR);
    if (ready < 0)
    {
        return IoStatus::Error;
    }
    if (ready == 0)
    {
        return IoStatus::Timeout;
    }
    if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0)
    {
        return IoStatus::Error;
    }
    if ((descriptor.revents & (POLLIN | POLLHUP)) == 0)
    {
        return IoStatus::Error;
    }

    std::uint8_t header[4]{};
    const IoStatus header_status =
        ReadExact(fd, reinterpret_cast<char*>(header), sizeof(header),
                  Clock::now() + timeout);
    if (header_status != IoStatus::Ok)
    {
        return header_status;
    }
    const std::uint32_t length = ReadBigEndian32(header);
    if (length == 0 || length > max_frame_bytes)
    {
        return IoStatus::Error;
    }
    std::string body(length, '\0');
    const IoStatus body_status =
        ReadExact(fd, body.data(), body.size(), Clock::now() + timeout);
    if (body_status != IoStatus::Ok)
    {
        return body_status;
    }
    payload = std::move(body);
    return IoStatus::Ok;
}

} // namespace klina::ipc::detail
