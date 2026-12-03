#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "klina/common/Result.h"

namespace klina::daemon
{

// How the daemon decides whether it owns the Claude Code bridge.
//
//   Auto (default) - follow assistant.json: manage the bridge when at least
//                    one profile selects executor=claude_code. There is no
//                    per-daemon switch to keep; selecting the executor in the
//                    console is the switch.
//   On             - always manage it. Useful for debugging and for setups
//                    that only use the HTTP planning-mode contract.
//   Off            - never manage it; an externally started bridge may still
//                    serve the endpoint.
//
// KLINA_CLAUDE_BRIDGE=auto|on|off selects the mode.
enum class BridgeManageMode
{
    Auto = 0,
    On,
    Off,
};

BridgeManageMode BridgeManageModeFromEnvironment();

// True when any profile in runtime_dir/assistant.json selects the Claude Code
// executor. A missing file is not an error (false, empty error). A malformed
// file leaves *error set and returns false.
bool BridgeConfigRequires(const std::string& runtime_dir, std::string* error);

// Searches PATH (the explicit path_env, never the ambient one) for an
// executable. Returns empty when not found. A name containing '/' is used as
// given and only checked for existence.
std::string FindExecutableInPath(const std::string& name,
                                 const std::string& path_env);

// KLINA_CLAUDE_BIN wins when set; otherwise `claude` is looked up on PATH.
// An explicit override is returned unchanged even when it is not executable,
// so the bridge reports the same path the user configured.
std::string ResolveClaudeBinary(const std::string& override_value,
                                const std::string& path_env);

// KLINA_CLAUDE_BRIDGE_PORT, default 8788. An invalid value falls back to 8788
// and sets *error (it is a warning, not a hard failure).
int ResolveBridgePortFromEnvironment(std::string* error);

struct BridgeSupervisorOptions
{
    BridgeManageMode mode = BridgeManageMode::Auto;
    // Daemon runtime directory. The child always receives this value as
    // KLINA_RUNTIME_DIR so it reads the same device socket and token.
    std::string runtime_dir;
    // tools/claude_agent_bridge/bridge.py. Unused when `command` is set.
    std::string bridge_script;
    // Interpreter for bridge_script. Default "python3" resolved by the caller.
    std::string python_path = "python3";
    // Resolved claude CLI. Empty means "not found"; the bridge still starts
    // and /health works, but Claude Code turns fail until the CLI is present.
    std::string claude_bin;
    std::string host = "127.0.0.1";
    int port = 8788;
    // Command override: when non-empty this argv is spawned verbatim instead
    // of python_path + bridge_script.
    std::vector<std::string> command;
    // Extra/overriding child environment entries (last write wins).
    std::vector<std::pair<std::string, std::string>> environment;
    // When false the caller drives Tick() by hand instead of a thread.
    bool manage_thread = true;
    // Optional policy override. When set it replaces mode/config detection and
    // is expected to be cheap and side-effect free.
    std::function<bool()> desired_provider;
    // Bind-probe 127.0.0.1:port before spawning. When the port is already in
    // use the supervisor logs once and retries with backoff instead of
    // starting a child that can only fail. A caller that supplies its own
    // command may disable it.
    bool check_port = true;

    std::chrono::milliseconds tick_interval{200};
    std::chrono::milliseconds config_interval{2000};
    std::chrono::milliseconds initial_backoff{500};
    std::chrono::milliseconds max_backoff{30000};
    // A child that ran this long is considered stable; the next failure starts
    // again from initial_backoff instead of continuing the escalation.
    std::chrono::milliseconds stable_after{60000};
    std::chrono::milliseconds stop_grace{3000};
};

// Owns the bridge child process. It is deliberately the only component that
// spawns or reaps it:
//
//   Start() -> tick thread -> policy refresh -> spawn -> waitpid -> backoff
//                         \-> configuration no longer needs it -> SIGTERM
//
// The child runs in its own process group, so Stop() also reaps any `claude`
// grandchildren the bridge started for an in-flight turn. All state changes
// are logged through klina::common::Log.
class BridgeSupervisor
{
public:
    explicit BridgeSupervisor(BridgeSupervisorOptions options);
    ~BridgeSupervisor();

    BridgeSupervisor(const BridgeSupervisor&) = delete;
    BridgeSupervisor& operator=(const BridgeSupervisor&) = delete;

    // Starts the supervision thread (unless options.manage_thread is false)
    // and performs one synchronous policy/spawn tick. Idempotent.
    common::Result<void> Start();

    // Stops supervising and terminates the child: SIGTERM, then SIGKILL after
    // options.stop_grace. Safe to call more than once and from any thread; the
    // calling thread joins the supervisor at most once.
    void Stop();

    // Last-resort kill used by the daemon's shutdown watchdog. Sends SIGKILL
    // to the child group without waiting so the caller can hard-exit.
    void KillNow();

    // One deterministic step: refresh policy, reap, maybe terminate, maybe
    // spawn, maybe schedule a backed-off retry. The background thread calls
    // this repeatedly; it can also be called directly.
    void Tick();

    bool Desired() const;
    bool Running() const;
    int ChildPid() const;
    std::uint64_t RestartCount() const;
    std::string LastError() const;

private:
    static std::string ManagedModeName(BridgeManageMode mode);
    // All *Locked helpers require m_Mutex.
    void RefreshDesiredLocked();
    void TickLocked();
    bool SpawnLocked();
    void ReapLocked(std::chrono::steady_clock::time_point now);
    void TerminateLocked(bool force);
    void ScheduleRetryLocked(std::chrono::steady_clock::time_point now,
                             const std::string& reason, bool port_blocked);
    bool PortInUse() const;
    void RunLoop();

    BridgeSupervisorOptions m_Options;
    mutable std::mutex m_Mutex;
    std::condition_variable m_Wake;

    std::thread m_Thread;
    bool m_Started = false;
    bool m_Stopping = false;

    int m_ChildPid = -1;
    std::chrono::steady_clock::time_point m_ChildStarted{};
    bool m_Desired = false;
    bool m_PolicyLogged = false;
    std::string m_ConfigError;

    bool m_EverSpawned = false;
    std::uint64_t m_Restarts = 0;
    int m_Attempt = 0;
    std::chrono::steady_clock::time_point m_NextAttempt{};
    std::chrono::steady_clock::time_point m_NextConfigCheck{};

    std::string m_LastError;
    bool m_ClaudeWarningLogged = false;
    bool m_PortBlockLogged = false;
};

} // namespace klina::daemon
