#include "klina/common/Log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace klina::common
{
namespace
{

std::atomic<LogLevel> g_level{LogLevel::Info};
std::mutex g_sink_mutex;

const char* LevelName(LogLevel level)
{
    switch (level)
    {
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Warn:
        return "WARN";
    case LogLevel::Error:
        return "ERROR";
    }
    return "INFO";
}

} // namespace

void SetLogLevel(LogLevel level)
{
    g_level.store(level, std::memory_order_relaxed);
}

LogLevel GetLogLevel()
{
    return g_level.load(std::memory_order_relaxed);
}

void Log(LogLevel level, std::string_view message)
{
    if (static_cast<int>(level) < static_cast<int>(GetLogLevel()))
        return;

    // A wall-clock stamp makes voice latency measurable from the log alone:
    // "thinking" to "TTS ready" and "speaking" to "idle" are the two numbers
    // that matter in a hands-free conversation.
    const std::chrono::system_clock::time_point now =
        std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch())
                            .count()
        % 1000;
    std::tm local = {};
    localtime_r(&seconds, &local);

    std::lock_guard<std::mutex> lock(g_sink_mutex);
    std::fprintf(stderr, "[%02d:%02d:%02d.%03ld] [%s] %.*s\n", local.tm_hour,
                 local.tm_min, local.tm_sec, static_cast<long>(millis),
                 LevelName(level), static_cast<int>(message.size()),
                 message.data());
}

} // namespace klina::common
