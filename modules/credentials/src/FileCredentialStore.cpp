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
    // O_NOFOLLOW is defence in depth: the generated name cannot exist, but
    // the flag means even a planted symlink is never followed.
    const int fd = ::open(path.c_str(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                          0600);
    if (fd < 0)
    {
        return common::Result<security::CredentialRef>::Err(
            FileError(common::ErrorCode::Internal,
                      "cannot create a credential file: "
                          + std::string(std::strerror(errno))));
    }
    const auto fail = [&](const char* message) {
        ::close(fd);
        ::unlink(path.c_str());
        return common::Result<security::CredentialRef>::Err(
            FileError(common::ErrorCode::Internal, message));
    };
    std::size_t offset = 0;
    while (offset < secret.size())
    {
        const ssize_t written =
            ::write(fd, secret.data() + offset, secret.size() - offset);
        if (written < 0 && errno == EINTR)
        {
            continue;
        }
        if (written <= 0)
        {
            return fail("cannot write a credential file");
        }
        offset += static_cast<std::size_t>(written);
    }
    // A reference is only handed out once the bytes are durable: fsync
    // success and a successful close are both required.
    if (::fsync(fd) != 0)
    {
        return fail("cannot make the credential file durable");
    }
    if (::close(fd) != 0)
    {
        ::unlink(path.c_str());
        return common::Result<security::CredentialRef>::Err(
            FileError(common::ErrorCode::Internal,
                      "cannot close the credential file"));
    }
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
    // Validate the object that is actually read. Opening first with
    // O_NOFOLLOW and checking fstat on the same descriptor removes the
    // lstat-then-open race in which a regular file is swapped for a symlink.
    const int fd = ::open(credential.id.c_str(),
                          O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
    {
        const common::ErrorCode code = errno == ENOENT
            ? common::ErrorCode::NotFound
            : (errno == ELOOP ? common::ErrorCode::PermissionDenied
                              : common::ErrorCode::Unavailable);
        return common::Result<std::string>::Err(
            FileError(code, "cannot open the credential file"));
    }
    struct stat info
    {
    };
    if (::fstat(fd, &info) != 0)
    {
        ::close(fd);
        return common::Result<std::string>::Err(
            FileError(common::ErrorCode::Unavailable,
                      "cannot inspect the credential file"));
    }
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid()
        || (info.st_mode & 077) != 0)
    {
        ::close(fd);
        return common::Result<std::string>::Err(
            FileError(common::ErrorCode::PermissionDenied,
                      "credential file must be a 0600 regular file owned by "
                      "the current user"));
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
