#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

#include "klina/security/DispatchCoordinator.h"

namespace klina::security
{

class IEmergencyStop
{
public:
    virtual ~IEmergencyStop() = default;

    virtual bool IsStopped() const = 0;
    virtual void Stop() = 0;
    virtual void Resume() = 0;
    virtual std::uint64_t Generation() const = 0;
};

// Emergency stop is a process-wide barrier, not a per-turn flag. Stop() first
// closes the dispatch coordinator, then records the stopped state; no new
// permit can become sendable while stopped.
class EmergencyStopController final : public IEmergencyStop
{
public:
    void Attach(IDispatchCoordinator* coordinator)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Coordinator = coordinator;
    }

    void Detach(IDispatchCoordinator* coordinator)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Coordinator == coordinator)
        {
            m_Coordinator = nullptr;
        }
    }

    bool IsStopped() const override
    {
        return m_Stopped.load(std::memory_order_acquire);
    }

    void Stop() override
    {
        if (m_Stopped.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        m_Generation.fetch_add(1, std::memory_order_acq_rel);
        IDispatchCoordinator* coordinator = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            coordinator = m_Coordinator;
        }
        if (coordinator != nullptr)
        {
            coordinator->CloseAndRevoke();
        }
    }

    // Clears the stopped flag only. Dispatch stays closed until an explicit
    // coordinator Reopen(), so recovery is never implicit.
    void Resume() override
    {
        m_Stopped.store(false, std::memory_order_release);
        m_Generation.fetch_add(1, std::memory_order_acq_rel);
    }

    std::uint64_t Generation() const override
    {
        return m_Generation.load(std::memory_order_acquire);
    }

private:
    std::atomic<bool> m_Stopped{false};
    std::atomic<std::uint64_t> m_Generation{0};
    mutable std::mutex m_Mutex;
    IDispatchCoordinator* m_Coordinator = nullptr;
};

} // namespace klina::security
