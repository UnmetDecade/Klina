#include "klina/console/DaemonLauncher.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include "klina/common/Result.h"
#include "klina/ipc/IpcClient.h"
#include "klina/ipc/RuntimePaths.h"

namespace klina::console
{

namespace
{

std::string ExecutableDirectory()
{
    std::string path;
#if defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) != 0)
    {
        return {};
    }
    char resolved[4096];
    if (::realpath(buffer, resolved) == nullptr)
    {
        return {};
    }
    path = resolved;
#elif defined(__linux__)
    char buffer[4096];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0)
    {
        return {};
    }
    buffer[length] = '\0';
    path = buffer;
#endif
    return std::filesystem::path(path).parent_path().string();
}

bool IsExecutable(const std::string& path)
{
    return ::access(path.c_str(), X_OK) == 0;
}

} // namespace

common::Result<std::string> LocateDaemonBinary(
    const std::string& override_path)
{
    if (!override_path.empty())
    {
        if (!IsExecutable(override_path))
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::NotFound,
                "daemon binary is not executable: " + override_path));
        }
        return common::Result<std::string>::Ok(override_path);
    }
    const std::string directory = ExecutableDirectory();
    if (!directory.empty())
    {
        const std::filesystem::path base(directory);
        const std::vector<std::string> candidates = {
            (base / ".." / "daemon" / "klina_daemon_host")
                .lexically_normal()
                .string(),
            (base / "klina_daemon_host").lexically_normal().string(),
        };
        for (const std::string& candidate : candidates)
        {
            if (IsExecutable(candidate))
            {
                return common::Result<std::string>::Ok(candidate);
            }
        }
    }
    return common::Result<std::string>::Err(common::MakeError(
        common::ErrorCode::NotFound,
        "cannot find klina_daemon_host next to the console; pass --daemon "
        "<path> (the daemon must be built with -DKLINA_BUILD_HA=ON)"));
}

common::Result<void> SpawnDaemon(const DaemonLaunchConfig& config)
{
    if (config.daemon_path.empty() || config.runtime_dir.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "daemon path or runtime directory is empty"));
    }
    // The console never reaps the detached daemon.
    static std::once_flag once;
    std::call_once(once, []() { std::signal(SIGCHLD, SIG_IGN); });

    const pid_t pid = ::fork();
    if (pid < 0)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "cannot fork the daemon: " + std::string(std::strerror(errno))));
    }
    if (pid == 0)
    {
        ::setsid();
        const std::string log_path = config.runtime_dir + "/daemon.log";
        const int log_fd = ::open(log_path.c_str(),
                                  O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                                  0600);
        if (log_fd >= 0)
        {
            ::dup2(log_fd, STDOUT_FILENO);
            ::dup2(log_fd, STDERR_FILENO);
            if (log_fd > STDERR_FILENO)
            {
                ::close(log_fd);
            }
        }
        // Do not leak the console's listening socket, database handles or any
        // other inherited descriptor into the daemon.
        const long max_fd = ::sysconf(_SC_OPEN_MAX);
        const long limit = max_fd > 0 && max_fd < 65536 ? max_fd : 1024;
        for (int fd = 3; fd < limit; ++fd)
        {
            ::close(fd);
        }
        ::setenv("KLINA_RUNTIME_DIR", config.runtime_dir.c_str(), 1);
        ::setenv("KLINA_HA_URL", config.url.c_str(), 1);
        ::setenv("KLINA_HA_READ_CREDENTIAL_FILE",
                 config.read_credential.c_str(), 1);
        ::setenv("KLINA_HA_WRITE_CREDENTIAL_FILE",
                 config.write_credential.c_str(), 1);
        ::execl(config.daemon_path.c_str(), config.daemon_path.c_str(),
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    return common::Result<void>::Ok();
}

bool IsDaemonRunning(const std::string& socket_path,
                     const std::string& token_path)
{
    const common::Result<std::string> token = ipc::ReadAccessToken(token_path);
    if (!token.ok())
    {
        return false;
    }
    ipc::IpcClient client;
    const bool connected =
        client
            .Connect(socket_path, token.Value(),
                     std::chrono::milliseconds(1500))
            .ok();
    if (connected)
    {
        client.Disconnect();
    }
    return connected;
}

common::Result<void> WaitForDaemon(const std::string& socket_path,
                                   const std::string& token_path,
                                   std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (IsDaemonRunning(socket_path, token_path))
        {
            return common::Result<void>::Ok();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    return common::Result<void>::Err(common::MakeError(
        common::ErrorCode::Timeout,
        "the daemon did not become ready in time"));
}

common::Result<void> WaitForSocketGone(const std::string& socket_path,
                                       std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (::access(socket_path.c_str(), F_OK) != 0)
        {
            return common::Result<void>::Ok();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return common::Result<void>::Err(common::MakeError(
        common::ErrorCode::Timeout, "the old daemon did not stop in time"));
}

std::string TailDaemonLog(const std::string& runtime_dir,
                          std::size_t max_bytes)
{
    const std::string path = runtime_dir + "/daemon.log";
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return {};
    }
    struct stat info
    {
    };
    if (::fstat(fd, &info) != 0 || info.st_size <= 0)
    {
        ::close(fd);
        return {};
    }
    const off_t size = static_cast<off_t>(max_bytes);
    const off_t start = info.st_size > size ? info.st_size - size : 0;
    if (::lseek(fd, start, SEEK_SET) < 0)
    {
        ::close(fd);
        return {};
    }
    std::string tail;
    char buffer[2048];
    while (true)
    {
        const ssize_t received = ::read(fd, buffer, sizeof(buffer));
        if (received <= 0)
        {
            break;
        }
        tail.append(buffer, static_cast<std::size_t>(received));
        if (tail.size() > max_bytes)
        {
            tail.erase(0, tail.size() - max_bytes);
        }
    }
    ::close(fd);
    return tail;
}

} // namespace klina::console
