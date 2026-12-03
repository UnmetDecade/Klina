#pragma once

#include <sstream>
#include <string_view>

namespace klina::common
{

enum class LogLevel
{
    Debug = 0,
    Info,
    Warn,
    Error,
};

void SetLogLevel(LogLevel level);
LogLevel GetLogLevel();

// Thread-safe, line-oriented log sink. The default sink writes to stderr; a
// structured sink can replace it when the daemon owns logging.
void Log(LogLevel level, std::string_view message);

} // namespace klina::common

// Stream-style macros kept compatible with the legacy engine/Core/Log.h call
// sites. New code may call klina::common::Log directly.
#define KLINA_LOG_AT(level, message)                       \
    do                                                     \
    {                                                      \
        std::ostringstream klina_log_stream;               \
        klina_log_stream << message;                       \
        ::klina::common::Log(level, klina_log_stream.str()); \
    } while (false)

#define LOG_INFO(message) KLINA_LOG_AT(::klina::common::LogLevel::Info, message)
#define LOG_WARN(message) KLINA_LOG_AT(::klina::common::LogLevel::Warn, message)
#define LOG_ERROR(message) KLINA_LOG_AT(::klina::common::LogLevel::Error, message)
#define LOG_DEBUG(message) KLINA_LOG_AT(::klina::common::LogLevel::Debug, message)
