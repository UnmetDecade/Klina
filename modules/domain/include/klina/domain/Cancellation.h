#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

namespace klina::domain
{

// Cooperative cancellation for one task/turn. It carries no authority and
// proves nothing about side effects: a requested cancellation means "stop
// before the next step", never "the remote action was undone".
//
// Handlers receive it through TaskContext. A handler that can interrupt a
// network wait should poll it (or use SleepFor) between sends/polls and, when
// cancellation arrives after a write may have left the process, report
// bytes_written=true with a non-provable failure so the executor records
// UnknownOutcome. A handler that cannot cancel the in-flight call must let it
// finish and then stop; it must not pretend the effect was rolled back.
class CancellationToken
{
public:
    using Clock = std::chrono::steady_clock;

    CancellationToken()
        : m_State(std::make_shared<State>())
    {
    }

    void Request() noexcept
    {
        m_State->requested.store(true, std::memory_order_release);
    }

    bool IsCancellationRequested() const noexcept
    {
        return m_State->requested.load(std::memory_order_acquire);
    }

    // Optional wall-clock bound for the whole operation. Zero means none.
    void SetDeadline(Clock::time_point deadline) noexcept
    {
        m_State->deadline_ns.store(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                deadline.time_since_epoch())
                .count(),
            std::memory_order_release);
    }

    bool HasDeadline() const noexcept
    {
        return m_State->deadline_ns.load(std::memory_order_acquire) != 0;
    }

    bool IsDeadlineExceeded() const noexcept
    {
        const std::int64_t deadline =
            m_State->deadline_ns.load(std::memory_order_acquire);
        if (deadline == 0)
        {
            return false;
        }
        return Clock::now().time_since_epoch()
            >= std::chrono::nanoseconds(deadline);
    }

    // True when the caller should stop before the next step.
    bool StopRequested() const noexcept
    {
        return IsCancellationRequested() || IsDeadlineExceeded();
    }

    // Sleeps up to `duration` in short slices, returning early when
    // cancellation is requested. Returns true when the wait was cut short.
    bool SleepFor(std::chrono::milliseconds duration) const
    {
        constexpr auto kSlice = std::chrono::milliseconds(50);
        auto remaining = duration;
        while (remaining > std::chrono::milliseconds(0))
        {
            if (IsCancellationRequested())
            {
                return true;
            }
            const auto slice = remaining < kSlice ? remaining : kSlice;
            std::this_thread::sleep_for(slice);
            remaining -= slice;
        }
        return IsCancellationRequested();
    }

private:
    struct State
    {
        std::atomic<bool> requested{false};
        std::atomic<std::int64_t> deadline_ns{0};
    };

    std::shared_ptr<State> m_State;
};

} // namespace klina::domain
