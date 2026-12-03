#include "klina/console/HomeConnection.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/credentials/FileCredentialStore.h"

namespace klina::console
{

namespace
{

using common::JsonValue;

constexpr const char* kConfigFile = "ha-connection.json";
constexpr std::size_t kMaxConfigBytes = 64 * 1024;

std::string ConfigPath(const std::string& runtime_dir)
{
    return runtime_dir + "/" + kConfigFile;
}

bool HasControlOrSpace(const std::string& text)
{
    for (const char character : text)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        if (value <= 0x20 || value == 0x7f)
        {
            return true;
        }
    }
    return false;
}

common::Result<void> WritePrivateFile(const std::string& path,
                                      const std::string& contents)
{
    const std::string temporary = path + ".tmp";
    ::unlink(temporary.c_str());
    const int fd = ::open(temporary.c_str(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "cannot create the console config: "
                + std::string(std::strerror(errno))));
    }
    std::size_t offset = 0;
    while (offset < contents.size())
    {
        const ssize_t written =
            ::write(fd, contents.data() + offset, contents.size() - offset);
        if (written <= 0)
        {
            ::close(fd);
            ::unlink(temporary.c_str());
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Internal, "cannot write the console config"));
        }
        offset += static_cast<std::size_t>(written);
    }
    ::fsync(fd);
    ::close(fd);
    if (::rename(temporary.c_str(), path.c_str()) != 0)
    {
        ::unlink(temporary.c_str());
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal, "cannot replace the console config"));
    }
    return common::Result<void>::Ok();
}

} // namespace

bool HomeConnectionConfig::IsValid() const
{
    return !url.empty() && !read_credential.empty()
        && !write_credential.empty();
}

common::Result<void> EnsurePrivateDirectory(const std::string& path)
{
    if (path.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "runtime directory is empty"));
    }
    std::error_code error;
    std::filesystem::create_directories(path, error);
    if (error)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "cannot create the runtime directory: " + error.message()));
    }
    if (::chmod(path.c_str(), 0700) != 0)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::PermissionDenied,
            "cannot make the runtime directory owner-only"));
    }
    return common::Result<void>::Ok();
}

bool ValidateHomeAssistantUrl(const std::string& url, std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error != nullptr)
        {
            *error = message;
        }
        return false;
    };
    if (url.size() < 8 || url.size() > 2048)
    {
        return fail("URL length is invalid");
    }
    if (HasControlOrSpace(url))
    {
        return fail("URL must not contain spaces");
    }
    std::size_t scheme_length = 0;
    if (url.rfind("http://", 0) == 0)
    {
        scheme_length = 7;
    }
    else if (url.rfind("https://", 0) == 0)
    {
        scheme_length = 8;
    }
    else
    {
        return fail("URL must start with http:// or https://");
    }
    if (url.find('#') != std::string::npos)
    {
        return fail("URL must not contain a fragment");
    }
    const std::string remainder = url.substr(scheme_length);
    const std::size_t host_end = remainder.find_first_of("/:?");
    const std::string host = remainder.substr(0, host_end);
    if (host.empty())
    {
        return fail("URL must include a host");
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

common::Result<HomeConnectionConfig> LoadHomeConnection(
    const std::string& runtime_dir)
{
    const std::string path = ConfigPath(runtime_dir);
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return common::Result<HomeConnectionConfig>::Err(common::MakeError(
            common::ErrorCode::NotFound,
            "no saved Home Assistant connection"));
    }
    std::string contents;
    char buffer[4096];
    while (true)
    {
        const ssize_t received = ::read(fd, buffer, sizeof(buffer));
        if (received < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            ::close(fd);
            return common::Result<HomeConnectionConfig>::Err(
                common::MakeError(common::ErrorCode::Internal,
                                  "cannot read the console config"));
        }
        if (received == 0)
        {
            break;
        }
        contents.append(buffer, static_cast<std::size_t>(received));
        if (contents.size() > kMaxConfigBytes)
        {
            ::close(fd);
            return common::Result<HomeConnectionConfig>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "console config is too large"));
        }
    }
    ::close(fd);
    JsonValue document;
    if (!JsonValue::TryParse(contents, document) || !document.IsObject())
    {
        return common::Result<HomeConnectionConfig>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "console config is malformed"));
    }
    HomeConnectionConfig config;
    config.url = document.StringOr("url", std::string());
    config.read_credential =
        document.StringOr("read_credential", std::string());
    config.write_credential =
        document.StringOr("write_credential", std::string());
    if (!config.IsValid())
    {
        return common::Result<HomeConnectionConfig>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "console config is incomplete"));
    }
    return common::Result<HomeConnectionConfig>::Ok(std::move(config));
}

common::Result<HomeCredentials> StoreHomeCredentials(
    const std::string& runtime_dir, const std::string& token)
{
    if (token.empty() || token.size() > 4096 || HasControlOrSpace(token))
    {
        return common::Result<HomeCredentials>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "token is empty, too long, or contains whitespace"));
    }
    const common::Result<void> directory =
        EnsurePrivateDirectory(runtime_dir);
    if (!directory.ok())
    {
        return common::Result<HomeCredentials>::Err(directory.GetError());
    }
    credentials::FileCredentialStore store(runtime_dir);
    const auto read_credential = store.Store(token);
    if (!read_credential.ok())
    {
        return common::Result<HomeCredentials>::Err(
            read_credential.GetError());
    }
    const auto write_credential = store.Store(token);
    if (!write_credential.ok())
    {
        static_cast<void>(store.Erase(read_credential.Value()));
        return common::Result<HomeCredentials>::Err(
            write_credential.GetError());
    }
    HomeCredentials credentials;
    credentials.read_credential = read_credential.Value().id;
    credentials.write_credential = write_credential.Value().id;
    return common::Result<HomeCredentials>::Ok(std::move(credentials));
}

common::Result<void> EraseHomeCredentials(
    const std::string& runtime_dir, const HomeCredentials& credentials)
{
    credentials::FileCredentialStore store(runtime_dir);
    static_cast<void>(store.Erase(
        security::CredentialRef{credentials.read_credential}));
    static_cast<void>(store.Erase(
        security::CredentialRef{credentials.write_credential}));
    return common::Result<void>::Ok();
}

common::Result<void> WriteHomeConnectionFile(
    const std::string& runtime_dir, const std::string& url,
    const HomeCredentials& credentials)
{
    std::string url_error;
    if (!ValidateHomeAssistantUrl(url, &url_error))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument, url_error));
    }
    if (credentials.read_credential.empty()
        || credentials.write_credential.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "credential references are empty"));
    }
    const common::Result<void> directory =
        EnsurePrivateDirectory(runtime_dir);
    if (!directory.ok())
    {
        return common::Result<void>::Err(directory.GetError());
    }
    JsonValue::Object object{
        {"url", JsonValue(url)},
        {"read_credential", JsonValue(credentials.read_credential)},
        {"write_credential", JsonValue(credentials.write_credential)},
        {"created_at_ms", JsonValue(common::UnixMillis(common::Now()))},
    };
    return WritePrivateFile(ConfigPath(runtime_dir),
                            JsonValue(std::move(object)).Dump());
}

common::Result<HomeConnectionConfig> SaveHomeConnection(
    const std::string& runtime_dir, const std::string& url,
    const std::string& token)
{
    std::string url_error;
    if (!ValidateHomeAssistantUrl(url, &url_error))
    {
        return common::Result<HomeConnectionConfig>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, url_error));
    }
    const auto previous = LoadHomeConnection(runtime_dir);
    const auto stored = StoreHomeCredentials(runtime_dir, token);
    if (!stored.ok())
    {
        return common::Result<HomeConnectionConfig>::Err(
            stored.GetError());
    }
    const common::Result<void> written =
        WriteHomeConnectionFile(runtime_dir, url, stored.Value());
    if (!written.ok())
    {
        static_cast<void>(
            EraseHomeCredentials(runtime_dir, stored.Value()));
        return common::Result<HomeConnectionConfig>::Err(written.GetError());
    }
    if (previous.ok())
    {
        static_cast<void>(EraseHomeCredentials(
            runtime_dir,
            HomeCredentials{previous.Value().read_credential,
                            previous.Value().write_credential}));
    }
    HomeConnectionConfig config;
    config.url = url;
    config.read_credential = stored.Value().read_credential;
    config.write_credential = stored.Value().write_credential;
    return common::Result<HomeConnectionConfig>::Ok(std::move(config));
}

} // namespace klina::console
