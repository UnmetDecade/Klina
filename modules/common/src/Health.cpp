#include "klina/common/Health.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "klina/common/Json.h"

namespace klina::common
{

namespace
{

JsonValue MillisecondsJson(Timestamp time)
{
    return JsonValue(UnixMillis(time));
}

JsonValue ComponentJson(const HealthComponent& component)
{
    JsonValue::Object item;
    item["name"] = JsonValue(component.name);
    item["status"] = JsonValue(HealthStatusName(component.status));
    item["checked_at"] = MillisecondsJson(component.checked_at);
    item["last_success_at"] = MillisecondsJson(component.last_success_at);
    item["last_error_at"] = MillisecondsJson(component.last_error_at);
    item["error_code"] = JsonValue(component.error_code);
    item["error_summary"] = JsonValue(component.error_summary);
    item["impact"] = JsonValue(component.impact);
    return JsonValue(std::move(item));
}

Timestamp TimestampFromJson(const JsonValue& value)
{
    const std::int64_t millis = value.AsInt(0);
    if (millis <= 0)
    {
        return {};
    }
    return Timestamp(std::chrono::milliseconds(millis));
}

HealthStatus StatusFromJson(const JsonValue& value)
{
    HealthStatus status = HealthStatus::Unknown;
    if (value.IsString()
        && TryParseHealthStatus(value.AsString(), status))
    {
        return status;
    }
    return HealthStatus::Unknown;
}

HealthComponent ComponentFromJson(const JsonValue& value)
{
    HealthComponent component;
    if (!value.IsObject())
    {
        return component;
    }
    component.name = value.StringOr("name", std::string());
    component.status = StatusFromJson(
        value.Find("status") != nullptr ? *value.Find("status") : JsonValue());
    const JsonValue* checked = value.Find("checked_at");
    component.checked_at =
        checked != nullptr ? TimestampFromJson(*checked) : Timestamp{};
    const JsonValue* success = value.Find("last_success_at");
    component.last_success_at =
        success != nullptr ? TimestampFromJson(*success) : Timestamp{};
    const JsonValue* error_at = value.Find("last_error_at");
    component.last_error_at =
        error_at != nullptr ? TimestampFromJson(*error_at) : Timestamp{};
    component.error_code = value.StringOr("error_code", std::string());
    component.error_summary = value.StringOr("error_summary", std::string());
    component.impact = value.StringOr("impact", std::string());
    return component;
}

bool FixedProcessName(const std::string& process)
{
    return process == "daemon" || process == "desktop"
        || process == "bridge" || process == "tts";
}

// Every caller has already opened the snapshot file, so "found" stays true
// even when the payload itself cannot be trusted.
Result<HealthSnapshotRead> ReadError(std::string reason)
{
    HealthSnapshotRead read;
    read.found = true;
    read.valid = false;
    read.reason = std::move(reason);
    return Result<HealthSnapshotRead>::Ok(std::move(read));
}

} // namespace

const char* HealthStatusName(HealthStatus status)
{
    switch (status)
    {
    case HealthStatus::Healthy:
        return "healthy";
    case HealthStatus::Degraded:
        return "degraded";
    case HealthStatus::Unavailable:
        return "unavailable";
    case HealthStatus::Unknown:
        return "unknown";
    case HealthStatus::NotConfigured:
        return "not_configured";
    case HealthStatus::NotApplicable:
        return "not_applicable";
    }
    return "unknown";
}

bool TryParseHealthStatus(std::string_view text, HealthStatus& status)
{
    if (text == "healthy")
    {
        status = HealthStatus::Healthy;
    }
    else if (text == "degraded")
    {
        status = HealthStatus::Degraded;
    }
    else if (text == "unavailable")
    {
        status = HealthStatus::Unavailable;
    }
    else if (text == "unknown")
    {
        status = HealthStatus::Unknown;
    }
    else if (text == "not_configured")
    {
        status = HealthStatus::NotConfigured;
    }
    else if (text == "not_applicable")
    {
        status = HealthStatus::NotApplicable;
    }
    else
    {
        return false;
    }
    return true;
}

int HealthStatusSeverity(HealthStatus status)
{
    switch (status)
    {
    case HealthStatus::Healthy:
        return 0;
    case HealthStatus::NotApplicable:
        return 0;
    case HealthStatus::NotConfigured:
        return 1;
    case HealthStatus::Degraded:
        return 2;
    case HealthStatus::Unknown:
        return 3;
    case HealthStatus::Unavailable:
        return 4;
    }
    return 3;
}

Result<void> WriteHealthSnapshot(const std::string& runtime_dir,
                                 const HealthSnapshot& snapshot)
{
    if (runtime_dir.empty() || !FixedProcessName(snapshot.process))
    {
        return Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "health snapshot needs a runtime dir and a fixed process name"));
    }

    std::error_code error;
    const std::filesystem::path directory =
        std::filesystem::path(runtime_dir) / "health";
    std::filesystem::create_directories(directory, error);
    if (error)
    {
        return Result<void>::Err(MakeError(
            ErrorCode::Internal,
            "cannot create the health directory: " + error.message()));
    }
    ::chmod(directory.c_str(), 0700);

    JsonValue::Array components;
    for (const HealthComponent& component : snapshot.components)
    {
        components.push_back(ComponentJson(component));
    }
    JsonValue::Object root;
    root["schema_version"] = JsonValue(snapshot.schema_version);
    root["process"] = JsonValue(snapshot.process);
    root["pid"] = JsonValue(snapshot.pid);
    root["started_at"] = MillisecondsJson(snapshot.started_at);
    root["checked_at"] = MillisecondsJson(snapshot.checked_at);
    root["last_success_at"] = MillisecondsJson(snapshot.last_success_at);
    root["status"] = JsonValue(HealthStatusName(snapshot.status));
    root["components"] = JsonValue(std::move(components));
    root["source"] = JsonValue(snapshot.source);
    root["ttl_seconds"] = JsonValue(snapshot.ttl_seconds);

    const std::filesystem::path target = directory / (snapshot.process + ".json");
    const std::filesystem::path temporary =
        directory / (snapshot.process + ".json.tmp." + std::to_string(::getpid()));
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            return Result<void>::Err(MakeError(
                ErrorCode::Internal,
                "cannot open the temporary health snapshot"));
        }
        const std::string text = JsonValue(std::move(root)).Dump();
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out)
        {
            out.close();
            std::filesystem::remove(temporary, error);
            return Result<void>::Err(MakeError(
                ErrorCode::Internal,
                "cannot write the temporary health snapshot"));
        }
    }
    ::chmod(temporary.c_str(), 0600);
    std::filesystem::rename(temporary, target, error);
    if (error)
    {
        std::filesystem::remove(temporary, error);
        return Result<void>::Err(MakeError(
            ErrorCode::Internal,
            "cannot publish the health snapshot: " + error.message()));
    }
    ::chmod(target.c_str(), 0600);
    return Result<void>::Ok();
}

bool HealthProcessAlive(int pid)
{
    if (pid <= 0)
    {
        return false;
    }
    if (::kill(pid, 0) == 0)
    {
        return true;
    }
    return errno == EPERM;
}

Result<HealthSnapshotRead> ReadHealthSnapshot(const std::string& runtime_dir,
                                              const std::string& process,
                                              Timestamp now)
{
    if (!FixedProcessName(process))
    {
        return Result<HealthSnapshotRead>::Err(MakeError(
            ErrorCode::InvalidArgument, "unknown health process name"));
    }
    HealthSnapshotRead read;
    const std::filesystem::path path =
        std::filesystem::path(runtime_dir) / "health" / (process + ".json");
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        read.reason = "missing";
        return Result<HealthSnapshotRead>::Ok(std::move(read));
    }
    read.found = true;
    std::string text;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0 || size > 256 * 1024)
    {
        return ReadError("invalid_json");
    }
    text.resize(static_cast<std::size_t>(size));
    in.seekg(0, std::ios::beg);
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (!in)
    {
        return ReadError("invalid_json");
    }

    JsonValue document;
    if (!JsonValue::TryParse(text, document) || !document.IsObject())
    {
        return ReadError("invalid_json");
    }
    if (document.StringOr("process", std::string()) != process)
    {
        return ReadError("invalid_json");
    }
    const JsonValue* status = document.Find("status");
    HealthStatus overall = HealthStatus::Unknown;
    if (status == nullptr || !status->IsString()
        || !TryParseHealthStatus(status->AsString(), overall))
    {
        return ReadError("invalid_status");
    }

    HealthSnapshot& snapshot = read.snapshot;
    snapshot.schema_version =
        static_cast<int>(document.IntOr("schema_version", 1));
    snapshot.process = process;
    snapshot.pid = static_cast<int>(document.IntOr("pid", 0));
    const JsonValue* started = document.Find("started_at");
    snapshot.started_at =
        started != nullptr ? TimestampFromJson(*started) : Timestamp{};
    const JsonValue* checked = document.Find("checked_at");
    snapshot.checked_at =
        checked != nullptr ? TimestampFromJson(*checked) : Timestamp{};
    const JsonValue* success = document.Find("last_success_at");
    snapshot.last_success_at =
        success != nullptr ? TimestampFromJson(*success) : Timestamp{};
    snapshot.status = overall;
    snapshot.source = document.StringOr("source", std::string());
    snapshot.ttl_seconds =
        static_cast<int>(document.IntOr("ttl_seconds", 15));
    const JsonValue* components = document.Find("components");
    if (components != nullptr && components->IsArray())
    {
        for (const JsonValue& item : components->Items())
        {
            snapshot.components.push_back(ComponentFromJson(item));
        }
    }
    read.valid = true;

    if (!HealthProcessAlive(snapshot.pid))
    {
        read.reason = "pid_not_running";
        return Result<HealthSnapshotRead>::Ok(std::move(read));
    }
    read.process_alive = true;
    if (snapshot.ttl_seconds <= 0
        || now > snapshot.checked_at
            + std::chrono::seconds(snapshot.ttl_seconds))
    {
        read.reason = "expired";
        return Result<HealthSnapshotRead>::Ok(std::move(read));
    }
    read.fresh = true;
    return Result<HealthSnapshotRead>::Ok(std::move(read));
}

} // namespace klina::common
