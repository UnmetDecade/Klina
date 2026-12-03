#pragma once

#include <string>

#include "klina/security/Credential.h"

namespace klina::credentials
{

// Owner-only credential files inside the daemon runtime directory. This is an
// explicit alternative to the platform keychain for machines where reading a
// keychain item from a second local binary triggers an interactive prompt.
//
// Security rules, all enforced here:
//  * the directory must exist, be owned by the current user and not be
//    group/world accessible (0700);
//  * a reference is an absolute path directly inside that directory;
//  * the file must be a regular file (no symlinks), owned by the current user,
//    with no group/world permission bits (0600).
//
// The secret never enters configuration, the database, logs or model context.
class FileCredentialStore final : public security::ICredentialStore
{
public:
    explicit FileCredentialStore(std::string directory);

    common::Result<security::CredentialRef> Store(
        std::string_view secret) override;
    common::Result<std::string> Resolve(
        const security::CredentialRef& credential) override;
    common::Result<void> Erase(
        const security::CredentialRef& credential) override;

    bool IsSecure() const override;
    bool IsAvailable() const override;

private:
    bool OwnsReference(const std::string& path) const;
    std::string m_Directory;
};

} // namespace klina::credentials
