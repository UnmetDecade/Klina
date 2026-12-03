#pragma once

#include <string>

#include "klina/security/Credential.h"

namespace klina::credentials
{

// Used on platforms without a supported credential store. Every operation
// fails closed, so the write gate can never treat it as secure.
class UnavailableCredentialStore final : public security::ICredentialStore
{
public:
    common::Result<security::CredentialRef> Store(
        std::string_view) override
    {
        return common::Result<security::CredentialRef>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "no secure credential store on this platform"));
    }

    common::Result<std::string> Resolve(
        const security::CredentialRef&) override
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "no secure credential store on this platform"));
    }

    common::Result<void> Erase(const security::CredentialRef&) override
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "no secure credential store on this platform"));
    }

    bool IsSecure() const override { return false; }
    bool IsAvailable() const override { return false; }
};

} // namespace klina::credentials
