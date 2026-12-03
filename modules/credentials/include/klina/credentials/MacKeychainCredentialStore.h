#pragma once

#include "klina/security/Credential.h"

namespace klina::credentials
{

// macOS Keychain implementation. Secrets live in a generic-password item
// accessible only when the device is unlocked and are never mirrored into
// configuration, the database, audit rows, logs or model context.
//
// Store() returns an opaque account name. Resolve() is intended for the
// transport adapter only; callers must not log or persist the result.
class MacKeychainCredentialStore final : public security::ICredentialStore
{
public:
    static constexpr const char* kService = "com.klina.credentials";

    common::Result<security::CredentialRef> Store(
        std::string_view secret) override;

    common::Result<std::string> Resolve(
        const security::CredentialRef& credential) override;

    common::Result<void> Erase(
        const security::CredentialRef& credential) override;

    bool IsSecure() const override { return true; }
    bool IsAvailable() const override;
};

} // namespace klina::credentials
