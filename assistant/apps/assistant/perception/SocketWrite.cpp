#include "apps/assistant/perception/SocketWrite.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

namespace klina::app
{

bool WriteAllFd(int fd, const char* data, std::size_t size)
{
    std::size_t offset = 0;
    while (offset < size)
    {
#if defined(MSG_NOSIGNAL)
        const ssize_t written =
            ::send(fd, data + offset, size - offset, MSG_NOSIGNAL);
#else
        const ssize_t written =
            ::send(fd, data + offset, size - offset, 0);
#endif
        if (written < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        if (written == 0)
        {
            errno = EPIPE;
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    return true;
}

} // namespace klina::app
