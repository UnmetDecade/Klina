#pragma once

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

namespace klina::ipc::detail
{

enum class IoStatus
{
    Ok = 0,
    Closed,
    Timeout,
    Error,
};

// Sets SO_NOSIGPIPE where available and send/receive timeouts in
// milliseconds. Zero keeps the platform default.
void ConfigureSocket(int fd, int send_timeout_ms);

// 4-byte big-endian length prefix followed by the payload.
bool WriteFrame(int fd, std::string_view payload,
                std::chrono::milliseconds timeout);

// One frame per call. Timeout means no frame started, so the caller may retry;
// a stall in the middle of a frame returns Error and the caller must close the
// connection because the stream position is no longer trustworthy.
IoStatus ReadFrame(int fd, std::string& payload, std::size_t max_frame_bytes,
                   std::chrono::milliseconds timeout);

} // namespace klina::ipc::detail
