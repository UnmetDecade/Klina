#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "klina/common/Result.h"
#include "klina/common/Time.h"

namespace klina::common
{

// Unified runtime health vocabulary. Unknown is a real answer: a missing or
// stale snapshot is never promoted to healthy.
enum class HealthStatus
{
    Healthy = 0,
    Degraded = 1,
    Unavailable = 2,
    Unknown = 3,
    NotConfigured = 4,
    NotApplicable = 5,
};

const char* HealthStatusName(HealthStatus status);
bool TryParseHealthStatus(std::string_view text, HealthStatus& status);
// Higher is worse. NotConfigured/NotApplicable rank below Unknown so an
// optional feature that was never enabled does not make the system look sick.
int HealthStatusSeverity(HealthStatus status);

struct HealthComponent
{
    std::string name;
    HealthStatus status = HealthStatus::Unknown;
    Timestamp checked_at{};
    Timestamp last_success_at{};
    Timestamp last_error_at{};
    std::string error_code;
    std::string error_summary;
    // What the user loses while this component is not healthy. Never contains
    // credentials or device tokens.
    std::string impact;
};

struct HealthSnapshot
{
    int schema_version = 1;
    std::string process;
    int pid = 0;
    Timestamp started_at{};
    Timestamp checked_at{};
    Timestamp last_success_at{};
    HealthStatus status = HealthStatus::Unknown;
    std::vector<HealthComponent> components;
    std::string source;
    int ttl_seconds = 15;
};

// Atomically writes $runtime_dir/health/<process>.json through a temporary
// file and rename. The directory is 0700 and the file 0600. This is a local
// status channel only; it never carries prompts, tokens or device payloads.
Result<void> WriteHealthSnapshot(const std::string& runtime_dir,
                                 const HealthSnapshot& snapshot);

struct HealthSnapshotRead
{
    bool found = false;
    bool valid = false;
    bool fresh = false;
    bool process_alive = false;
    // Human-readable reason when the snapshot cannot be trusted:
    // "missing", "invalid_json", "invalid_status", "pid_not_running",
    // "expired".
    std::string reason;
    HealthSnapshot snapshot;
};

// Reads a fixed-name snapshot and applies the freshness contract:
// found && valid && pid alive && now <= checked_at + ttl_seconds.
Result<HealthSnapshotRead> ReadHealthSnapshot(const std::string& runtime_dir,
                                              const std::string& process,
                                              Timestamp now);
// Checks whether a PID currently exists (signal 0). Exposed for tests and for
// callers that read snapshots themselves.
bool HealthProcessAlive(int pid);

} // namespace klina::common
