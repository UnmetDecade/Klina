#include "klina/credentials/FileCredentialStore.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>

#include "klina/common/Uuid.h"

namespace klina::credentials
{

namespace
{

common::Error FileError(common::ErrorCode code, const std::string& message)
{
    return common::MakeError(code, message);
}

bool StatPath(const std::string& path, struct stat* info)
{
    return ::lstat(path.c_str(), info) == 0;
}

} // namespace

FileCredentialStore::FileCredentialStore(std::string directory)
    : m_Directory(std::move(directory))
{
}

bool FileCredentialStore::OwnsReference(const std::string& path) const
{
    if (m_Directory.empty() || path.empty())
    {
        return false;
    }
    const std::string prefix = m_Directory + "/";
    if (path.compare(0, prefix.size(), prefix) != 0)
    {
        return false;
    }
    const std::string name = path.substr(prefix.size());
    return !name.empty() && name.find('/') == std::string::npos
        && name != "." && name != "..";
}

common::Result<security::CredentialRef> FileCredentialStore::Store(
    std::string_view secret)
{
    if (secret.empty())
    {
        return common::Result<security::CredentialRef>::Err(
            FileError(common::ErrorCode::InvalidArgument,
                      "credential secret is empty"));
    }
    if (!IsAvailable())
    {
        return common::Result<security::CredentialRef>::Err(
            FileError(common::ErrorCode::Unavailable,
                      "credential directory is not usable"));
    }
    const std::string path = m_Directory + "/credential-"
        + common::Uuid::Generate().ToString();
    const int fd = ::open(path.c_str(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return common::Result<security::CredentialRef>::Err(
            FileError(common::ErrorCode::Internal,
                      "cannot create a credential file: "
                          + std::string(std::strerror(errno))));
    }
    std::size_t offset = 0;
    while (offset < secret.size())
    {
        const ssize_t written =
            ::write(fd, secret.data() + offset, secret.size() - offset);
        if (written <= 0)
        {
            ::close(fd);
            ::unlink(path.c_str());
            return common::Result<security::CredentialRef>::Err(
                FileError(common::ErrorCode::Internal,
                          "cannot write a credential file"));
        }
        offset += static_cast<std::size_t>(written);
    }
    ::close(fd);
    return common::Result<security::CredentialRef>::Ok(
        security::CredentialRef{path});
}

common::Result<std::string> FileCredentialStore::Resolve(
    const security::CredentialRef& credential)
{
    if (!OwnsReference(credential.id))
    {
        return common::Result<std::string>::Err(
            FileError(common::ErrorCode::InvalidArgument,
                      "credential reference is outside the runtime directory"));
    }
    struct stat info
    {
    };
    if (!StatPath(credential.id, &info))
    {
        return common::Result<std::string>::Err(
            FileError(common::ErrorCode::NotFound,
                      "credential file is missing"));
    }
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid()
        || (info.st_mode & 077) != 0)
    {
        return common::Result<std::string>::Err(
            FileError(common::ErrorCode::PermissionDenied,
                      "credential file must be a 0600 regular file owned by "
                      "the current user"));
    }
    const int fd = ::open(credential.id.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return common::Result<std::string>::Err(
            FileError(common::ErrorCode::Unavailable,
                      "cannot open the credential file"));
    }
    std::string secret;
    char buffer[1024];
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
            return common::Result<std::string>::Err(
                FileError(common::ErrorCode::Internal,
                          "cannot read the credential file"));
        }
        if (received == 0)
        {
            break;
        }
        secret.append(buffer, static_cast<std::size_t>(received));
        if (secret.size() > 64 * 1024)
        {
            ::close(fd);
            return common::Result<std::string>::Err(
                FileError(common::ErrorCode::InvalidArgument,
                          "credential file is unreasonably large"));
        }
    }
    ::close(fd);
    if (secret.empty())
    {
        return common::Result<std::string>::Err(
            FileError(common::ErrorCode::InvalidArgument,
                      "credential file is empty"));
    }
    return common::Result<std::string>::Ok(std::move(secret));
}

common::Result<void> FileCredentialStore::Erase(
    const security::CredentialRef& credential)
{
    if (credential.id.empty())
    {
        return common::Result<void>::Ok();
    }
    if (!OwnsReference(credential.id))
    {
        return common::Result<void>::Err(
            FileError(common::ErrorCode::InvalidArgument,
                      "credential reference is outside the runtime directory"));
    }
    if (::unlink(credential.id.c_str()) != 0 && errno != ENOENT)
    {
        return common::Result<void>::Err(
            FileError(common::ErrorCode::Internal,
                      "cannot erase the credential file"));
    }
    return common::Result<void>::Ok();
}

bool FileCredentialStore::IsSecure() const
{
    struct stat info
    {
    };
    if (!StatPath(m_Directory, &info) || !S_ISDIR(info.st_mode))
    {
        return false;
    }
    return info.st_uid == ::geteuid() && (info.st_mode & 077) == 0;
}

bool FileCredentialStore::IsAvailable() const
{
    struct stat info
    {
    };
    if (!StatPath(m_Directory, &info) || !S_ISDIR(info.st_mode))
    {
        return false;
    }
    return ::access(m_Directory.c_str(), R_OK | W_OK | X_OK) == 0;
}

} // namespace klina::credentials
