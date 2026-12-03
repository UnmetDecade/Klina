#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "klina/domain/ids.h"

namespace klina::security
{

// Permission versions are monotonic per principal. Revoke() increments the
// version and marks the principal revoked; an in-flight permit carrying the
// old version can no longer pass TryBeginSend.
class IPermissionRevocation
{
public:
    virtual ~IPermissionRevocation() = default;

    virtual bool IsRevoked(domain::PrincipalId principal_id) const = 0;
    virtual std::uint64_t Version(domain::PrincipalId principal_id) const = 0;
    virtual void Revoke(domain::PrincipalId principal_id) = 0;
    virtual void Restore(domain::PrincipalId principal_id) = 0;
};

class PermissionRevocationRegistry final : public IPermissionRevocation
{
public:
    bool IsRevoked(domain::PrincipalId principal_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Revoked.count(principal_id) != 0;
    }

    std::uint64_t Version(domain::PrincipalId principal_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Versions.find(principal_id);
        return it == m_Versions.end() ? 1 : it->second;
    }

    void Revoke(domain::PrincipalId principal_id) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Revoked.insert(principal_id);
        std::uint64_t& version = m_Versions[principal_id];
        if (version == 0)
        {
            version = 1;
        }
        ++version;
    }

    void Restore(domain::PrincipalId principal_id) override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Revoked.erase(principal_id);
        // The version stays bumped: restored access requires a fresh
        // Principal snapshot, not a stale one retained by an old turn.
        if (m_Versions.count(principal_id) == 0)
        {
            m_Versions[principal_id] = 1;
        }
    }

private:
    mutable std::mutex m_Mutex;
    std::unordered_map<domain::PrincipalId, std::uint64_t> m_Versions;
    std::unordered_set<domain::PrincipalId> m_Revoked;
};

} // namespace klina::security
