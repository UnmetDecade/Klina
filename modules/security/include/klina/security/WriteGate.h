#pragma once

#include <mutex>
#include <string>

#include "klina/common/Result.h"

namespace klina::security
{

// Prerequisites for enabling writes to real devices. Every flag is set by the
// composition root from observed state, never by a configuration file alone.
// The gate is fail-closed: a flag that is false keeps every write disabled.
struct WriteGateConfig
{
    // The active home backend really talks to hardware (not the simulator).
    bool real_home_backend = false;
    // The build was compiled with Home Assistant support (KLINA_BUILD_HA=ON).
    bool home_assistant_build = false;
    // Audit and command journal are durable and available.
    bool durable_audit = false;
    bool durable_journal = false;
    // Secrets live in the platform credential store, not in config or the DB.
    bool secure_credential_store = false;
    // Reads use a separate, read-only credential.
    bool separate_read_credential = false;
    // The policy profile is not Demo.
    bool non_demo_policy = false;
    // Emergency stop and permission revocation are live and attached to the
    // dispatch coordinator.
    bool live_emergency_stop = false;
    bool live_revocation = false;
    // Startup reconciliation of the write journals completed without an
    // unresolved or inconsistent entry.
    bool startup_reconciled = false;
};

// Checked twice per command: before the command record is prepared and again
// after the dispatch permit exists, immediately before the handler runs. The
// second check matters because readiness can be revoked while a command is
// queued.
class IWriteGate
{
public:
    virtual ~IWriteGate() = default;

    // Empty reason means open. Any reason closes the gate.
    virtual common::Result<void> Check() const = 0;
    virtual bool IsOpen() const = 0;
};

class RealDeviceWriteGate final : public IWriteGate
{
public:
    explicit RealDeviceWriteGate(WriteGateConfig config)
        : m_Config(config)
    {
    }

    common::Result<void> Check() const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const char* reason = ClosedReason(m_Config);
        if (reason != nullptr)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::WriteGateClosed, reason));
        }
        return common::Result<void>::Ok();
    }

    bool IsOpen() const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return ClosedReason(m_Config) == nullptr;
    }

    // Startup reconciliation reports its outcome here. Passing false closes
    // the gate immediately; passing true does not open it on its own.
    void SetStartupReconciled(bool reconciled)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Config.startup_reconciled = reconciled;
    }

    // Readiness can be withdrawn at runtime (for example credentials become
    // unavailable). Callers that withdraw readiness close the gate at once.
    void SetSecureCredentialStore(bool available)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Config.secure_credential_store = available;
    }

    WriteGateConfig Snapshot() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Config;
    }

private:
    static const char* ClosedReason(const WriteGateConfig& config)
    {
        if (!config.real_home_backend)
        {
            return "write gate: home backend is not a real device backend";
        }
        if (!config.home_assistant_build)
        {
            return "write gate: Home Assistant support is not compiled in";
        }
        if (!config.durable_audit)
        {
            return "write gate: durable audit is unavailable";
        }
        if (!config.durable_journal)
        {
            return "write gate: durable command journal is unavailable";
        }
        if (!config.secure_credential_store)
        {
            return "write gate: secure credential store is unavailable";
        }
        if (!config.separate_read_credential)
        {
            return "write gate: read and write credentials are not separated";
        }
        if (!config.non_demo_policy)
        {
            return "write gate: policy profile is Demo";
        }
        if (!config.live_emergency_stop)
        {
            return "write gate: emergency stop is not attached";
        }
        if (!config.live_revocation)
        {
            return "write gate: permission revocation is not live";
        }
        if (!config.startup_reconciled)
        {
            return "write gate: startup reconciliation has not completed";
        }
        return nullptr;
    }

    mutable std::mutex m_Mutex;
    WriteGateConfig m_Config;
};

} // namespace klina::security
