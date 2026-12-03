#include "doctest.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "klina/common/Health.h"
#include "klina/common/Uuid.h"

using klina::common::HealthComponent;
using klina::common::HealthProcessAlive;
using klina::common::HealthSnapshot;
using klina::common::HealthStatus;
using klina::common::HealthStatusName;
using klina::common::HealthStatusSeverity;
using klina::common::ReadHealthSnapshot;
using klina::common::Timestamp;
using klina::common::TryParseHealthStatus;
using klina::common::Uuid;
using klina::common::WriteHealthSnapshot;

namespace
{

std::filesystem::path MakeRuntimeDir()
{
    return std::filesystem::temp_directory_path()
        / ("klina-health-" + Uuid::Generate().ToString());
}

int DeadPid()
{
    const pid_t child = ::fork();
    if (child == 0)
    {
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    return static_cast<int>(child);
}

HealthSnapshot MakeSnapshot(HealthStatus status, Timestamp checked_at)
{
    HealthSnapshot snapshot;
    snapshot.process = "daemon";
    snapshot.pid = static_cast<int>(::getpid());
    snapshot.started_at = checked_at - std::chrono::hours(1);
    snapshot.checked_at = checked_at;
    snapshot.last_success_at = checked_at;
    snapshot.status = status;
    snapshot.source = "unit-test";
    snapshot.ttl_seconds = 15;
    HealthComponent component;
    component.name = "storage";
    component.status = status;
    component.checked_at = checked_at;
    component.last_success_at = checked_at;
    component.impact = "Tasks cannot be recorded";
    snapshot.components.push_back(component);
    return snapshot;
}

} // namespace

TEST_CASE("Health status vocabulary round-trips and ranks severity")
{
    const HealthStatus statuses[] = {
        HealthStatus::Healthy,    HealthStatus::Degraded,
        HealthStatus::Unavailable, HealthStatus::Unknown,
        HealthStatus::NotConfigured, HealthStatus::NotApplicable,
    };
    HealthStatus parsed = HealthStatus::Unavailable;
    for (HealthStatus status : statuses)
    {
        REQUIRE(TryParseHealthStatus(HealthStatusName(status), parsed));
        CHECK(parsed == status);
    }
    CHECK_FALSE(TryParseHealthStatus("fine", parsed));
    CHECK_FALSE(TryParseHealthStatus("HEALTHY", parsed));

    CHECK(HealthStatusSeverity(HealthStatus::Healthy)
          < HealthStatusSeverity(HealthStatus::Degraded));
    CHECK(HealthStatusSeverity(HealthStatus::NotConfigured)
          < HealthStatusSeverity(HealthStatus::Unknown));
    CHECK(HealthStatusSeverity(HealthStatus::Unknown)
          < HealthStatusSeverity(HealthStatus::Unavailable));
}

TEST_CASE("Health snapshot round-trips with fresh snapshot")
{
    const std::filesystem::path runtime = MakeRuntimeDir();
    const Timestamp now = klina::common::Now();

    const auto written = WriteHealthSnapshot(
        runtime.string(), MakeSnapshot(HealthStatus::Healthy, now));
    REQUIRE(written.ok());

    const std::filesystem::path file = runtime / "health" / "daemon.json";
    REQUIRE(std::filesystem::exists(file));

    struct stat info {};
    REQUIRE(::stat(file.c_str(), &info) == 0);
    CHECK((info.st_mode & 0777) == 0600);
    REQUIRE(::stat((runtime / "health").c_str(), &info) == 0);
    CHECK((info.st_mode & 0777) == 0700);

    const auto read = ReadHealthSnapshot(runtime.string(), "daemon", now + std::chrono::seconds(2));
    REQUIRE(read.ok());
    REQUIRE(read.Value().found);
    REQUIRE(read.Value().valid);
    REQUIRE(read.Value().fresh);
    REQUIRE(read.Value().process_alive);
    CHECK(read.Value().snapshot.process == "daemon");
    CHECK(read.Value().snapshot.pid == static_cast<int>(::getpid()));
    CHECK(read.Value().snapshot.status == HealthStatus::Healthy);
    CHECK(read.Value().snapshot.source == "unit-test");
    CHECK(read.Value().snapshot.ttl_seconds == 15);
    REQUIRE(read.Value().snapshot.components.size() == 1);
    CHECK(read.Value().snapshot.components[0].name == "storage");
    CHECK(read.Value().snapshot.components[0].impact == "Tasks cannot be recorded");

    std::filesystem::remove_all(runtime);
}

TEST_CASE("Health snapshot is never fresh when missing, stale or dead")
{
    const std::filesystem::path runtime = MakeRuntimeDir();
    const Timestamp now = klina::common::Now();

    const auto missing = ReadHealthSnapshot(runtime.string(), "daemon", now);
    REQUIRE(missing.ok());
    CHECK_FALSE(missing.Value().found);
    CHECK_FALSE(missing.Value().fresh);
    CHECK(missing.Value().reason == "missing");

    REQUIRE(WriteHealthSnapshot(runtime.string(),
                                MakeSnapshot(HealthStatus::Healthy,
                                             now - std::chrono::minutes(5)))
                .ok());
    const auto expired = ReadHealthSnapshot(runtime.string(), "daemon", now);
    REQUIRE(expired.ok());
    CHECK(expired.Value().found);
    CHECK(expired.Value().valid);
    CHECK_FALSE(expired.Value().fresh);
    CHECK(expired.Value().reason == "expired");

    HealthSnapshot dead = MakeSnapshot(HealthStatus::Healthy, now);
    dead.pid = DeadPid();
    REQUIRE_FALSE(HealthProcessAlive(dead.pid));
    REQUIRE(WriteHealthSnapshot(runtime.string(), dead).ok());
    const auto dead_read = ReadHealthSnapshot(runtime.string(), "daemon", now);
    REQUIRE(dead_read.ok());
    CHECK(dead_read.Value().valid);
    CHECK_FALSE(dead_read.Value().process_alive);
    CHECK_FALSE(dead_read.Value().fresh);
    CHECK(dead_read.Value().reason == "pid_not_running");

    std::filesystem::remove_all(runtime);
}

TEST_CASE("Health snapshot rejects corrupt payloads and unknown processes")
{
    const std::filesystem::path runtime = MakeRuntimeDir();
    std::filesystem::create_directories(runtime / "health");
    {
        std::ofstream out(runtime / "health" / "daemon.json");
        out << "{not json";
    }
    const auto corrupt =
        ReadHealthSnapshot(runtime.string(), "daemon", klina::common::Now());
    REQUIRE(corrupt.ok());
    CHECK(corrupt.Value().found);
    CHECK_FALSE(corrupt.Value().valid);
    CHECK_FALSE(corrupt.Value().fresh);
    CHECK(corrupt.Value().reason == "invalid_json");

    {
        std::ofstream out(runtime / "health" / "desktop.json");
        out << R"({"process":"desktop","pid":1,"status":"wonderful"})";
    }
    const auto bad_status =
        ReadHealthSnapshot(runtime.string(), "desktop", klina::common::Now());
    REQUIRE(bad_status.ok());
    CHECK_FALSE(bad_status.Value().valid);
    CHECK(bad_status.Value().reason == "invalid_status");

    HealthSnapshot unknown;
    unknown.process = "../escape";
    unknown.pid = static_cast<int>(::getpid());
    CHECK_FALSE(WriteHealthSnapshot(runtime.string(), unknown).ok());
    CHECK_FALSE(ReadHealthSnapshot(runtime.string(), "../escape",
                                   klina::common::Now())
                    .ok());

    std::filesystem::remove_all(runtime);
}
