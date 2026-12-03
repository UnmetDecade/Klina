#include "klina/ipc/RuntimePaths.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "klina/common/Error.h"
#include "klina/common/Uuid.h"

namespace klina::ipc
{

namespace
{

using common::ErrorCode;
using common::MakeError;

std::string Environment(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

std::string HomeDirectory()
{
    const std::string home = Environment("HOME");
    return home.empty() ? std::string("/tmp") : home;
}

std::string Trim(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

} // namespace

RuntimePaths ResolveRuntimePaths()
{
    RuntimePaths paths;
    const std::string override_dir = Environment("KLINA_RUNTIME_DIR");
    if (!override_dir.empty())
    {
        paths.directory = override_dir;
    }
#if defined(__APPLE__)
    else
    {
        paths.directory = HomeDirectory()
            + "/Library/Application Support/Klina/run";
    }
#else
    else
    {
        const std::string xdg = Environment("XDG_RUNTIME_DIR");
        paths.directory =
            xdg.empty() ? HomeDirectory() + "/.klina/run" : xdg + "/klina";
    }
#endif
    paths.socket_path = paths.directory + "/daemon.sock";
    paths.device_socket_path = paths.directory + "/agent-device.sock";
    paths.token_path = paths.directory + "/daemon.token";
    return paths;
}

common::Result<void> EnsureRuntimeDirectory(const RuntimePaths& paths)
{
    if (paths.directory.empty())
    {
        return common::Result<void>::Err(
            MakeError(ErrorCode::InvalidArgument,
                      "runtime directory is not configured"));
    }
    std::error_code error;
    std::filesystem::create_directories(paths.directory, error);
    if (error)
    {
        return common::Result<void>::Err(MakeError(
            ErrorCode::Internal,
            "cannot create runtime directory: " + error.message()));
    }
    // Owner-only. Best effort; the token file has its own 0600 mode.
    ::chmod(paths.directory.c_str(), 0700);
    return common::Result<void>::Ok();
}

common::Result<std::string> ReadAccessToken(const std::string& token_path)
{
    if (token_path.empty())
    {
        return common::Result<std::string>::Err(
            MakeError(ErrorCode::InvalidArgument, "token path is empty"));
    }
    std::ifstream input(token_path, std::ios::binary);
    if (!input)
    {
        return common::Result<std::string>::Err(
            MakeError(ErrorCode::NotFound, "daemon access token is missing"));
    }
    std::string token;
    std::getline(input, token);
    token = Trim(token);
    if (token.empty() || token.size() > 128)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "daemon access token is malformed"));
    }
    return common::Result<std::string>::Ok(std::move(token));
}

common::Result<std::string> EnsureAccessToken(const std::string& token_path)
{
    const common::Result<std::string> existing = ReadAccessToken(token_path);
    if (existing.ok())
    {
        return existing;
    }
    if (token_path.empty())
    {
        return common::Result<std::string>::Err(
            MakeError(ErrorCode::InvalidArgument, "token path is empty"));
    }

    const std::string token = common::Uuid::Generate().ToString();
    const std::string temporary =
        token_path + ".tmp." + std::to_string(::getpid());
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::Internal, "cannot create the daemon access token"));
    }
    const std::string line = token + "\n";
    std::size_t written = 0;
    while (written < line.size())
    {
        const ssize_t result = ::write(fd, line.data() + written,
                                       line.size() - written);
        if (result <= 0)
        {
            ::close(fd);
            ::unlink(temporary.c_str());
            return common::Result<std::string>::Err(MakeError(
                ErrorCode::Internal, "cannot write the daemon access token"));
        }
        written += static_cast<std::size_t>(result);
    }
    ::close(fd);
    if (::rename(temporary.c_str(), token_path.c_str()) != 0)
    {
        ::unlink(temporary.c_str());
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::Internal, "cannot publish the daemon access token"));
    }
    ::chmod(token_path.c_str(), 0600);
    return common::Result<std::string>::Ok(token);
}

common::Result<void> RemoveSocketFile(const std::string& socket_path)
{
    if (socket_path.empty())
    {
        return common::Result<void>::Err(
            MakeError(ErrorCode::InvalidArgument, "socket path is empty"));
    }
    std::error_code error;
    std::filesystem::remove(socket_path, error);
    if (error)
    {
        return common::Result<void>::Err(MakeError(
            ErrorCode::Internal,
            "cannot remove stale socket: " + error.message()));
    }
    return common::Result<void>::Ok();
}

} // namespace klina::ipc
