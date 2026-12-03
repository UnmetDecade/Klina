#pragma once

#include <string>
#include <string_view>

#include "klina/common/Result.h"

namespace klina::security
{

// Opaque handle to a secret held by the platform credential store. It is not
// a secret, but it is still never written to logs, audit rows, model context
// or the database. Configuration and tool schemas may carry the ref only.
struct CredentialRef
{
    std::string id;

    bool IsValid() const { return !id.empty(); }
};

// Platform implementations (macOS Keychain, Linux Secret Service, Windows
// Credential Manager) sit behind this contract. No module stores plaintext
// credentials.
//
// Resolve() is for transport adapters at the moment of use. Callers must never
// log, persist, speak or pass the returned secret to a model.
class ICredentialStore
{
public:
    virtual ~ICredentialStore() = default;

    // Stores a secret and returns its opaque reference. The secret is never
    // echoed back through the reference.
    virtual common::Result<CredentialRef> Store(
        std::string_view secret) = 0;

    // Returns the secret to the trusted adapter. Errors must not include the
    // secret or a truncated form of it.
    virtual common::Result<std::string> Resolve(
        const CredentialRef& credential) = 0;

    // Idempotent: erasing an unknown or already-erased ref succeeds.
    virtual common::Result<void> Erase(const CredentialRef& credential) = 0;

    // Capability queries used by the real-device write gate. A store that is
    // not secure can never open it.
    virtual bool IsSecure() const = 0;
    virtual bool IsAvailable() const = 0;
};

} // namespace klina::security
