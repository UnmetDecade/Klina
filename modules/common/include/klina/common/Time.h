#pragma once

#include <chrono>
#include <cstdint>

namespace klina::common
{

using Timestamp = std::chrono::system_clock::time_point;

inline Timestamp Now()
{
    return std::chrono::system_clock::now();
}

inline std::int64_t UnixMillis(Timestamp time)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}

} // namespace klina::common
