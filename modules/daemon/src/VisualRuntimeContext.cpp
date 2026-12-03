#include "klina/daemon/VisualRuntimeContext.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>

#include "klina/common/Json.h"

namespace klina::daemon
{

namespace
{

constexpr std::size_t kMaxContextBytes = 16u * 1024u;
constexpr double kHeartbeatTimeoutSeconds = 30.0;

double WallNowSeconds()
{
    return std::chrono::duration<double>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string Sanitize(const std::string& text, std::size_t limit)
{
    std::string out;
    out.reserve(std::min(text.size(), limit));
    for (const unsigned char ch : text)
    {
        if (out.size() >= limit)
        {
            break;
        }
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch < 0x20 || ch == 0x7f)
        {
            out.push_back(' ');
        }
        else
        {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

std::string NumberText(double value)
{
    std::ostringstream out;
    out << value;
    return out.str();
}

std::string FormatUnavailable(const std::string& reason)
{
    return "<visual_runtime>\nstatus: unavailable\nreason: "
        + Sanitize(reason, 200) + "\n</visual_runtime>\n";
}

bool ProcessAlive(long long pid)
{
    if (pid <= 0)
    {
        return false;
    }
    if (pid > static_cast<long long>(std::numeric_limits<pid_t>::max()))
    {
        return false;
    }
    errno = 0;
    if (kill(static_cast<pid_t>(pid), 0) == 0)
    {
        return true;
    }
    // A live process owned by another user is still alive; only ESRCH means
    // there is no process with that id.
    return errno == EPERM;
}

std::string FormatFacts(const common::JsonValue& root, bool stale,
                        const std::string& stale_reason)
{
    const auto string_or = [&root](const char* key) {
        return root.StringOr(key, std::string());
    };
    const auto number_or = [&root](const char* key, double fallback) {
        const common::JsonValue* value = root.Find(key);
        return value != nullptr && value->IsNumber()
            ? value->AsDouble(fallback) : fallback;
    };
    const common::JsonValue* display = root.Find("display");
    const common::JsonValue* capabilities = root.Find("capabilities");
    const common::JsonValue* active = root.Find("active_display");

    std::ostringstream out;
    out << "<visual_runtime>\n";
    out << "schema: " << Sanitize(string_or("schema"), 64) << "\n";
    out << "context_id: " << Sanitize(string_or("context_id"), 96) << "\n";
    out << "revision: " << NumberText(number_or("revision", 0.0)) << "\n";
    out << "measured_at: " << Sanitize(string_or("measured_at"), 64) << "\n";
    out << "heartbeat_at: " << Sanitize(string_or("heartbeat_at"), 64) << "\n";
    out << "source: " << Sanitize(string_or("source"), 32) << "\n";
    out << "desktop_pid: " << NumberText(number_or("desktop_pid", 0.0)) << "\n";
    out << "status: " << (stale ? "stale" : "available") << "\n";
    if (stale && !stale_reason.empty())
    {
        out << "stale_reason: " << Sanitize(stale_reason, 120) << "\n";
    }

    if (display != nullptr && display->IsObject())
    {
        const common::JsonValue* viewport = display->Find("viewport_css");
        if (viewport != nullptr && viewport->IsObject())
        {
            const double width = viewport->IntOr("width", 0);
            const double height = viewport->IntOr("height", 0);
            if (width > 0.0 && height > 0.0)
            {
                out << "viewport_css: " << NumberText(width) << "x"
                    << NumberText(height) << "\n";
            }
            else
            {
                out << "viewport_css: not_measured\n";
            }
        }
        else
        {
            out << "viewport_css: not_measured\n";
        }
        const double dpr = display->Find("device_pixel_ratio") != nullptr
            ? display->Find("device_pixel_ratio")->AsDouble(0.0) : 0.0;
        if (dpr > 0.0)
        {
            out << "device_pixel_ratio: " << NumberText(dpr) << "\n";
        }
        else
        {
            out << "device_pixel_ratio: not_measured\n";
        }
        out << "orientation: "
            << Sanitize(display->StringOr("orientation", "unknown"), 16)
            << "\n";
        out << "backend: " << Sanitize(display->StringOr("backend", "none"), 48)
            << "\n";
        out << "window_state: "
            << Sanitize(display->StringOr("window_state", "unknown"), 32)
            << "\n";
    }
    else
    {
        out << "viewport_css: unavailable\n";
        out << "device_pixel_ratio: unavailable\n";
        out << "orientation: unknown\n";
        out << "backend: none\n";
    }

    if (capabilities != nullptr && capabilities->IsObject())
    {
        const common::JsonValue* apis = capabilities->Find("render_apis");
        std::string joined;
        if (apis != nullptr && apis->IsArray())
        {
            for (const common::JsonValue& item : apis->Items())
            {
                if (!item.IsString())
                {
                    continue;
                }
                if (!joined.empty())
                {
                    joined += " ";
                }
                joined += Sanitize(item.AsString(), 32);
                if (joined.size() >= 256)
                {
                    break;
                }
            }
        }
        out << "render_apis: " << (joined.empty() ? "unknown" : joined)
            << "\n";
    }

    if (active != nullptr && active->IsObject())
    {
        out << "active_display: "
            << Sanitize(active->StringOr("artifact_id", ""), 80)
            << " version "
            << Sanitize(active->StringOr("artifact_version", ""), 40)
            << " state " << Sanitize(active->StringOr("state", ""), 32)
            << " first_frame "
            << (active->BoolOr("real_first_frame", false) ? "true" : "false")
            << "\n";
        // Facts about the previous/current display. They are measurements the
        // desktop recorded, not a promise that this turn can inspect the page
        // synchronously; the prompt text keeps that boundary explicit.
        const auto active_number = [&active](const char* key) {
            const common::JsonValue* value = active->Find(key);
            return value != nullptr && value->IsNumber()
                ? NumberText(value->AsDouble(0.0)) : std::string("unknown");
        };
        out << "last_display: load_ms " << Sanitize(active_number("load_ms"), 24)
            << " first_frame_ms " << Sanitize(active_number("first_frame_ms"), 24)
            << " frames " << Sanitize(active_number("frames"), 24)
            << " errors " << Sanitize(active_number("error_count"), 24)
            << "\n";
        const std::string first_frame_source =
            active->StringOr("first_frame_source", "");
        if (!first_frame_source.empty())
        {
            out << "last_display_first_frame_source: "
                << Sanitize(first_frame_source, 32) << "\n";
        }
        const std::string last_error = active->StringOr("last_error", "");
        if (!last_error.empty())
        {
            out << "last_display_error: " << Sanitize(last_error, 240) << "\n";
        }
    }
    else
    {
        out << "active_display: none\n";
        out << "last_display: none\n";
    }
    out << "</visual_runtime>\n";
    return out.str();
}

} // namespace

std::string BuildVisualRuntimePrompt(const std::string& runtime_dir)
{
    if (runtime_dir.empty())
    {
        return FormatUnavailable("runtime directory is not configured");
    }
    const std::string path = runtime_dir + "/visual-runtime-context.json";
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return FormatUnavailable("visual-runtime-context.json is missing");
    }
    std::string text((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
    if (text.size() > kMaxContextBytes)
    {
        return FormatUnavailable("visual-runtime-context.json is too large");
    }

    common::Error parse_error;
    common::JsonValue root;
    if (!common::JsonValue::TryParse(text, root, &parse_error)
        || !root.IsObject())
    {
        return FormatUnavailable("visual-runtime-context.json is not valid JSON");
    }
    const std::string schema = root.StringOr("schema", std::string());
    if (schema != "klina.visual-runtime-context.v1")
    {
        return FormatUnavailable("unsupported visual runtime schema");
    }

    const common::JsonValue* pid_value = root.Find("desktop_pid");
    const common::JsonValue* heartbeat = root.Find("heartbeat_at_unix");
    const common::JsonValue* measured = root.Find("measured_at_unix");
    if (pid_value == nullptr || !pid_value->IsInt()
        || heartbeat == nullptr || !heartbeat->IsNumber()
        || measured == nullptr || !measured->IsNumber())
    {
        return FormatUnavailable("visual runtime timestamps or pid are missing");
    }
    const long long pid = pid_value->AsInt(0);
    if (!ProcessAlive(pid))
    {
        // The process that measured this window is gone. Last-known values
        // may be from a different window session, so do not present them as
        // the current viewport.
        return FormatUnavailable("desktop process is not running");
    }

    const std::string reported_status = root.StringOr("status", "available");
    if (reported_status == "unavailable" || reported_status == "error")
    {
        std::string reason = root.StringOr("reason", "");
        if (reason.empty())
        {
            reason = reported_status == "error"
                ? "desktop reported an error"
                : "desktop reported the runtime unavailable";
        }
        return FormatUnavailable(reason);
    }

    const double now = WallNowSeconds();
    const double heartbeat_at = heartbeat->AsDouble(0.0);
    const double age = now - heartbeat_at;
    const bool stale = heartbeat_at <= 0.0 || age > kHeartbeatTimeoutSeconds;
    std::string stale_reason;
    if (stale)
    {
        stale_reason = heartbeat_at <= 0.0
            ? "heartbeat is missing"
            : "heartbeat is older than 30 s";
    }
    return FormatFacts(root, stale, stale_reason);
}

} // namespace klina::daemon
