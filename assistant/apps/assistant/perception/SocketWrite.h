#pragma once

#include <cstddef>

namespace klina::app
{

// Writes every byte of `size` bytes from `data` to the socket `fd`, retrying
// on EINTR and partial writes. Returns false on a closed connection (EPIPE,
// ECONNRESET) or any other error, leaving errno set. A single write() is
// never assumed to cover a whole protocol message.
bool WriteAllFd(int fd, const char* data, std::size_t size);

} // namespace klina::app
