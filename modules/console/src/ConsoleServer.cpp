// Minimal loopback HTTP server for the local console. It serves one embedded
// page, read-only JSON views of the daemon database, and token-authenticated
// device control forwarded to the daemon over its Unix socket. Requests are
// handled serially on the accept thread; every connection is one request with
// `Connection: close`, which keeps lifetime management trivial.

#include "klina/console/ConsoleServer.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "klina/common/Health.h"
#include "klina/common/Json.h"
#include "klina/common/Log.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/console/ConsoleAssets.h"
#include "klina/console/DaemonLauncher.h"
#include "klina/console/HomeConnection.h"
#include "klina/credentials/FileCredentialStore.h"
#include "klina/intelligence/AssistantConfig.h"
#include "klina/security/Credential.h"

namespace klina::console
{

namespace
{

using common::JsonValue;
using Array = common::JsonValue::Array;
using Object = common::JsonValue::Object;

constexpr std::size_t kMaxRequestBytes = 16 * 1024;
constexpr std::size_t kMaxBodyBytes = 8 * 1024;
// The knowledge editor submits a whole Markdown card. Everything else keeps
// the 8 KiB control-payload ceiling.
constexpr std::size_t kMaxKnowledgeBodyBytes = 256 * 1024;
constexpr std::size_t kMaxPathBytes = 2048;

std::size_t BodyLimitFor(const std::string& target)
{
    return target.rfind("/api/knowledge/", 0) == 0
        ? kMaxKnowledgeBodyBytes
        : kMaxBodyBytes;
}

std::string StatusText(int status)
{
    switch (status)
    {
    case 200:
        return "OK";
    case 202:
        return "Accepted";
    case 204:
        return "No Content";
    case 400:
        return "Bad Request";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 413:
        return "Payload Too Large";
    case 500:
        return "Internal Server Error";
    case 502:
        return "Bad Gateway";
    case 503:
        return "Service Unavailable";
    case 504:
        return "Gateway Timeout";
    default:
        return "Error";
    }
}

int StatusForError(common::ErrorCode code)
{
    switch (code)
    {
    case common::ErrorCode::InvalidArgument:
        return 400;
    case common::ErrorCode::NotFound:
        return 404;
    case common::ErrorCode::Conflict:
    case common::ErrorCode::IdempotencyConflict:
    case common::ErrorCode::SubmissionConflict:
        return 409;
    case common::ErrorCode::PermissionDenied:
    case common::ErrorCode::PolicyDenied:
    case common::ErrorCode::EmergencyStop:
    case common::ErrorCode::PermissionRevoked:
    case common::ErrorCode::WriteGateClosed:
        return 403;
    case common::ErrorCode::Unavailable:
        return 503;
    case common::ErrorCode::Timeout:
        return 504;
    default:
        return 500;
    }
}

std::string ToLower(std::string value)
{
    for (char& character : value)
    {
        character = static_cast<char>(
            std::tolower(static_cast<unsigned char>(character)));
    }
    return value;
}

std::string Trim(const std::string& value)
{
    const std::size_t first = value.find_first_not_of(" \t");
    if (first == std::string::npos)
    {
        return {};
    }
    const std::size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool HasControlOrSpace(const std::string& text)
{
    for (const char character : text)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        if (value <= 0x20 || value == 0x7f)
        {
            return true;
        }
    }
    return false;
}

bool IsJsonContentType(const ConsoleRequest& request)
{
    const auto found = request.headers.find("content-type");
    if (found == request.headers.end())
    {
        return false;
    }
    return found->second.rfind("application/json", 0) == 0;
}

// The browser must not let another origin drive real devices through this
// loopback endpoint. A browser request always carries Origin; a plain curl
// call may omit it. When Origin is present it must match the Host we served.
bool IsSameOrigin(const ConsoleRequest& request)
{
    const auto origin = request.headers.find("origin");
    if (origin == request.headers.end())
    {
        return true;
    }
    const auto host = request.headers.find("host");
    if (host == request.headers.end())
    {
        return false;
    }
    return origin->second == "http://" + host->second
        || origin->second == "https://" + host->second;
}

std::string ErrorBody(const std::string& code, const std::string& message)
{
    Object error;
    error["code"] = JsonValue(code);
    error["message"] = JsonValue(message);
    Object root;
    root["error"] = JsonValue(std::move(error));
    return JsonValue(std::move(root)).Dump();
}

ConsoleResponse JsonError(int status, const std::string& code,
                          const std::string& message)
{
    ConsoleResponse response;
    response.status = status;
    response.body = ErrorBody(code, message);
    return response;
}

bool SendAll(int fd, const std::string& data)
{
    std::size_t offset = 0;
    while (offset < data.size())
    {
        const ssize_t written =
            ::send(fd, data.data() + offset, data.size() - offset, 0);
        if (written <= 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    return true;
}

void SendResponse(int fd, const ConsoleResponse& response)
{
    std::string head;
    head += "HTTP/1.1 " + std::to_string(response.status) + " "
        + StatusText(response.status) + "\r\n";
    head += "Content-Type: " + response.content_type + "\r\n";
    head += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
    head += "Cache-Control: no-store\r\n";
    head += "X-Content-Type-Options: nosniff\r\n";
    head += "Referrer-Policy: no-referrer\r\n";
    // Scripts are external files under /assets; style attributes remain in
    // the page templates, so inline styles stay allowed until they are
    // converted to classes.
    head += "Content-Security-Policy: default-src 'self'; "
            "style-src 'self' 'unsafe-inline'; script-src 'self'; "
            "img-src 'self' data:\r\n";
    head += "Connection: close\r\n\r\n";
    if (!SendAll(fd, head))
    {
        return;
    }
    if (!response.body.empty())
    {
        SendAll(fd, response.body);
    }
}

int HexValue(char digit)
{
    if (digit >= '0' && digit <= '9')
    {
        return digit - '0';
    }
    if (digit >= 'a' && digit <= 'f')
    {
        return digit - 'a' + 10;
    }
    if (digit >= 'A' && digit <= 'F')
    {
        return digit - 'A' + 10;
    }
    return -1;
}

std::string UrlDecode(std::string_view input)
{
    std::string output;
    output.reserve(input.size());
    for (std::size_t index = 0; index < input.size(); ++index)
    {
        const char character = input[index];
        if (character == '%' && index + 2 < input.size())
        {
            const int high = HexValue(input[index + 1]);
            const int low = HexValue(input[index + 2]);
            if (high >= 0 && low >= 0)
            {
                output.push_back(
                    static_cast<char>((high << 4) | low));
                index += 2;
                continue;
            }
        }
        if (character == '+')
        {
            output.push_back(' ');
            continue;
        }
        output.push_back(character);
    }
    return output;
}

std::string ContentTypeForPath(const std::string& path)
{
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos)
    {
        return "application/octet-stream";
    }
    std::string extension = path.substr(dot);
    for (char& character : extension)
    {
        character = static_cast<char>(
            std::tolower(static_cast<unsigned char>(character)));
    }
    if (extension == ".css")
    {
        return "text/css; charset=utf-8";
    }
    if (extension == ".js" || extension == ".mjs")
    {
        return "application/javascript; charset=utf-8";
    }
    if (extension == ".json")
    {
        return "application/json; charset=utf-8";
    }
    if (extension == ".svg")
    {
        return "image/svg+xml";
    }
    if (extension == ".png")
    {
        return "image/png";
    }
    if (extension == ".jpg" || extension == ".jpeg")
    {
        return "image/jpeg";
    }
    if (extension == ".webp")
    {
        return "image/webp";
    }
    if (extension == ".woff2")
    {
        return "font/woff2";
    }
    if (extension == ".woff")
    {
        return "font/woff";
    }
    return "application/octet-stream";
}

using Parameters = std::map<std::string, std::string>;

struct ParsedQuery
{
    Parameters values;
    std::string duplicate;
};

ParsedQuery ParseQuery(std::string_view query)
{
    ParsedQuery parsed;
    std::size_t start = 0;
    while (start <= query.size())
    {
        const std::size_t end = query.find('&', start);
        const std::string_view pair = query.substr(
            start, end == std::string_view::npos ? query.size() - start
                                                 : end - start);
        if (!pair.empty())
        {
            const std::size_t equals = pair.find('=');
            const std::string key = UrlDecode(pair.substr(0, equals));
            const std::string value =
                equals == std::string_view::npos
                    ? std::string()
                    : UrlDecode(pair.substr(equals + 1));
            if (parsed.values.count(key) != 0)
            {
                if (parsed.duplicate.empty())
                {
                    parsed.duplicate = key;
                }
                continue;
            }
            parsed.values[key] = value;
        }
        if (end == std::string_view::npos)
        {
            break;
        }
        start = end + 1;
    }
    return parsed;
}

std::string ParameterOr(const Parameters& parameters, const std::string& key,
                        const std::string& fallback)
{
    const auto found = parameters.find(key);
    return found == parameters.end() ? fallback : found->second;
}

struct ListParse
{
    ListOptions options;
    std::string code;
    std::string message;

    bool ok() const { return code.empty(); }
};

// Parses the shared list query: rejects unknown keys and duplicate keys (the
// latter already collapsed by ParseQuery), bounds limit to [1, 200], and
// parses the from/until millisecond filters. Cursor shape is validated by the
// query layer, which returns InvalidArgument for a malformed cursor.
ListParse ParseListOptions(const Parameters& parameters,
                           std::initializer_list<const char*> allowed)
{
    ListParse result;
    for (const auto& entry : parameters)
    {
        bool known = false;
        for (const char* key : allowed)
        {
            if (entry.first == key)
            {
                known = true;
                break;
            }
        }
        if (!known)
        {
            result.code = "unknown_parameter";
            result.message = "unknown query parameter: " + entry.first;
            return result;
        }
    }
    const auto limit = parameters.find("limit");
    if (limit != parameters.end())
    {
        if (limit->second.empty()
            || limit->second.find_first_not_of("0123456789")
                != std::string::npos)
        {
            result.code = "invalid_limit";
            result.message = "limit must be an integer between 1 and 200";
            return result;
        }
        const unsigned long parsed =
            std::strtoul(limit->second.c_str(), nullptr, 10);
        if (parsed == 0 || parsed > 200)
        {
            result.code = "invalid_limit";
            result.message = "limit must be an integer between 1 and 200";
            return result;
        }
        result.options.limit = static_cast<std::size_t>(parsed);
    }
    const auto assign = [&](const char* key, std::string& field) {
        const auto found = parameters.find(key);
        if (found != parameters.end())
        {
            field = found->second;
        }
    };
    assign("cursor", result.options.cursor);
    assign("q", result.options.q);
    assign("status", result.options.status);
    assign("state", result.options.status);
    assign("validation_status", result.options.status);
    assign("kind", result.options.kind);
    assign("lifecycle", result.options.lifecycle);
    assign("phase", result.options.phase);
    assign("agent_id", result.options.agent_id);
    assign("executor_id", result.options.executor_id);
    assign("session_id", result.options.session_id);
    assign("artifact_id", result.options.artifact_id);
    assign("task_id", result.options.task_id);
    assign("tool_id", result.options.tool_id);
    assign("command_record_id", result.options.command_record_id);
    assign("tool_call_id", result.options.tool_call_id);
    assign("attempt_id", result.options.attempt_id);
    assign("role", result.options.role);
    assign("owner_id", result.options.owner_id);
    assign("project_id", result.options.project_id);
    assign("turn_id", result.options.turn_id);
    const auto from = parameters.find("from");
    if (from != parameters.end())
    {
        if (!ParseUnixMillis(from->second, result.options.from))
        {
            result.code = "invalid_time";
            result.message = "from must be a non-negative millisecond value";
            return result;
        }
    }
    const auto until = parameters.find("until");
    if (until != parameters.end())
    {
        if (!ParseUnixMillis(until->second, result.options.until))
        {
            result.code = "invalid_time";
            result.message = "until must be a non-negative millisecond value";
            return result;
        }
    }
    if (result.options.from > 0 && result.options.until > 0
        && result.options.until < result.options.from)
    {
        result.code = "invalid_time";
        result.message = "until must not be earlier than from";
        return result;
    }
    return result;
}

// Returns a 400 for argument errors raised by the query layer (invalid filter
// value or cursor) and a 500 for everything else.
ConsoleResponse ListError(const common::Error& error)
{
    const bool bad_request = error.code == common::ErrorCode::InvalidArgument;
    return JsonError(bad_request ? 400 : 500,
                     bad_request ? "invalid_argument" : "query_failed",
                     error.message);
}

bool StartsWith(const std::string& text, const std::string& prefix)
{
    return text.size() >= prefix.size()
        && text.compare(0, prefix.size(), prefix) == 0;
}

bool EndsWith(const std::string& text, const std::string& suffix)
{
    return text.size() >= suffix.size()
        && text.compare(text.size() - suffix.size(), suffix.size(), suffix)
            == 0;
}

struct FileFacts
{
    bool exists = false;
    std::int64_t size_bytes = 0;
    std::int64_t modified_ms = 0;
};

FileFacts StatFile(const std::string& path)
{
    FileFacts facts;
    struct stat info
    {
    };
    if (::stat(path.c_str(), &info) == 0)
    {
        facts.exists = true;
        facts.size_bytes = static_cast<std::int64_t>(info.st_size);
        facts.modified_ms = static_cast<std::int64_t>(info.st_mtime) * 1000;
    }
    return facts;
}

// Whether a saved credential reference still points at an owner-only file the
// daemon can resolve. A reference can outlive its file (lost /tmp entry, manual
// cleanup); reporting it as "saved" would hide exactly the failure the daemon
// then raises on every turn.
bool CredentialAvailable(const std::string& runtime_dir,
                         const std::string& credential)
{
    if (credential.empty())
    {
        return false;
    }
    credentials::FileCredentialStore store(runtime_dir);
    return store.Resolve(security::CredentialRef{credential}).ok();
}

// Browser-safe projection: the key reference and the secret never leave the
// machine through this response.
Object AssistantConfigJson(const intelligence::AssistantConfig& config,
                           const std::string& runtime_dir)
{
    const bool key_saved =
        CredentialAvailable(runtime_dir, config.credential);
    const bool executor_key_saved =
        CredentialAvailable(runtime_dir, config.executor_credential);
    Object root;
    root["available"] = JsonValue(true);
    root["mode"] = JsonValue(intelligence::AssistantModeName(config.mode));
    root["base_url"] = JsonValue(config.base_url);
    root["model"] = JsonValue(config.model);
    root["has_key"] = JsonValue(key_saved);
    root["credential_lost"] =
        JsonValue(!config.credential.empty() && !key_saved);
    root["configured"] = JsonValue(intelligence::AssistantConfigured(config)
                                   && (config.credential.empty() || key_saved));
    root["needs_key"] =
        JsonValue(intelligence::AssistantModeRequiresKey(config.mode));
    root["default_base_url"] =
        JsonValue(intelligence::AssistantDefaultBaseUrl(config.mode));
    root["default_model"] =
        JsonValue(intelligence::AssistantDefaultModel(config.mode));
    root["executor"] =
        JsonValue(intelligence::AssistantExecutorName(config.executor));
    root["permission"] =
        JsonValue(intelligence::AssistantPermissionName(config.permission));
    root["executor_endpoint"] = JsonValue(config.executor_endpoint);
    root["has_executor_key"] = JsonValue(executor_key_saved);
    root["executor_credential_lost"] = JsonValue(
        !config.executor_credential.empty() && !executor_key_saved);
    root["default_executor_endpoint"] =
        JsonValue(intelligence::AssistantDefaultExecutorEndpoint());
    return root;
}

Object AssistantProfileJson(const intelligence::AssistantProfile& profile,
                            const std::string& runtime_dir)
{
    Object root = AssistantConfigJson(profile.config, runtime_dir);
    root["id"] = JsonValue(profile.id);
    root["name"] = JsonValue(profile.name);
    return root;
}

std::string AssistantSettingsJson(const intelligence::AssistantBook& book,
                                  const std::string& runtime_dir)
{
    Object root;
    Array profiles;
    profiles.reserve(book.profiles.size());
    for (const intelligence::AssistantProfile& profile : book.profiles)
    {
        profiles.emplace_back(AssistantProfileJson(profile, runtime_dir));
    }
    root["profiles"] = JsonValue(std::move(profiles));
    root["selected"] = JsonValue(book.selected_id);
    // Desktop application status. The desktop writes the revision it has
    // actually applied plus a periodic heartbeat, so the console can say
    // "已生效" without pretending to know whether a window is open.
    const intelligence::AssistantExperience& experience = book.experience;
    Object applied{
        {"revision", JsonValue(-1)},
        {"applied_at_ms", JsonValue(0)},
        {"seen_at_ms", JsonValue(0)},
        {"desktop_connected", JsonValue(false)},
        {"applied",
         JsonValue(false)},
    };
    const std::int64_t now_ms = common::UnixMillis(common::Now());
    const common::Result<intelligence::AssistantExperienceAck> ack =
        intelligence::LoadAssistantExperienceAck(runtime_dir);
    if (ack.ok())
    {
        const intelligence::AssistantExperienceAck& value = ack.Value();
        const bool connected =
            value.seen_at_ms > 0 && now_ms - value.seen_at_ms < 15000;
        const bool matches = value.revision == experience.revision
            && value.mode == experience.postAnswerMode;
        applied["revision"] = JsonValue(value.revision);
        applied["applied_at_ms"] = JsonValue(value.applied_at_ms);
        applied["seen_at_ms"] = JsonValue(value.seen_at_ms);
        applied["desktop_connected"] = JsonValue(connected);
        applied["applied"] = JsonValue(connected && matches);
    }
    root["experience"] = JsonValue(Object{
        {"post_answer_mode", JsonValue(experience.postAnswerMode)},
        {"revision", JsonValue(experience.revision)},
        {"exploration",
         JsonValue(Object{
             {"enabled", JsonValue(experience.exploration.enabled)},
             {"inactivity_timeout_seconds",
              JsonValue(experience.exploration.inactivityTimeoutSeconds)},
             {"mouse_sensitivity",
              JsonValue(experience.exploration.mouseSensitivity)},
             {"move_speed", JsonValue(experience.exploration.moveSpeed)},
             {"sprint_multiplier",
              JsonValue(experience.exploration.sprintMultiplier)},
             {"invert_y", JsonValue(experience.exploration.invertY)},
             {"collision_enabled",
              JsonValue(experience.exploration.collisionEnabled)},
         })},
        {"applied", JsonValue(std::move(applied))},
    });
    root["appearance"] = JsonValue(Object{
        {"voice", JsonValue(book.appearance.voice)},
        {"subtitles", JsonValue(book.appearance.subtitles)},
        {"effects",
         JsonValue(Object{
             {"core_glow", JsonValue(book.appearance.effects.coreGlow)},
             {"highlight_core",
              JsonValue(book.appearance.effects.highlightCore)},
             {"highlight_brightness",
              JsonValue(book.appearance.effects.highlightBrightness)},
             {"highlight_size",
              JsonValue(book.appearance.effects.highlightSize)},
             {"horizontal_streak",
              JsonValue(book.appearance.effects.horizontalStreak)},
             {"vertical_pillar",
              JsonValue(book.appearance.effects.verticalPillar)},
             {"energy_rays", JsonValue(book.appearance.effects.energyRays)},
         })},
    });
    const intelligence::AssistantProfile* selected = book.Selected();
    const Object flat = AssistantConfigJson(
        selected != nullptr ? selected->config
                            : intelligence::AssistantConfig{},
        runtime_dir);
    for (const auto& entry : flat)
    {
        root[entry.first] = entry.second;
    }
    return JsonValue(std::move(root)).Dump();
}

bool ProfileReferencesCredential(const intelligence::AssistantBook& book,
                                 const std::string& credential)
{
    if (credential.empty())
    {
        return false;
    }
    for (const intelligence::AssistantProfile& profile : book.profiles)
    {
        if (profile.config.credential == credential
            || profile.config.executor_credential == credential)
        {
            return true;
        }
    }
    return false;
}

void EraseUnusedCredential(const std::string& runtime_dir,
                           const intelligence::AssistantBook& book,
                           const std::string& credential)
{
    if (!ProfileReferencesCredential(book, credential))
    {
        credentials::FileCredentialStore store(runtime_dir);
        static_cast<void>(
            store.Erase(security::CredentialRef{credential}));
    }
}

} // namespace

ConsoleServer::ConsoleServer(ConsoleServerOptions options)
    : m_Options(std::move(options))
{
    m_Options.environment.bind_address = m_Options.bind_address;
    m_Devices = std::make_unique<DeviceClient>(
        m_Options.environment.socket_path,
        m_Options.environment.token_path,
        std::chrono::milliseconds(10000), std::chrono::milliseconds(330000),
        m_Options.environment.device_socket_path);
}

ConsoleServer::~ConsoleServer()
{
    Stop();
}

common::Result<void> ConsoleServer::Start()
{
    if (m_Running.load())
    {
        return common::Result<void>::Ok();
    }
    if (m_Options.web_index_path.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "web index path is empty"));
    }
    m_WebRoot =
        std::filesystem::path(m_Options.web_index_path).parent_path().string();
    std::ifstream input(m_Options.web_index_path, std::ios::binary);
    if (!input)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::NotFound,
            "cannot read the console page at '" + m_Options.web_index_path
                + "'"));
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    m_IndexHtml = buffer.str();
    if (m_IndexHtml.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "the console page is empty: '" + m_Options.web_index_path + "'"));
    }

    if (m_Options.port < 0 || m_Options.port > 65535)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "port must be 0..65535"));
    }

    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "cannot create a socket: " + std::string(std::strerror(errno))));
    }
    int reuse = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in address
    {
    };
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(m_Options.port));
    if (::inet_pton(AF_INET, m_Options.bind_address.c_str(),
                    &address.sin_addr)
        != 1)
    {
        ::close(listen_fd);
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "bind address must be an IPv4 literal: '"
                + m_Options.bind_address + "'"));
    }
    // The console exposes audit trails, task text and memory values. It is
    // loopback-only by construction; a non-loopback bind is refused rather
    // than silently serving the dashboard to the local network.
    if (address.sin_addr.s_addr != htonl(INADDR_LOOPBACK))
    {
        ::close(listen_fd);
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::PermissionDenied,
            "the console only binds a loopback address (127.0.0.1)"));
    }
    if (::bind(listen_fd, reinterpret_cast<struct sockaddr*>(&address),
               sizeof(address))
        != 0)
    {
        const std::string message = std::strerror(errno);
        ::close(listen_fd);
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "cannot bind " + m_Options.bind_address + ":"
                + std::to_string(m_Options.port) + ": " + message));
    }
    if (::listen(listen_fd, 16) != 0)
    {
        const std::string message = std::strerror(errno);
        ::close(listen_fd);
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal, "cannot listen: " + message));
    }

    struct sockaddr_in bound
    {
    };
    socklen_t bound_length = sizeof(bound);
    int actual_port = m_Options.port;
    if (::getsockname(listen_fd, reinterpret_cast<struct sockaddr*>(&bound),
                      &bound_length)
        == 0)
    {
        actual_port = ntohs(bound.sin_port);
    }

    m_ListenFd = listen_fd;
    m_Stop = false;
    m_Port = actual_port;
    m_StartedAtMs = common::UnixMillis(common::Now());
    {
        std::lock_guard<std::mutex> lock(m_TurnMutex);
        m_TurnStop = false;
    }
    m_TurnWorker = std::thread(&ConsoleServer::TurnLoop, this);
    m_Running = true;
    m_AcceptThread = std::thread(&ConsoleServer::AcceptLoop, this);

    LOG_INFO("console: serving http://" << m_Options.bind_address << ":"
                                        << m_Port.load()
                                        << " (database: "
                                        << m_Options.environment.database_path
                                        << ")");
    return common::Result<void>::Ok();
}

void ConsoleServer::Stop()
{
    if (!m_Running.exchange(false))
    {
        if (m_AcceptThread.joinable())
        {
            m_AcceptThread.join();
        }
        return;
    }
    m_Stop = true;
    if (m_AcceptThread.joinable())
    {
        m_AcceptThread.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_TurnMutex);
        m_TurnStop = true;
    }
    m_TurnReady.notify_all();
    if (m_TurnWorker.joinable())
    {
        m_TurnWorker.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_TurnMutex);
        m_Turns.clear();
        m_TurnQueue.clear();
    }
    if (m_ListenFd >= 0)
    {
        ::close(m_ListenFd);
        m_ListenFd = -1;
    }
    m_Queries.reset();
    LOG_INFO("console: stopped");
}

std::string ConsoleServer::Url() const
{
    return "http://" + m_Options.bind_address + ":"
        + std::to_string(m_Port.load()) + "/";
}

void ConsoleServer::AcceptLoop()
{
    while (!m_Stop.load())
    {
        struct pollfd watched
        {
        };
        watched.fd = m_ListenFd;
        watched.events = POLLIN;
        const int ready = ::poll(&watched, 1, 200);
        if (ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }
        if (ready == 0)
        {
            continue;
        }
        const int client_fd = ::accept(m_ListenFd, nullptr, nullptr);
        if (client_fd < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            if (m_Stop.load())
            {
                break;
            }
            continue;
        }
#if defined(SO_NOSIGPIPE)
        const int no_sigpipe = 1;
        setsockopt(client_fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
                   sizeof(no_sigpipe));
#endif
        HandleConnection(client_fd);
        ::close(client_fd);
    }
}

void ConsoleServer::HandleConnection(int client_fd)
{
    struct timeval timeout
    {
    };
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    std::string raw;
    char buffer[4096];
    std::size_t header_end = std::string::npos;
    while (raw.size() < kMaxRequestBytes)
    {
        const ssize_t received =
            ::recv(client_fd, buffer, sizeof(buffer), 0);
        if (received <= 0)
        {
            break;
        }
        raw.append(buffer, static_cast<std::size_t>(received));
        header_end = raw.find("\r\n\r\n");
        if (header_end != std::string::npos)
        {
            break;
        }
    }
    if (header_end == std::string::npos)
    {
        SendResponse(client_fd,
                     JsonError(400, "bad_request", "malformed request"));
        return;
    }
    const std::string head = raw.substr(0, header_end);
    std::string body = raw.substr(header_end + 4);

    const std::size_t line_end = head.find("\r\n");
    if (line_end == std::string::npos || line_end > kMaxPathBytes)
    {
        SendResponse(client_fd,
                     JsonError(400, "bad_request", "malformed request line"));
        return;
    }
    const std::string line = head.substr(0, line_end);
    const std::size_t first_space = line.find(' ');
    const std::size_t second_space =
        first_space == std::string::npos
            ? std::string::npos
            : line.find(' ', first_space + 1);
    if (first_space == std::string::npos
        || second_space == std::string::npos)
    {
        SendResponse(client_fd,
                     JsonError(400, "bad_request", "malformed request line"));
        return;
    }
    ConsoleRequest request;
    request.method = line.substr(0, first_space);
    request.target =
        line.substr(first_space + 1, second_space - first_space - 1);

    std::size_t position = line_end + 2;
    while (position < head.size())
    {
        std::size_t end = head.find("\r\n", position);
        if (end == std::string::npos)
        {
            end = head.size();
        }
        const std::string header = head.substr(position, end - position);
        position = end + 2;
        if (header.empty())
        {
            continue;
        }
        const std::size_t colon = header.find(':');
        if (colon == std::string::npos)
        {
            continue;
        }
        request.headers[ToLower(Trim(header.substr(0, colon)))] =
            Trim(header.substr(colon + 1));
    }

    std::size_t content_length = 0;
    const auto declared = request.headers.find("content-length");
    if (declared != request.headers.end())
    {
        char* end = nullptr;
        const unsigned long parsed =
            std::strtoul(declared->second.c_str(), &end, 10);
        if (end == nullptr || *end != '\0')
        {
            SendResponse(client_fd,
                         JsonError(400, "bad_request",
                                   "invalid Content-Length"));
            return;
        }
        const std::size_t body_limit = BodyLimitFor(request.target);
        if (parsed > body_limit)
        {
            SendResponse(client_fd,
                         JsonError(413, "payload_too_large",
                                   body_limit == kMaxKnowledgeBodyBytes
                                       ? "knowledge body exceeds 256 KiB"
                                       : "request body exceeds 8 KiB"));
            return;
        }
        content_length = static_cast<std::size_t>(parsed);
    }
    while (body.size() < content_length)
    {
        const ssize_t received =
            ::recv(client_fd, buffer, sizeof(buffer), 0);
        if (received <= 0)
        {
            break;
        }
        body.append(buffer, static_cast<std::size_t>(received));
        const std::size_t body_limit = BodyLimitFor(request.target);
        if (body.size() > body_limit)
        {
            SendResponse(client_fd,
                         JsonError(413, "payload_too_large",
                                   body_limit == kMaxKnowledgeBodyBytes
                                       ? "knowledge body exceeds 256 KiB"
                                       : "request body exceeds 8 KiB"));
            return;
        }
    }
    if (body.size() < content_length)
    {
        SendResponse(client_fd,
                     JsonError(400, "bad_request", "truncated request body"));
        return;
    }
    body.resize(content_length);
    request.body = std::move(body);

    if (request.method != "GET" && request.method != "POST")
    {
        SendResponse(client_fd,
                     JsonError(405, "method_not_allowed",
                               "this console only answers GET and POST"));
        return;
    }
    SendResponse(client_fd, Route(request));
}

std::shared_ptr<ConsoleQueries> ConsoleServer::Queries()
{
    if (m_Queries != nullptr)
    {
        return m_Queries;
    }
    const auto opened =
        ConsoleQueries::OpenReadOnly(m_Options.environment.database_path);
    if (opened.ok())
    {
        m_Queries = opened.Value();
        m_OpenError.clear();
        return m_Queries;
    }
    m_OpenError = opened.GetError().message;
    return nullptr;
}

std::string ConsoleServer::UnavailableOverview(const std::string& reason) const
{
    Object root;
    root["generated_at_ms"] =
        JsonValue(common::UnixMillis(common::Now()));

    const FileFacts database_file =
        StatFile(m_Options.environment.database_path);
    Object database;
    database["path"] = JsonValue(m_Options.environment.database_path);
    database["exists"] = JsonValue(database_file.exists);
    database["size_bytes"] = JsonValue(database_file.size_bytes);
    database["modified_ms"] = JsonValue(database_file.modified_ms);
    database["read_only"] = JsonValue(true);
    database["schema_version"] = JsonValue(-1);
    root["database"] = JsonValue(std::move(database));

    Object daemon;
    daemon["socket_path"] = JsonValue(m_Options.environment.socket_path);
    daemon["socket_present"] =
        JsonValue(StatFile(m_Options.environment.socket_path).exists);
    daemon["token_path"] = JsonValue(m_Options.environment.token_path);
    daemon["token_present"] =
        JsonValue(StatFile(m_Options.environment.token_path).exists);
    daemon["runtime_dir"] = JsonValue(m_Options.environment.runtime_dir);
    daemon["runtime_dir_present"] =
        JsonValue(StatFile(m_Options.environment.runtime_dir).exists);
    root["daemon"] = JsonValue(std::move(daemon));

    Object console;
    console["bind_address"] = JsonValue(m_Options.bind_address);
    console["port"] = JsonValue(m_Port.load());
    console["read_only"] = JsonValue(true);
    root["console"] = JsonValue(std::move(console));

    Object counts;
    for (const char* name :
         {"tasks", "audit_rows", "commands", "sessions", "messages",
          "memories", "unresolved_recovery", "pending_commands",
          "prepared_without_result"})
    {
        counts[name] = JsonValue(-1);
    }
    counts["task_status"] = JsonValue(Object{});
    counts["command_state"] = JsonValue(Object{});
    root["counts"] = JsonValue(std::move(counts));
    root["last_activity_ms"] = JsonValue(0);

    Object error;
    error["code"] = JsonValue("database_unavailable");
    error["message"] = JsonValue(reason);
    root["error"] = JsonValue(std::move(error));
    return JsonValue(std::move(root)).Dump();
}

ConsoleResponse ConsoleServer::ServeStatic(const std::string& relative)
{
    if (relative.empty()
        || relative.find('\0') != std::string::npos
        || relative.find('\\') != std::string::npos)
    {
        return JsonError(404, "not_found", "asset not found");
    }
    namespace fs = std::filesystem;
    std::error_code error;
    const fs::path root = fs::canonical(fs::path(m_WebRoot), error);
    if (error)
    {
        return JsonError(404, "not_found", "asset root unavailable");
    }
    const fs::path candidate =
        fs::weakly_canonical(root / fs::path(relative), error);
    if (error)
    {
        return JsonError(404, "not_found", "asset not found");
    }
    const std::string root_text = root.string();
    const std::string candidate_text = candidate.string();
    if (candidate_text.size() <= root_text.size()
        || candidate_text.compare(0, root_text.size(), root_text) != 0
        || candidate_text[root_text.size()] != '/')
    {
        return JsonError(404, "not_found", "asset not found");
    }

    const int fd =
        ::open(candidate_text.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return JsonError(404, "not_found", "asset not found");
    }
    struct stat info
    {
    };
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)
        || info.st_size < 0
        || static_cast<std::uint64_t>(info.st_size) > 16u * 1024u * 1024u)
    {
        ::close(fd);
        return JsonError(404, "not_found", "asset not readable");
    }
    std::string body(static_cast<std::size_t>(info.st_size), '\0');
    std::size_t offset = 0;
    while (offset < body.size())
    {
        const ssize_t got =
            ::read(fd, body.data() + offset, body.size() - offset);
        if (got < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            ::close(fd);
            return JsonError(404, "not_found", "asset read failed");
        }
        if (got == 0)
        {
            break;
        }
        offset += static_cast<std::size_t>(got);
    }
    ::close(fd);
    body.resize(offset);
    ConsoleResponse response;
    response.content_type = ContentTypeForPath(candidate_text);
    response.body = std::move(body);
    return response;
}

ConsoleResponse ConsoleServer::Route(const ConsoleRequest& request)
{
    ConsoleResponse response;
    const std::string& target = request.target;
    std::string path = target;
    Parameters parameters;
    std::string duplicate_parameter;
    const std::size_t question = target.find('?');
    if (question != std::string::npos)
    {
        path = target.substr(0, question);
        ParsedQuery parsed = ParseQuery(
            std::string_view(target).substr(question + 1));
        parameters = std::move(parsed.values);
        duplicate_parameter = std::move(parsed.duplicate);
    }
    if (!duplicate_parameter.empty())
    {
        return JsonError(400, "duplicate_parameter",
                         "duplicate query parameter: "
                             + duplicate_parameter);
    }
    if (path.size() > kMaxPathBytes)
    {
        return JsonError(400, "bad_request", "path is too long");
    }
    if (request.method == "POST")
    {
        if (path == "/api/assistant/settings")
        {
            return RouteAssistantSettings(request);
        }
        if (path == "/api/assistant/turn")
        {
            return RouteAssistantTurn(request);
        }
        if (path == "/api/memory/command")
        {
            return RouteMemory(request);
        }
        if (StartsWith(path, "/api/knowledge/cards/"))
        {
            return RouteKnowledge(path, request);
        }
        if (StartsWith(path, "/api/sessions/") && EndsWith(path, "/title"))
        {
            if (!IsSameOrigin(request))
            {
                return JsonError(403, "cross_origin_rejected",
                                 "cross-origin rename requests are refused");
            }
            if (!IsJsonContentType(request))
            {
                return JsonError(400, "bad_request",
                                 "rename requests must be application/json");
            }
            const std::string id = UrlDecode(path.substr(
                14, path.size() - 14 - std::string("/title").size()));
            JsonValue body;
            if (id.empty() || id.size() > 100
                || !JsonValue::TryParse(request.body, body)
                || !body.IsObject())
            {
                return JsonError(400, "bad_request",
                                 "invalid session id or body");
            }
            const std::string title = body.StringOr("title", "");
            if (m_Devices == nullptr)
            {
                return JsonError(503, "unavailable", "daemon unavailable");
            }
            const auto renamed = m_Devices->RenameSession(id, title);
            if (!renamed.ok())
            {
                return JsonError(StatusForError(renamed.GetError().code),
                                 common::ErrorCodeName(
                                     renamed.GetError().code),
                                 renamed.GetError().message);
            }
            Object root;
            root["session_id"] = JsonValue(id);
            root["title"] = JsonValue(title);
            root["renamed"] = JsonValue(true);
            return ConsoleResponse{200, "application/json; charset=utf-8",
                                   JsonValue(std::move(root)).Dump()};
        }
        if (StartsWith(path, "/api/tasks/") && EndsWith(path, "/cancel"))
        {
            if (!IsSameOrigin(request))
            {
                return JsonError(403, "cross_origin_rejected",
                                 "cross-origin cancel requests are refused");
            }
            const std::string id = UrlDecode(path.substr(
                11, path.size() - 11 - std::string("/cancel").size()));
            if (id.empty() || id.size() > 100)
            {
                return JsonError(400, "bad_request", "invalid task id");
            }
            const auto cancelled = m_Devices->CancelTask(id);
            if (!cancelled.ok())
            {
                return JsonError(StatusForError(cancelled.GetError().code),
                                 common::ErrorCodeName(
                                     cancelled.GetError().code),
                                 cancelled.GetError().message);
            }
            // CancelTask acknowledges only that the daemon accepted and
            // applied the request. Bridge receipts and signal escalation are
            // not persisted, so the UI re-reads the task for its final state.
            Object root;
            root["task_id"] = JsonValue(id);
            root["accepted"] = JsonValue(true);
            root["requested_at_ms"] =
                JsonValue(common::UnixMillis(common::Now()));
            root["note"] = JsonValue(
                "cancellation was requested; the final task state comes from "
                "the task list, and bridge receipts/signal details are not "
                "persisted");
            return ConsoleResponse{200, "application/json; charset=utf-8",
                                   JsonValue(std::move(root)).Dump()};
        }
        if (StartsWith(path, "/api/visual-projects/")
            && EndsWith(path, "/lifecycle"))
        {
            const std::string id = UrlDecode(path.substr(
                21, path.size() - 21 - std::string("/lifecycle").size()));
            return RouteVisualLifecycle(id, request);
        }
        if (path == "/api/visual-projects/reindex")
        {
            if (!IsSameOrigin(request))
            {
                return JsonError(403, "cross_origin_rejected",
                                 "cross-origin reindex requests are refused");
            }
            if (!IsJsonContentType(request))
            {
                return JsonError(400, "bad_request",
                                 "reindex requests must be application/json");
            }
            const auto result = m_Devices->ReindexVisualProjects();
            if (!result.ok())
            {
                return JsonError(StatusForError(result.GetError().code),
                                 common::ErrorCodeName(
                                     result.GetError().code),
                                 result.GetError().message);
            }
            JsonValue document;
            if (!JsonValue::TryParse(result.Value(), document)
                || !document.IsObject())
            {
                return JsonError(502, "bridge_response_invalid",
                                 "the bridge returned a non-object reindex "
                                 "result");
            }
            Object root;
            root["accepted"] = JsonValue(true);
            root["requested_at_ms"] =
                JsonValue(common::UnixMillis(common::Now()));
            root["result"] = document;
            return ConsoleResponse{200, "application/json; charset=utf-8",
                                   JsonValue(std::move(root)).Dump()};
        }
        return RouteDeviceControl(path, request);
    }

    if (path == "/api/assistant/settings")
    {
        const common::Result<intelligence::AssistantBook> loaded =
            intelligence::LoadAssistantBook(
                m_Options.environment.runtime_dir);
        if (loaded.ok())
        {
            return ConsoleResponse{200, "application/json; charset=utf-8",
                                   AssistantSettingsJson(
                                       loaded.Value(),
                                       m_Options.environment.runtime_dir)};
        }
        if (loaded.GetError().code == common::ErrorCode::NotFound)
        {
            return ConsoleResponse{
                200, "application/json; charset=utf-8",
                AssistantSettingsJson(
                    intelligence::AssistantBook{},
                    m_Options.environment.runtime_dir)};
        }
        return JsonError(500, "assistant_config_invalid",
                         loaded.GetError().message);
    }
    if (path == "/api/assistant/turn")
    {
        const auto job = parameters.find("job_id");
        if (job == parameters.end() || job->second.empty())
        {
            return JsonError(400, "bad_request", "job_id is required");
        }
        return RespondTurnJob(job->second);
    }

    if (path == "/api/devices")
    {
        const bool refresh = ParameterOr(parameters, "refresh", "0") == "1";
        const auto listed = m_Devices->List(refresh);
        if (!listed.ok())
        {
            return JsonError(StatusForError(listed.GetError().code),
                             common::ErrorCodeName(listed.GetError().code),
                             listed.GetError().message);
        }
        const auto encoded =
            protocol::EncodeDeviceListPayload(listed.Value());
        if (!encoded.ok())
        {
            return JsonError(500, "encode_failed",
                             encoded.GetError().message);
        }
        JsonValue document = JsonValue::Parse(encoded.Value());
        Object root;
        root["available"] = JsonValue(true);
        root["count"] =
            JsonValue(static_cast<std::int64_t>(listed.Value().size()));
        const JsonValue* devices = document.Find("devices");
        root["items"] = devices != nullptr ? *devices : JsonValue(Array{});
        return ConsoleResponse{200, response.content_type,
                               JsonValue(std::move(root)).Dump()};
    }

    if (StartsWith(path, "/assets/"))
    {
        if (request.method != "GET")
        {
            return JsonError(405, "method_not_allowed",
                             "static assets are read-only");
        }
        return ServeStatic(UrlDecode(path.substr(8)));
    }
    if (path == "/" || path == "/index.html")
    {
        ConsoleResponse page;
        page.content_type = "text/html; charset=utf-8";
        page.body = m_IndexHtml;
        return page;
    }
    if (path == "/favicon.ico")
    {
        ConsoleResponse icon;
        icon.status = 204;
        icon.content_type = "image/x-icon";
        return icon;
    }
    if (path == "/api/tests")
    {
        // Test Center data interface: the console only lists reports written
        // by an explicit test command. It never runs tests and never treats a
        // missing or malformed report as a pass.
        ConsoleEnvironment environment = m_Options.environment;
        environment.port = m_Port.load();
        const auto reports = ConsoleQueries::TestReports(environment, 20);
        if (!reports.ok())
        {
            return JsonError(500, "test_report_query_failed",
                             reports.GetError().message);
        }
        response.body = reports.Value();
        return response;
    }
    if (path == "/api/health")
    {
        // Console HTTP health and Klina runtime health are separate answers.
        // A reachable console says nothing about the daemon, voice or display.
        Object root;
        root["service"] = JsonValue("klina-console");

        Object console;
        console["ok"] = JsonValue(true);
        console["status"] =
            JsonValue(common::HealthStatusName(common::HealthStatus::Healthy));
        console["port"] = JsonValue(m_Port.load());
        console["uptime_ms"] = JsonValue(
            common::UnixMillis(common::Now()) - m_StartedAtMs);
        root["console"] = JsonValue(std::move(console));

        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            Object runtime;
            runtime["status"] = JsonValue(common::HealthStatusName(
                common::HealthStatus::Unknown));
            runtime["error_code"] = JsonValue("database_unavailable");
            runtime["error_summary"] = JsonValue(m_OpenError);
            root["runtime"] = JsonValue(std::move(runtime));
            response.body = JsonValue(std::move(root)).Dump();
            return response;
        }
        ConsoleEnvironment environment = m_Options.environment;
        environment.port = m_Port.load();
        const auto health = queries->Health(environment);
        if (!health.ok())
        {
            return JsonError(500, "health_query_failed",
                             health.GetError().message);
        }
        root["runtime"] = JsonValue::Parse(health.Value());
        response.body = JsonValue(std::move(root)).Dump();
        return response;
    }
    if (path == "/api/overview")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            response.body = UnavailableOverview(m_OpenError);
            return response;
        }
        ConsoleEnvironment environment = m_Options.environment;
        environment.port = m_Port.load();
        const auto overview = queries->Overview(environment);
        if (!overview.ok())
        {
            return JsonError(500, "query_failed",
                             overview.GetError().message);
        }
        response.body = overview.Value();
        return response;
    }

    if (path == "/api/ha/entities")
    {
        const bool refresh = ParameterOr(parameters, "refresh", "0") == "1";
        const auto listed = m_Devices->ListEntities(refresh);
        if (!listed.ok())
        {
            return JsonError(StatusForError(listed.GetError().code),
                             common::ErrorCodeName(listed.GetError().code),
                             listed.GetError().message);
        }
        const auto encoded =
            protocol::EncodeHaEntityListPayload(listed.Value());
        if (!encoded.ok())
        {
            return JsonError(500, "encode_failed",
                             encoded.GetError().message);
        }
        JsonValue document = JsonValue::Parse(encoded.Value());
        Object root;
        root["available"] = JsonValue(true);
        root["count"] =
            JsonValue(static_cast<std::int64_t>(listed.Value().size()));
        const JsonValue* entities = document.Find("entities");
        root["items"] = entities != nullptr ? *entities : JsonValue(Array{});
        return ConsoleResponse{200, response.content_type,
                               JsonValue(std::move(root)).Dump()};
    }
    if (path == "/api/tasks")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters, {"limit", "cursor", "q", "status", "agent_id",
                         "session_id", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->Tasks(list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (StartsWith(path, "/api/tasks/") && EndsWith(path, "/events"))
    {
        const std::string id = UrlDecode(path.substr(
            11, path.size() - 11 - std::string("/events").size()));
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "kind", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->TaskEvents(id, list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (path == "/api/audit")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "phase", "task_id",
             "command_record_id", "tool_call_id", "attempt_id", "tool_id",
             "session_id", "turn_id", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->Audit(list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (path == "/api/commands")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "state", "task_id", "tool_id",
             "session_id", "turn_id", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->Commands(list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (StartsWith(path, "/api/commands/"))
    {
        const std::string id = UrlDecode(path.substr(14));
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const auto result = queries->CommandDetail(id);
        if (!result.ok())
        {
            const bool not_found = result.GetError().code
                == common::ErrorCode::NotFound;
            return JsonError(not_found ? 404 : 500,
                             not_found ? "not_found" : "query_failed",
                             result.GetError().message);
        }
        return ConsoleResponse{200, response.content_type, result.Value()};
    }
    if (path == "/api/sessions")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters, {"limit", "cursor", "q", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->Sessions(list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (StartsWith(path, "/api/sessions/") && EndsWith(path, "/messages"))
    {
        const std::string id = UrlDecode(path.substr(
            14, path.size() - 14 - std::string("/messages").size()));
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "role", "turn_id", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->Messages(id, list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (path == "/api/memory")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "kind", "validation_status",
             "owner_id", "project_id", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->Memories(list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (path == "/api/tool-calls")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "task_id", "tool_id", "session_id",
             "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->ToolCalls(list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (StartsWith(path, "/api/tasks/") && EndsWith(path, "/tool-calls"))
    {
        const std::string id = UrlDecode(path.substr(
            11,
            path.size() - 11 - std::string("/tool-calls").size()));
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "tool_id", "session_id", "from",
             "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->TaskToolCalls(id, list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (path == "/api/agents/observed")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "agent_id"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = queries->AgentsObserved(list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (path == "/api/health/components" || path == "/api/runtime/processes")
    {
        const std::shared_ptr<ConsoleQueries> queries = Queries();
        if (queries == nullptr)
        {
            return JsonError(503, "database_unavailable", m_OpenError);
        }
        ConsoleEnvironment environment = m_Options.environment;
        environment.port = m_Port.load();
        const auto health = queries->Health(environment);
        if (!health.ok())
        {
            return JsonError(500, "health_query_failed",
                             health.GetError().message);
        }
        JsonValue document = JsonValue::Parse(health.Value());
        Object root;
        root["available"] = JsonValue(true);
        root["source"] = JsonValue("runtime/health/*.json");
        const JsonValue* processes = document.Find("processes");
        root["processes"] =
            processes != nullptr ? *processes : JsonValue(Object{});
        if (path == "/api/health/components")
        {
            Array components;
            if (processes != nullptr && processes->IsObject())
            {
                for (const auto& process : processes->Members())
                {
                    const JsonValue* listed = process.second.Find("components");
                    if (listed == nullptr || !listed->IsArray())
                    {
                        continue;
                    }
                    for (const JsonValue& component : listed->Items())
                    {
                        Object item = component.IsObject()
                            ? component.Members()
                            : Object{};
                        item["process"] = JsonValue(process.first);
                        components.emplace_back(std::move(item));
                    }
                }
            }
            root["components"] = JsonValue(std::move(components));
            root["count"] = JsonValue(
                static_cast<std::int64_t>(
                    root["components"].Items().size()));
        }
        return ConsoleResponse{200, response.content_type,
                               JsonValue(std::move(root)).Dump()};
    }
    if (path == "/api/runtime/resources")
    {
        Object root;
        root["available"] = JsonValue(true);
        root["cpu"] = JsonValue();
        root["rss_bytes"] = JsonValue();
        root["cpu_availability"] = JsonValue("not_measured");
        root["rss_availability"] = JsonValue("not_measured");
        root["gpu"] = JsonValue();
        root["gpu_availability"] = JsonValue("not_measured");
        struct statvfs disk
        {
        };
        const std::string target = m_Options.environment.runtime_dir.empty()
            ? std::string("/")
            : m_Options.environment.runtime_dir;
        if (statvfs(target.c_str(), &disk) == 0)
        {
            Object storage;
            storage["available_bytes"] = JsonValue(
                static_cast<std::int64_t>(disk.f_bavail)
                * static_cast<std::int64_t>(disk.f_frsize));
            storage["total_bytes"] = JsonValue(
                static_cast<std::int64_t>(disk.f_blocks)
                * static_cast<std::int64_t>(disk.f_frsize));
            storage["path"] = JsonValue(target);
            root["disk"] = JsonValue(std::move(storage));
        }
        else
        {
            root["disk"] = JsonValue();
        }
        return ConsoleResponse{200, response.content_type,
                               JsonValue(std::move(root)).Dump()};
    }
    if (path == "/api/models/usage")
    {
        const auto summary =
            ConsoleAssets::MetricsSummary(m_Options.environment);
        if (!summary.ok())
        {
            return JsonError(500, "query_failed",
                             summary.GetError().message);
        }
        JsonValue document = JsonValue::Parse(summary.Value());
        Object root;
        root["available"] = document.BoolOr("available", false);
        root["model"] = JsonValue();
        root["provider"] = JsonValue();
        root["model_availability"] = JsonValue("unavailable");
        root["usage"] = document;
        return ConsoleResponse{200, response.content_type,
                               JsonValue(std::move(root)).Dump()};
    }
    if (path == "/api/visual-projects")
    {
        const ListParse list = ParseListOptions(
            parameters,
            {"limit", "cursor", "q", "kind", "artifact_id", "from",
             "until", "lifecycle"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result =
            ConsoleAssets::VisualProjects(m_Options.environment, list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : ListError(result.GetError());
    }
    if (StartsWith(path, "/api/visual-projects/"))
    {
        const std::string rest = path.substr(21);
        const std::string content_suffix = "/files/content";
        const std::string files_suffix = "/files";
        const std::string relations_suffix = "/relations";
        if (EndsWith(rest, content_suffix))
        {
            const std::string id =
                UrlDecode(rest.substr(0, rest.size() - content_suffix.size()));
            const std::string relative = ParameterOr(parameters, "path", "");
            if (relative.empty())
            {
                return JsonError(400, "bad_request", "path is required");
            }
            const auto read =
                m_Devices->ReadVisualProjectFile(id, relative);
            if (!read.ok())
            {
                const bool not_found =
                    read.GetError().code == common::ErrorCode::NotFound;
                return JsonError(not_found ? 404 : 502,
                                 not_found ? "not_found"
                                           : "daemon_read_failed",
                                 read.GetError().message);
            }
            const JsonValue payload = JsonValue::Parse(read.Value());
            if (payload.IsObject() && !payload.BoolOr("ok", true))
            {
                // The typed daemon result reports validation/read failures in
                // the payload; the HTTP surface must still use the matching
                // status instead of hiding a failed read behind 200.
                const std::string code = payload.StringOr("error_code", "");
                const std::string message =
                    payload.StringOr("error", "visual project file read failed");
                if (code == "unsafe_path" || code == "invalid_argument")
                {
                    return JsonError(400, code, message);
                }
                if (code == "not_found")
                {
                    return JsonError(404, code, message);
                }
                if (code == "file_too_large" || code == "too_large")
                {
                    return JsonError(413, code, message);
                }
                return JsonError(502, code.empty() ? "daemon_read_failed"
                                                   : code,
                                 message);
            }
            if (payload.IsObject()
                && payload.IntOr("bytes", 0) > 4 * 1024 * 1024)
            {
                return JsonError(413, "file_too_large",
                                 "file exceeds the 4 MiB console cap");
            }
            return ConsoleResponse{200, response.content_type, read.Value()};
        }
        if (EndsWith(rest, files_suffix))
        {
            const std::string id =
                UrlDecode(rest.substr(0, rest.size() - files_suffix.size()));
            const auto result =
                ConsoleAssets::VisualProjectFiles(m_Options.environment, id);
            return result.ok() ? ConsoleResponse{200, response.content_type,
                                                 result.Value()}
                               : ListError(result.GetError());
        }
        if (EndsWith(rest, relations_suffix))
        {
            const std::string id = UrlDecode(
                rest.substr(0, rest.size() - relations_suffix.size()));
            const auto result = ConsoleAssets::VisualProjectRelations(
                m_Options.environment, id);
            return result.ok() ? ConsoleResponse{200, response.content_type,
                                                 result.Value()}
                               : ListError(result.GetError());
        }
        const std::string id = UrlDecode(rest);
        const auto result =
            ConsoleAssets::VisualProjectDetail(m_Options.environment, id);
        if (!result.ok())
        {
            const bool not_found = result.GetError().code
                == common::ErrorCode::NotFound;
            return JsonError(not_found ? 404 : 500,
                             not_found ? "not_found" : "query_failed",
                             result.GetError().message);
        }
        return ConsoleResponse{200, response.content_type, result.Value()};
    }
    if (path == "/api/display/runtime")
    {
        const auto result = ConsoleAssets::DisplayRuntime(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/display/events")
    {
        const ListParse list = ParseListOptions(
            parameters, {"limit", "cursor", "q", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = ConsoleAssets::DisplayEvents(
            m_Options.environment, list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/display/cycles")
    {
        const auto result = ConsoleAssets::DisplayCycles(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/prompts/visual")
    {
        const auto result = ConsoleAssets::PromptsVisual(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/metrics/turns")
    {
        const ListParse list = ParseListOptions(
            parameters, {"limit", "cursor", "q", "from", "until"});
        if (!list.ok())
        {
            return JsonError(400, list.code, list.message);
        }
        const auto result = ConsoleAssets::MetricsTurns(
            m_Options.environment, list.options);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/metrics/summary")
    {
        const auto result =
            ConsoleAssets::MetricsSummary(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/metrics/benchmarks")
    {
        const auto result =
            ConsoleAssets::MetricsBenchmarks(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/assets/static")
    {
        const auto result =
            ConsoleAssets::StaticAssets(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (StartsWith(path, "/api/assets/static/") && EndsWith(path, "/file"))
    {
        const std::string id = UrlDecode(
            path.substr(19, path.size() - 19 - 5));
        const auto found = parameters.find("path");
        if (found == parameters.end() || found->second.empty())
        {
            return JsonError(400, "invalid_argument",
                             "path query parameter is required");
        }
        const auto result = ConsoleAssets::ReadStaticAsset(
            m_Options.environment, id, found->second, 4u * 1024u * 1024u);
        if (!result.ok())
        {
            switch (result.GetError().code)
            {
            case common::ErrorCode::NotFound:
                return JsonError(404, "not_found",
                                 result.GetError().message);
            case common::ErrorCode::PermissionDenied:
                return JsonError(403, "forbidden",
                                 result.GetError().message);
            case common::ErrorCode::InvalidArgument:
                return JsonError(400, "invalid_argument",
                                 result.GetError().message);
            default:
                return JsonError(500, "query_failed",
                                 result.GetError().message);
            }
        }
        ConsoleResponse file;
        file.content_type = result.Value().content_type;
        file.body = result.Value().body;
        return file;
    }
    if (StartsWith(path, "/api/assets/static/"))
    {
        const std::string id = UrlDecode(path.substr(19));
        const auto result =
            ConsoleAssets::StaticAssetPackage(m_Options.environment, id);
        if (!result.ok())
        {
            const bool not_found = result.GetError().code
                == common::ErrorCode::NotFound;
            return JsonError(not_found ? 404 : 500,
                             not_found ? "not_found" : "query_failed",
                             result.GetError().message);
        }
        return ConsoleResponse{200, response.content_type, result.Value()};
    }
    if (path == "/api/assets/third-party")
    {
        const auto result =
            ConsoleAssets::ThirdPartyAssets(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/assets/licenses/summary")
    {
        const auto result =
            ConsoleAssets::LicensesSummary(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/assets/licenses/report")
    {
        const auto result =
            ConsoleAssets::LicensesReport(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/knowledge/visual")
    {
        const auto result =
            ConsoleAssets::KnowledgeVisual(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (StartsWith(path, "/api/knowledge/visual/"))
    {
        const std::string id = UrlDecode(path.substr(22));
        const auto result =
            ConsoleAssets::KnowledgeCard(m_Options.environment, id);
        if (!result.ok())
        {
            const bool not_found = result.GetError().code
                == common::ErrorCode::NotFound;
            return JsonError(not_found ? 404 : 500,
                             not_found ? "not_found" : "query_failed",
                             result.GetError().message);
        }
        return ConsoleResponse{200, response.content_type, result.Value()};
    }
    if (path == "/api/storage/overview")
    {
        const auto result =
            ConsoleAssets::StorageOverview(m_Options.environment);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    if (path == "/api/storage/health")
    {
        for (const auto& entry : parameters)
        {
            if (entry.first != "check")
            {
                return JsonError(400, "unknown_parameter",
                                 "unknown query parameter: " + entry.first);
            }
        }
        // Integrity is never polled: the only integrity scan runs when the
        // user explicitly asks for it. Without that the response is not_run,
        // never the last in-memory result and never an invented "healthy".
        const bool check = ParameterOr(parameters, "check", "0") == "1";
        const auto result =
            ConsoleAssets::StorageHealth(m_Options.environment, check);
        return result.ok() ? ConsoleResponse{200, response.content_type,
                                             result.Value()}
                           : JsonError(500, "query_failed",
                                       result.GetError().message);
    }
    return JsonError(404, "not_found", "no such console route");
}

ConsoleResponse ConsoleServer::RouteMemory(const ConsoleRequest& request)
{
    if (!IsSameOrigin(request))
    {
        return JsonError(403, "cross_origin_rejected",
                         "cross-origin memory requests are refused");
    }
    if (!IsJsonContentType(request))
    {
        return JsonError(400, "bad_request",
                         "memory requests must be application/json");
    }
    JsonValue body;
    if (!JsonValue::TryParse(request.body, body) || !body.IsObject())
    {
        return JsonError(400, "bad_request",
                         "request body is not a JSON object");
    }
    // A same-origin console action is an explicit user action. Only this
    // server, never the browser, adds the consent bit; MemoryManager still
    // rejects personal writes without it.
    JsonValue::Object payload = body.Members();
    payload["consent"] = JsonValue(true);
    const common::Result<std::string> forwarded =
        m_Devices->MemoryCommand(JsonValue(std::move(payload)).Dump());
    if (!forwarded.ok())
    {
        return JsonError(StatusForError(forwarded.GetError().code),
                         common::ErrorCodeName(forwarded.GetError().code),
                         forwarded.GetError().message);
    }
    return ConsoleResponse{200, "application/json; charset=utf-8",
                           forwarded.Value()};
}

ConsoleResponse ConsoleServer::RouteKnowledge(const std::string& path,
                                              const ConsoleRequest& request)
{
    if (!IsSameOrigin(request))
    {
        return JsonError(403, "cross_origin_rejected",
                         "cross-origin knowledge writes are refused");
    }
    if (!IsJsonContentType(request))
    {
        return JsonError(400, "bad_request",
                         "knowledge writes must be application/json");
    }
    constexpr const char* kPrefix = "/api/knowledge/cards/";
    const std::string rest = path.substr(std::string_view(kPrefix).size());
    const std::size_t slash = rest.find('/');
    const std::string card_id = UrlDecode(rest.substr(0, slash));
    const std::string action =
        slash == std::string::npos ? std::string() : rest.substr(slash + 1);

    common::Result<std::string> result = common::Result<std::string>::Err(
        common::MakeError(common::ErrorCode::NotFound,
                          "unknown knowledge action"));
    if (action.empty())
    {
        result = ConsoleAssets::KnowledgeCreate(m_Options.environment, card_id,
                                                request.body);
    }
    else if (action == "update")
    {
        result = ConsoleAssets::KnowledgeUpdate(m_Options.environment, card_id,
                                                request.body);
    }
    else if (action == "archive")
    {
        result = ConsoleAssets::KnowledgeArchive(m_Options.environment,
                                                 card_id);
    }
    else if (action == "restore")
    {
        result = ConsoleAssets::KnowledgeRestore(m_Options.environment,
                                                 card_id);
    }
    else if (action.rfind("versions/", 0) == 0
             && EndsWith(action, "/restore"))
    {
        const std::string number = action.substr(
            9, action.size() - 9 - std::string("/restore").size());
        char* end = nullptr;
        const long revision = std::strtol(number.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || revision <= 0 || revision > 100000)
        {
            return JsonError(400, "bad_request", "invalid revision");
        }
        result = ConsoleAssets::KnowledgeRestoreVersion(
            m_Options.environment, card_id, static_cast<int>(revision));
    }
    if (!result.ok())
    {
        const common::Error& error = result.GetError();
        return JsonError(StatusForError(error.code),
                         common::ErrorCodeName(error.code), error.message);
    }
    return ConsoleResponse{200, "application/json; charset=utf-8",
                           result.Value()};
}

ConsoleResponse ConsoleServer::RouteVisualLifecycle(
    const std::string& artifact_id, const ConsoleRequest& request)
{
    if (!IsSameOrigin(request))
    {
        return JsonError(403, "cross_origin_rejected",
                         "cross-origin lifecycle requests are refused");
    }
    if (!IsJsonContentType(request))
    {
        return JsonError(400, "bad_request",
                         "lifecycle requests must be application/json");
    }
    if (artifact_id.empty() || artifact_id.size() > 200)
    {
        return JsonError(400, "bad_request", "invalid artifact id");
    }
    JsonValue body;
    if (!JsonValue::TryParse(request.body, body) || !body.IsObject())
    {
        return JsonError(400, "bad_request",
                         "request body is not a JSON object");
    }
    protocol::VisualLifecycleRequest lifecycle;
    lifecycle.action = body.StringOr("action", std::string());
    lifecycle.artifact_id = artifact_id;
    lifecycle.idempotency_key =
        body.StringOr("idempotency_key", std::string());
    lifecycle.operation_id = body.StringOr("operation_id", std::string());
    lifecycle.expected_state = body.StringOr("expected_state", std::string());
    // DeviceClient re-encodes through the protocol codec, which enforces the
    // action set and bounded ids; the library checks the actual transition
    // and expected state.
    const common::Result<std::string> forwarded =
        m_Devices->VisualProjectLifecycle(lifecycle);
    if (!forwarded.ok())
    {
        return JsonError(StatusForError(forwarded.GetError().code),
                         common::ErrorCodeName(forwarded.GetError().code),
                         forwarded.GetError().message);
    }
    JsonValue document;
    if (!JsonValue::TryParse(forwarded.Value(), document) || !document.IsObject())
    {
        return JsonError(502, "bridge_response_invalid",
                         "the bridge returned a non-object lifecycle result");
    }
    if (!document.BoolOr("ok", false))
    {
        const std::string code = document.StringOr("error_code", "");
        const std::string message =
            document.StringOr("error", "lifecycle change failed");
        if (code == "not_found")
        {
            return JsonError(404, code, message);
        }
        if (code == "invalid_argument")
        {
            return JsonError(400, code, message);
        }
        if (code == "invalid_state" || code == "state_conflict"
            || code == "idempotency_conflict")
        {
            return JsonError(409, code, message);
        }
        if (code == "unavailable" || code == "lifecycle_state_unavailable")
        {
            return JsonError(503, code, message);
        }
        return JsonError(502, code.empty() ? "lifecycle_failed" : code,
                         message);
    }
    Object root;
    root["accepted"] = JsonValue(true);
    root["requested_at_ms"] = JsonValue(common::UnixMillis(common::Now()));
    root["result"] = document;
    return ConsoleResponse{200, "application/json; charset=utf-8",
                           JsonValue(std::move(root)).Dump()};
}

ConsoleResponse ConsoleServer::RouteDeviceControl(
    const std::string& path, const ConsoleRequest& request)
{
    if (path == "/api/home/setup")
    {
        return RouteHomeSetup(request);
    }
    if (path != "/api/devices/power" && path != "/api/devices/brightness")
    {
        return JsonError(404, "not_found", "no such console route");
    }
    if (!IsSameOrigin(request))
    {
        return JsonError(403, "cross_origin_rejected",
                         "cross-origin control requests are refused");
    }
    if (!IsJsonContentType(request))
    {
        return JsonError(400, "bad_request",
                         "control requests must be application/json");
    }
    JsonValue body;
    if (!JsonValue::TryParse(request.body, body) || !body.IsObject())
    {
        return JsonError(400, "bad_request",
                         "request body is not a JSON object");
    }
    const std::string device_id = body.StringOr("device_id", std::string());
    if (device_id.empty())
    {
        return JsonError(400, "bad_request", "device_id is required");
    }

    bool on = false;
    int brightness = 0;
    if (path == "/api/devices/power")
    {
        const JsonValue* value = body.Find("on");
        if (value == nullptr || !value->IsBool())
        {
            return JsonError(400, "bad_request", "on must be a boolean");
        }
        on = value->AsBool();
    }
    else
    {
        const JsonValue* value = body.Find("brightness");
        if (value == nullptr || !value->IsInt() || value->AsInt() < 0
            || value->AsInt() > 100)
        {
            return JsonError(400, "bad_request",
                             "brightness must be an integer 0..100");
        }
        brightness = static_cast<int>(value->AsInt());
    }

    const auto result = path == "/api/devices/power"
        ? m_Devices->SetPower(device_id, on)
        : m_Devices->SetBrightness(device_id, brightness);
    if (!result.ok())
    {
        return JsonError(StatusForError(result.GetError().code),
                         common::ErrorCodeName(result.GetError().code),
                         result.GetError().message);
    }
    Object root;
    root["status"] = JsonValue(result.Value().status);
    root["message"] = JsonValue(result.Value().message);
    root["accepted"] = JsonValue(result.Value().accepted);
    root["verified"] = JsonValue(result.Value().verified);
    return ConsoleResponse{200, "application/json; charset=utf-8",
                           JsonValue(std::move(root)).Dump()};
}

ConsoleResponse ConsoleServer::RouteAssistantSettings(
    const ConsoleRequest& request)
{
    if (!IsSameOrigin(request))
    {
        return JsonError(403, "cross_origin_rejected",
                         "cross-origin settings requests are refused");
    }
    if (!IsJsonContentType(request))
    {
        return JsonError(400, "bad_request",
                         "settings requests must be application/json");
    }
    JsonValue body;
    if (!JsonValue::TryParse(request.body, body) || !body.IsObject())
    {
        return JsonError(400, "bad_request",
                         "request body is not a JSON object");
    }
    const std::string runtime_dir = m_Options.environment.runtime_dir;
    if (runtime_dir.empty())
    {
        return JsonError(500, "runtime_missing",
                         "the console is not running from a Klina runtime "
                         "directory");
    }

    intelligence::AssistantBook book;
    const common::Result<intelligence::AssistantBook> loaded =
        intelligence::LoadAssistantBook(runtime_dir);
    if (loaded.ok())
    {
        book = loaded.Value();
    }
    else if (loaded.GetError().code != common::ErrorCode::NotFound)
    {
        return JsonError(500, "assistant_config_invalid",
                         loaded.GetError().message);
    }

    const std::string action = body.StringOr("action", "");
    if (action == "select" || action == "delete")
    {
        const JsonValue* id_value = body.Find("id");
        if (id_value == nullptr || !id_value->IsString()
            || Trim(id_value->AsString()).empty())
        {
            return JsonError(400, "invalid_id", "id must be a profile id");
        }
        const std::string id = Trim(id_value->AsString());
        std::size_t index = book.profiles.size();
        for (std::size_t i = 0; i < book.profiles.size(); ++i)
        {
            if (book.profiles[i].id == id)
            {
                index = i;
                break;
            }
        }
        if (index == book.profiles.size())
        {
            return JsonError(404, "assistant_not_found", "助手不存在");
        }
        if (action == "select")
        {
            // Never switch to a profile the daemon cannot run. Selecting it
            // would otherwise succeed silently and every following turn would
            // fail with "远程模型密钥不可用" from the daemon.
            const intelligence::AssistantConfig& target =
                book.profiles[index].config;
            if (intelligence::AssistantModeRequiresKey(target.mode)
                && target.credential.empty())
            {
                return JsonError(409, "assistant_not_configured",
                                 "该助手还没有保存 API Key，请先编辑并填写密钥");
            }
            if (!target.credential.empty()
                && !CredentialAvailable(runtime_dir, target.credential))
            {
                return JsonError(
                    409, "credential_missing",
                    "该助手的 API Key 已丢失（凭据文件不存在），请重新保存 "
                    "API Key 后再切换");
            }
            if (!target.executor_credential.empty()
                && !CredentialAvailable(runtime_dir, target.executor_credential))
            {
                return JsonError(
                    409, "executor_credential_missing",
                    "该助手的执行器密钥已丢失，请重新保存后再切换");
            }
            book.selected_id = id;
            const common::Result<void> written =
                intelligence::WriteAssistantBook(runtime_dir, book);
            if (!written.ok())
            {
                return JsonError(500, "assistant_config_failed",
                                 written.GetError().message);
            }
            return ConsoleResponse{200, "application/json; charset=utf-8",
                                   AssistantSettingsJson(book, runtime_dir)};
        }
        const std::string removed_credential =
            book.profiles[index].config.credential;
        const std::string removed_executor_credential =
            book.profiles[index].config.executor_credential;
        book.profiles.erase(book.profiles.begin()
                            + static_cast<std::ptrdiff_t>(index));
        if (book.selected_id == id)
        {
            book.selected_id =
                book.profiles.empty() ? std::string()
                                      : book.profiles.front().id;
        }
        const common::Result<void> written =
            intelligence::WriteAssistantBook(runtime_dir, book);
        if (!written.ok())
        {
            return JsonError(500, "assistant_config_failed",
                             written.GetError().message);
        }
        EraseUnusedCredential(runtime_dir, book, removed_credential);
        EraseUnusedCredential(runtime_dir, book,
                              removed_executor_credential);
        return ConsoleResponse{200, "application/json; charset=utf-8",
                               AssistantSettingsJson(book, runtime_dir)};
    }
    if (action == "appearance")
    {
        // Local presentation only: voice and accents are shared by every
        // profile, so they are saved without touching the profile list.
        intelligence::AssistantAppearance appearance = book.appearance;
        const JsonValue* voice_value = body.Find("voice");
        if (voice_value != nullptr)
        {
            if (!voice_value->IsString())
            {
                return JsonError(400, "invalid_voice", "voice must be a string");
            }
            appearance.voice = Trim(voice_value->AsString());
        }
        const JsonValue* subtitles_value = body.Find("subtitles");
        if (subtitles_value != nullptr)
        {
            if (!subtitles_value->IsBool())
            {
                return JsonError(400, "invalid_subtitles",
                                 "subtitles must be a boolean");
            }
            appearance.subtitles = subtitles_value->AsBool();
        }
        // Kernel accents are independent switches; any key left out keeps its
        // current value, and a non-boolean is rejected instead of coerced.
        const JsonValue* effects_value = body.Find("effects");
        if (effects_value != nullptr)
        {
            if (!effects_value->IsObject())
            {
                return JsonError(400, "invalid_effects",
                                 "effects must be an object");
            }
            struct EffectField
            {
                const char* key;
                bool* target;
            };
            const EffectField fields[] = {
                {"core_glow", &appearance.effects.coreGlow},
                {"highlight_core", &appearance.effects.highlightCore},
                {"horizontal_streak", &appearance.effects.horizontalStreak},
                {"vertical_pillar", &appearance.effects.verticalPillar},
                {"energy_rays", &appearance.effects.energyRays},
            };
            for (const EffectField& field : fields)
            {
                const JsonValue* value = effects_value->Find(field.key);
                if (value == nullptr)
                {
                    continue;
                }
                if (!value->IsBool())
                {
                    return JsonError(400, "invalid_effects",
                                     "effect switches must be booleans");
                }
                *field.target = value->AsBool();
            }
            // Highlight tuning sliders. They are clamped rather than refused
            // so a stale client cannot make the core disappear entirely.
            const JsonValue* brightness_value =
                effects_value->Find("highlight_brightness");
            if (brightness_value != nullptr)
            {
                if (!brightness_value->IsNumber())
                {
                    return JsonError(400, "invalid_effects",
                                     "highlight_brightness must be a number");
                }
                appearance.effects.highlightBrightness =
                    std::clamp(brightness_value->AsDouble(1.0), 0.1, 2.0);
            }
            const JsonValue* size_value =
                effects_value->Find("highlight_size");
            if (size_value != nullptr)
            {
                if (!size_value->IsNumber())
                {
                    return JsonError(400, "invalid_effects",
                                     "highlight_size must be a number");
                }
                appearance.effects.highlightSize =
                    std::clamp(size_value->AsDouble(1.0), 0.3, 3.0);
            }
        }
        std::string appearance_error;
        if (!intelligence::ValidateAssistantVoice(appearance.voice,
                                                  &appearance_error))
        {
            return JsonError(400, "invalid_voice", appearance_error);
        }
        book.appearance = appearance;
        const common::Result<void> written =
            intelligence::WriteAssistantBook(runtime_dir, book);
        if (!written.ok())
        {
            return JsonError(500, "assistant_config_failed",
                             written.GetError().message);
        }
        return ConsoleResponse{200, "application/json; charset=utf-8",
                               AssistantSettingsJson(book, runtime_dir)};
    }
    if (action == "experience")
    {
        // Post-answer behaviour is desktop policy, shared like appearance.
        // Numeric fields are clamped to the documented limits; a wrong type is
        // refused instead of coerced, and a failed write leaves the old block
        // on disk untouched.
        intelligence::AssistantExperience experience = book.experience;
        const JsonValue* mode_value = body.Find("post_answer_mode");
        if (mode_value != nullptr)
        {
            if (!mode_value->IsString())
            {
                return JsonError(400, "invalid_experience",
                                 "post_answer_mode must be a string");
            }
            experience.postAnswerMode = Trim(mode_value->AsString());
        }
        const JsonValue* exploration_value = body.Find("exploration");
        if (exploration_value != nullptr)
        {
            if (!exploration_value->IsObject())
            {
                return JsonError(400, "invalid_experience",
                                 "exploration must be an object");
            }
            struct BoolField
            {
                const char* key;
                bool* target;
            };
            const BoolField switches[] = {
                {"enabled", &experience.exploration.enabled},
                {"invert_y", &experience.exploration.invertY},
                {"collision_enabled",
                 &experience.exploration.collisionEnabled},
            };
            for (const BoolField& field : switches)
            {
                const JsonValue* value = exploration_value->Find(field.key);
                if (value == nullptr)
                {
                    continue;
                }
                if (!value->IsBool())
                {
                    return JsonError(400, "invalid_experience",
                                     "exploration switches must be booleans");
                }
                *field.target = value->AsBool();
            }
            struct NumberField
            {
                const char* key;
                double* target;
                double low;
                double high;
            };
            const NumberField numbers[] = {
                {"inactivity_timeout_seconds",
                 &experience.exploration.inactivityTimeoutSeconds, 30.0,
                 3600.0},
                {"mouse_sensitivity",
                 &experience.exploration.mouseSensitivity, 0.02, 1.0},
                {"move_speed", &experience.exploration.moveSpeed, 0.2, 20.0},
                {"sprint_multiplier",
                 &experience.exploration.sprintMultiplier, 1.0, 6.0},
            };
            for (const NumberField& field : numbers)
            {
                const JsonValue* value = exploration_value->Find(field.key);
                if (value == nullptr)
                {
                    continue;
                }
                if (!value->IsNumber())
                {
                    return JsonError(400, "invalid_experience",
                                     "exploration values must be numbers");
                }
                *field.target = std::clamp(value->AsDouble(field.low),
                                           field.low, field.high);
            }
        }
        std::string experience_error;
        if (!intelligence::ValidateAssistantExperience(experience,
                                                       &experience_error))
        {
            return JsonError(400, "invalid_experience", experience_error);
        }
        experience.revision = std::max(
            book.experience.revision + 1,
            common::UnixMillis(common::Now()));
        book.experience = experience;
        const common::Result<void> written =
            intelligence::WriteAssistantBook(runtime_dir, book);
        if (!written.ok())
        {
            return JsonError(500, "assistant_config_failed",
                             written.GetError().message);
        }
        return ConsoleResponse{200, "application/json; charset=utf-8",
                               AssistantSettingsJson(book, runtime_dir)};
    }
    if (!action.empty() && action != "save")
    {
        return JsonError(
            400, "invalid_action",
            "action must be save, select, delete, appearance or experience");
    }

    std::size_t profile_index = book.profiles.size();
    if (action == "save")
    {
        const JsonValue* id_value = body.Find("id");
        if (id_value != nullptr)
        {
            if (!id_value->IsString())
            {
                return JsonError(400, "invalid_id",
                                 "id must be a profile id");
            }
            const std::string id = Trim(id_value->AsString());
            if (!id.empty())
            {
                for (std::size_t i = 0; i < book.profiles.size(); ++i)
                {
                    if (book.profiles[i].id == id)
                    {
                        profile_index = i;
                        break;
                    }
                }
                if (profile_index == book.profiles.size())
                {
                    return JsonError(404, "assistant_not_found", "助手不存在");
                }
            }
        }
    }
    else if (!body.Find("name") && book.Selected() != nullptr)
    {
        // Legacy single-config saves update the selected profile.
        for (std::size_t i = 0; i < book.profiles.size(); ++i)
        {
            if (&book.profiles[i] == book.Selected())
            {
                profile_index = i;
                break;
            }
        }
    }
    const bool creating = profile_index == book.profiles.size();
    if (creating && book.profiles.size() >= intelligence::kMaxAssistantProfiles)
    {
        return JsonError(400, "too_many_profiles",
                         "助手数量已达到上限");
    }
    intelligence::AssistantProfile draft;
    if (!creating)
    {
        draft = book.profiles[profile_index];
    }
    else
    {
        draft.id = intelligence::NewAssistantProfileId();
    }
    intelligence::AssistantConfig& config = draft.config;
    const std::string previous_credential = config.credential;
    const std::string previous_executor_credential =
        config.executor_credential;

    const JsonValue* mode_value = body.Find("mode");
    if (mode_value != nullptr)
    {
        if (!mode_value->IsString()
            || !intelligence::TryParseAssistantMode(mode_value->AsString(),
                                                     config.mode))
        {
            return JsonError(400, "invalid_mode",
                             "mode must be local_model, remote_model or "
                             "external_agent");
        }
    }
    const JsonValue* url_value = body.Find("base_url");
    if (url_value != nullptr)
    {
        if (!url_value->IsString())
        {
            return JsonError(400, "invalid_url", "base_url must be a string");
        }
        const std::string url = Trim(url_value->AsString());
        if (!url.empty())
        {
            std::string error;
            if (!intelligence::ValidateAssistantBaseUrl(url, &error))
            {
                return JsonError(400, "invalid_url", error);
            }
        }
        config.base_url = url;
    }
    const JsonValue* model_value = body.Find("model");
    if (model_value != nullptr)
    {
        if (!model_value->IsString())
        {
            return JsonError(400, "invalid_model",
                             "model must be a string");
        }
        const std::string model = Trim(model_value->AsString());
        if (!model.empty())
        {
            std::string error;
            if (!intelligence::ValidateAssistantModel(model, &error))
            {
                return JsonError(400, "invalid_model", error);
            }
        }
        config.model = model;
    }
    const JsonValue* executor_value = body.Find("executor");
    if (executor_value != nullptr)
    {
        if (!executor_value->IsString()
            || !intelligence::TryParseAssistantExecutor(
                executor_value->AsString(), config.executor))
        {
            return JsonError(400, "invalid_executor",
                             "executor must be builtin or claude_code");
        }
    }
    const JsonValue* permission_value = body.Find("permission");
    if (permission_value != nullptr)
    {
        if (!permission_value->IsString()
            || !intelligence::TryParseAssistantPermission(
                permission_value->AsString(), config.permission))
        {
            return JsonError(400, "invalid_permission",
                             "permission must be ask, edits, auto or full");
        }
    }
    const JsonValue* endpoint_value = body.Find("executor_endpoint");
    if (endpoint_value != nullptr)
    {
        if (!endpoint_value->IsString())
        {
            return JsonError(400, "invalid_executor_endpoint",
                             "executor_endpoint must be a string");
        }
        const std::string endpoint = Trim(endpoint_value->AsString());
        if (!endpoint.empty())
        {
            std::string error;
            if (!intelligence::ValidateAssistantBaseUrl(endpoint, &error))
            {
                return JsonError(400, "invalid_executor_endpoint", error);
            }
        }
        config.executor_endpoint = endpoint;
    }
    const JsonValue* name_value = body.Find("name");
    if (name_value != nullptr)
    {
        if (!name_value->IsString())
        {
            return JsonError(400, "invalid_name", "name must be a string");
        }
        const std::string name = Trim(name_value->AsString());
        std::string name_error;
        if (!intelligence::ValidateAssistantProfileName(name, &name_error))
        {
            return JsonError(400, "invalid_name", name_error);
        }
        draft.name = name;
    }

    std::string new_key;
    const JsonValue* key_value = body.Find("api_key");
    if (key_value != nullptr)
    {
        if (!key_value->IsString())
        {
            return JsonError(400, "invalid_key", "api_key must be a string");
        }
        new_key = key_value->AsString();
        if (new_key.size() > 4096 || HasControlOrSpace(new_key))
        {
            return JsonError(400, "invalid_key",
                             "API key is empty or contains whitespace");
        }
    }
    const bool clear_key = body.BoolOr("clear_key", false);

    std::string new_executor_key;
    const JsonValue* executor_key_value = body.Find("executor_key");
    if (executor_key_value != nullptr)
    {
        if (!executor_key_value->IsString())
        {
            return JsonError(400, "invalid_executor_key",
                             "executor_key must be a string");
        }
        new_executor_key = executor_key_value->AsString();
        if (new_executor_key.size() > 4096
            || HasControlOrSpace(new_executor_key))
        {
            return JsonError(400, "invalid_executor_key",
                             "executor key is empty or contains whitespace");
        }
    }
    const bool clear_executor_key = body.BoolOr("clear_executor_key", false);

    // Each mode has its own required fields. Validating before storing the key
    // avoids leaving an orphaned secret behind a rejected save.
    if (config.base_url.empty())
    {
        return JsonError(400, "invalid_url", "请填写接口地址");
    }
    if (intelligence::AssistantModeUsesModel(config.mode)
        && config.model.empty())
    {
        return JsonError(400, "invalid_model", "请填写模型名称");
    }
    // A reference whose file vanished is not a saved key: the daemon would
    // reject it on the next turn. Require a fresh secret instead of silently
    // re-saving a profile that cannot run.
    const bool existing_key_usable = !config.credential.empty()
        && CredentialAvailable(runtime_dir, config.credential);
    const bool has_key_after = !new_key.empty()
        || (!clear_key && existing_key_usable);
    if (intelligence::AssistantModeRequiresKey(config.mode) && !has_key_after)
    {
        if (!config.credential.empty() && !clear_key)
        {
            return JsonError(400, "missing_key",
                             "该模型的 API Key 已丢失，请重新填写 API Key");
        }
        return JsonError(400, "missing_key", "远程模型需要 API Key");
    }
    std::string combination_error;
    if (!intelligence::ValidateAssistantCombination(config, &combination_error))
    {
        return JsonError(400, "invalid_combination", combination_error);
    }
    if (draft.name.empty())
    {
        draft.name = intelligence::AssistantProfileDefaultName(config);
    }

    std::string stored_credential;
    if (!new_key.empty())
    {
        credentials::FileCredentialStore store(runtime_dir);
        const common::Result<security::CredentialRef> stored =
            store.Store(new_key);
        if (!stored.ok())
        {
            return JsonError(500, "credential_store_failed",
                             stored.GetError().message);
        }
        stored_credential = stored.Value().id;
        config.credential = stored_credential;
    }
    else if (clear_key)
    {
        config.credential.clear();
    }
    else if (!config.credential.empty() && !existing_key_usable)
    {
        // Modes that do not need a key can still carry a dead reference from
        // an earlier save; drop it so the profile describes real state.
        config.credential.clear();
    }

    std::string stored_executor_credential;
    if (!new_executor_key.empty())
    {
        credentials::FileCredentialStore store(runtime_dir);
        const common::Result<security::CredentialRef> stored =
            store.Store(new_executor_key);
        if (!stored.ok())
        {
            if (!stored_credential.empty())
            {
                credentials::FileCredentialStore rollback(runtime_dir);
                static_cast<void>(rollback.Erase(
                    security::CredentialRef{stored_credential}));
            }
            return JsonError(500, "credential_store_failed",
                             stored.GetError().message);
        }
        stored_executor_credential = stored.Value().id;
        config.executor_credential = stored_executor_credential;
    }
    else if (clear_executor_key)
    {
        config.executor_credential.clear();
    }
    else if (!config.executor_credential.empty()
             && !CredentialAvailable(runtime_dir,
                                     config.executor_credential))
    {
        config.executor_credential.clear();
    }

    if (creating)
    {
        book.profiles.push_back(draft);
        book.selected_id = draft.id;
    }
    else
    {
        book.profiles[profile_index] = draft;
    }
    const common::Result<void> written =
        intelligence::WriteAssistantBook(runtime_dir, book);
    if (!written.ok())
    {
        if (!stored_credential.empty())
        {
            credentials::FileCredentialStore store(runtime_dir);
            static_cast<void>(store.Erase(
                security::CredentialRef{stored_credential}));
        }
        if (!stored_executor_credential.empty())
        {
            credentials::FileCredentialStore store(runtime_dir);
            static_cast<void>(store.Erase(
                security::CredentialRef{stored_executor_credential}));
        }
        return JsonError(500, "assistant_config_failed",
                         written.GetError().message);
    }
    if (previous_credential != config.credential)
    {
        EraseUnusedCredential(runtime_dir, book, previous_credential);
    }
    if (previous_executor_credential != config.executor_credential)
    {
        EraseUnusedCredential(runtime_dir, book,
                              previous_executor_credential);
    }
    return ConsoleResponse{200, "application/json; charset=utf-8",
                           AssistantSettingsJson(book, runtime_dir)};
}

ConsoleResponse ConsoleServer::RouteAssistantTurn(
    const ConsoleRequest& request)
{
    if (!IsSameOrigin(request))
    {
        return JsonError(403, "cross_origin_rejected",
                         "cross-origin assistant requests are refused");
    }
    if (!IsJsonContentType(request))
    {
        return JsonError(400, "bad_request",
                         "assistant requests must be application/json");
    }
    if (!m_Running.load())
    {
        return JsonError(503, "assistant_unavailable",
                         "缺少助手服务：控制台未运行");
    }
    JsonValue body;
    if (!JsonValue::TryParse(request.body, body) || !body.IsObject())
    {
        return JsonError(400, "bad_request",
                         "request body is not a JSON object");
    }
    const JsonValue* value = body.Find("utterance");
    if (value == nullptr || !value->IsString())
    {
        return JsonError(400, "bad_request", "utterance is required");
    }
    const std::string utterance = Trim(value->AsString());
    if (utterance.empty())
    {
        return JsonError(400, "empty_utterance", "指令不能为空");
    }
    if (utterance.size() > 1000)
    {
        return JsonError(400, "utterance_too_long", "指令不能超过 1000 个字符");
    }
    for (const char character : utterance)
    {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte == 0x7f)
        {
            return JsonError(400, "invalid_utterance",
                             "指令不能包含控制字符");
        }
    }

    const std::string job_id = common::Uuid::Generate().ToString();
    const std::int64_t now = common::UnixMillis(common::Now());
    {
        std::lock_guard<std::mutex> lock(m_TurnMutex);
        for (auto it = m_Turns.begin(); it != m_Turns.end();)
        {
            const bool expired = it->second.done
                && now - it->second.created_ms > 600000;
            if (expired)
            {
                it = m_Turns.erase(it);
            }
            else
            {
                ++it;
            }
        }
        // The same question may arrive twice: a double submit, a reloaded
        // page, or two console tabs. While the first job is still running,
        // answer with that job instead of queueing a second paid turn. A
        // finished job is not reused, so asking again deliberately works.
        for (const auto& entry : m_Turns)
        {
            const TurnJob& existing = entry.second;
            // A running job that never finishes must not block the question
            // forever; after ten minutes a repeat is treated as a fresh
            // attempt.
            if (!existing.done && existing.utterance == utterance
                && now - existing.created_ms <= 600000)
            {
                Object root;
                root["state"] = JsonValue("running");
                root["job_id"] = JsonValue(entry.first);
                root["deduplicated"] = JsonValue(true);
                return ConsoleResponse{
                    202, "application/json; charset=utf-8",
                    JsonValue(std::move(root)).Dump()};
            }
        }
        TurnJob job;
        job.created_ms = now;
        job.utterance = utterance;
        m_Turns.emplace(job_id, std::move(job));
        m_TurnQueue.emplace_back(job_id, utterance);
    }
    m_TurnReady.notify_one();

    Object root;
    root["state"] = JsonValue("running");
    root["job_id"] = JsonValue(job_id);
    return ConsoleResponse{202, "application/json; charset=utf-8",
                           JsonValue(std::move(root)).Dump()};
}

ConsoleResponse ConsoleServer::RespondTurnJob(const std::string& job_id)
{
    std::lock_guard<std::mutex> lock(m_TurnMutex);
    const auto found = m_Turns.find(job_id);
    if (found == m_Turns.end())
    {
        return JsonError(404, "job_not_found", "未知的助手任务");
    }
    const TurnJob& job = found->second;
    Object root;
    root["job_id"] = JsonValue(job_id);
    if (!job.done)
    {
        root["state"] = JsonValue("running");
        return ConsoleResponse{200, "application/json; charset=utf-8",
                               JsonValue(std::move(root)).Dump()};
    }
    root["state"] = JsonValue("done");
    if (!job.ok)
    {
        std::string code = job.error_code;
        std::string message = job.error_message;
        if (code == "NotFound" || code == "Unavailable")
        {
            code = "assistant_unavailable";
            message = "缺少助手服务：本地守护进程未运行";
        }
        root["ok"] = JsonValue(false);
        Object error;
        error["code"] = JsonValue(code);
        error["message"] = JsonValue(message);
        root["error"] = JsonValue(std::move(error));
        return ConsoleResponse{200, "application/json; charset=utf-8",
                               JsonValue(std::move(root)).Dump()};
    }
    root["ok"] = JsonValue(true);
    root["task_id"] = JsonValue(job.result.task_id);
    root["turn_id"] = JsonValue(job.result.turn_id);
    root["phase"] = JsonValue(job.result.phase);
    root["reply"] = JsonValue(job.result.reply);
    if (!job.result.error.empty())
    {
        root["error"] = JsonValue(job.result.error);
    }
    return ConsoleResponse{200, "application/json; charset=utf-8",
                           JsonValue(std::move(root)).Dump()};
}

void ConsoleServer::TurnLoop()
{
    while (true)
    {
        std::pair<std::string, std::string> queued;
        {
            std::unique_lock<std::mutex> lock(m_TurnMutex);
            m_TurnReady.wait(lock, [this] {
                return m_TurnStop || !m_TurnQueue.empty();
            });
            if (m_TurnStop)
            {
                return;
            }
            queued = std::move(m_TurnQueue.front());
            m_TurnQueue.pop_front();
        }
        const common::Result<AssistantTurnResult> result =
            m_Devices->Turn(queued.second);
        std::lock_guard<std::mutex> lock(m_TurnMutex);
        const auto found = m_Turns.find(queued.first);
        if (found == m_Turns.end())
        {
            continue;
        }
        TurnJob& job = found->second;
        job.done = true;
        if (result.ok())
        {
            job.ok = true;
            job.result = result.Value();
        }
        else
        {
            job.error_code =
                common::ErrorCodeName(result.GetError().code);
            job.error_message = result.GetError().message;
        }
    }
}

ConsoleResponse ConsoleServer::RouteHomeSetup(
    const ConsoleRequest& request)
{
    if (!IsSameOrigin(request))
    {
        return JsonError(403, "cross_origin_rejected",
                         "cross-origin setup requests are refused");
    }
    if (!IsJsonContentType(request))
    {
        return JsonError(400, "bad_request",
                         "setup requests must be application/json");
    }
    JsonValue body;
    if (!JsonValue::TryParse(request.body, body) || !body.IsObject())
    {
        return JsonError(400, "bad_request",
                         "request body is not a JSON object");
    }
    const std::string url = body.StringOr("url", std::string());
    const std::string token = body.StringOr("token", std::string());
    std::string url_error;
    if (!ValidateHomeAssistantUrl(url, &url_error))
    {
        return JsonError(400, "invalid_url", url_error);
    }
    if (token.empty() || token.size() > 4096)
    {
        return JsonError(400, "invalid_token",
                         "a long-lived access token is required");
    }

    const std::string runtime_dir = m_Options.environment.runtime_dir;
    const std::string socket_path = m_Options.environment.socket_path;
    const std::string token_path = m_Options.environment.token_path;
    if (runtime_dir.empty() || socket_path.empty() || token_path.empty())
    {
        return JsonError(500, "runtime_missing",
                         "the console is not running from a Klina runtime "
                         "directory");
    }

    const auto previous = LoadHomeConnection(runtime_dir);
    const bool has_previous = previous.ok();

    // Stop the current daemon first: it may be a simulator daemon or one
    // configured for another HA instance. The request is token-authenticated.
    const common::Result<void> stopped = m_Devices->Shutdown();
    if (!stopped.ok())
    {
        return JsonError(StatusForError(stopped.GetError().code),
                         common::ErrorCodeName(stopped.GetError().code),
                         "cannot stop the current daemon: "
                             + stopped.GetError().message);
    }
    const common::Result<void> gone = WaitForSocketGone(
        socket_path, std::chrono::milliseconds(5000));
    if (!gone.ok())
    {
        if (IsDaemonRunning(socket_path, token_path))
        {
            return JsonError(500, "daemon_stop_timeout",
                             gone.GetError().message);
        }
        // A stale socket file from a crashed daemon; the new daemon replaces
        // it, and removing it here avoids a false "still running" state.
        ::unlink(socket_path.c_str());
    }

    // Credentials are written to files but the config is committed only after
    // the daemon proves it can discover devices. A bad token therefore never
    // becomes the saved connection.
    const auto credentials = StoreHomeCredentials(runtime_dir, token);
    if (!credentials.ok())
    {
        return JsonError(500, "credential_store_failed",
                         credentials.GetError().message);
    }

    const auto cleanup_and_fail =
        [&](int status, const std::string& code,
            const std::string& message) -> ConsoleResponse {
        static_cast<void>(m_Devices->Shutdown());
        static_cast<void>(WaitForSocketGone(
            socket_path, std::chrono::milliseconds(3000)));
        static_cast<void>(
            EraseHomeCredentials(runtime_dir, credentials.Value()));
        if (has_previous)
        {
            const auto daemon =
                LocateDaemonBinary(m_Options.daemon_path);
            if (daemon.ok())
            {
                DaemonLaunchConfig restore;
                restore.daemon_path = daemon.Value();
                restore.runtime_dir = runtime_dir;
                restore.url = previous.Value().url;
                restore.read_credential =
                    previous.Value().read_credential;
                restore.write_credential =
                    previous.Value().write_credential;
                if (SpawnDaemon(restore).ok())
                {
                    static_cast<void>(WaitForDaemon(
                        socket_path, token_path,
                        std::chrono::milliseconds(5000)));
                }
            }
        }
        return JsonError(status, code, message);
    };

    const common::Result<std::string> daemon =
        LocateDaemonBinary(m_Options.daemon_path);
    if (!daemon.ok())
    {
        return cleanup_and_fail(500, "daemon_not_found",
                                daemon.GetError().message);
    }
    DaemonLaunchConfig launch;
    launch.daemon_path = daemon.Value();
    launch.runtime_dir = runtime_dir;
    launch.url = url;
    launch.read_credential = credentials.Value().read_credential;
    launch.write_credential = credentials.Value().write_credential;
    const common::Result<void> spawned = SpawnDaemon(launch);
    if (!spawned.ok())
    {
        return cleanup_and_fail(500, "daemon_start_failed",
                                spawned.GetError().message);
    }
    const common::Result<void> ready = WaitForDaemon(
        socket_path, token_path, std::chrono::milliseconds(15000));
    if (!ready.ok())
    {
        const std::string log = TailDaemonLog(runtime_dir, 4000);
        return cleanup_and_fail(
            500, "daemon_start_failed",
            ready.GetError().message
                + (log.empty() ? std::string() : "\n" + log));
    }

    // The daemon is up; verify that it can authenticate to HA and discover
    // devices. A wrong URL or token surfaces here instead of silently showing
    // an empty device page.
    const auto devices = m_Devices->List(true);
    if (!devices.ok())
    {
        return cleanup_and_fail(
            502, "home_discovery_failed",
            "daemon started, but Home Assistant discovery failed: "
                + devices.GetError().message);
    }
    std::int64_t entity_count = 0;
    const auto entities = m_Devices->ListEntities(true);
    if (entities.ok())
    {
        entity_count = static_cast<std::int64_t>(entities.Value().size());
    }
    const common::Result<void> written =
        WriteHomeConnectionFile(runtime_dir, url, credentials.Value());
    if (!written.ok())
    {
        return cleanup_and_fail(500, "save_failed",
                                written.GetError().message);
    }
    if (has_previous)
    {
        static_cast<void>(EraseHomeCredentials(
            runtime_dir,
            HomeCredentials{previous.Value().read_credential,
                            previous.Value().write_credential}));
    }

    Object root;
    root["ok"] = JsonValue(true);
    root["url"] = JsonValue(url);
    root["devices"] =
        JsonValue(static_cast<std::int64_t>(devices.Value().size()));
    root["entities"] = JsonValue(entity_count);
    return ConsoleResponse{200, "application/json; charset=utf-8",
                           JsonValue(std::move(root)).Dump()};
}

} // namespace klina::console
