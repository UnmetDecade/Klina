#include "klina/daemon/BridgeSupervisor.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <sstream>
#include <utility>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "klina/common/Error.h"
#include "klina/common/Log.h"
#include "klina/intelligence/AssistantConfig.h"

extern char** environ;

namespace klina::daemon
{

namespace
{

using Clock = std::chrono::steady_clock;

std::string Environment(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

std::string Lowercase(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    return text;
}

std::string Trim(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

bool IsExecutableFile(const std::string& path)
{
    struct stat info;
    if (::stat(path.c_str(), &info) != 0)
    {
        return false;
    }
    if (!S_ISREG(info.st_mode))
    {
        return false;
    }
    return ::access(path.c_str(), X_OK) == 0;
}

std::string JoinCommand(const std::vector<std::string>& arguments)
{
    std::ostringstream stream;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        if (index != 0)
        {
            stream << ' ';
        }
        stream << arguments[index];
    }
    return stream.str();
}

// Replaces an existing KEY=... entry or appends it, mirroring setenv.
void UpsertEnvironment(std::vector<std::string>& entries, const std::string& name,
                       const std::string& value)
{
    const std::string prefix = name + "=";
    for (std::string& entry : entries)
    {
        if (entry.rfind(prefix, 0) == 0)
        {
            entry = prefix + value;
            return;
        }
    }
    entries.push_back(prefix + value);
}

// Signals the whole group when the child is its leader, and the child alone
// otherwise. This reaps a bridge's `claude` grandchildren on shutdown.
void SignalChild(int pid, int signal)
{
    if (::getpgid(pid) == pid)
    {
        ::kill(-pid, signal);
        return;
    }
    ::kill(pid, signal);
}

} // namespace

BridgeManageMode BridgeManageModeFromEnvironment()
{
    const std::string value = Lowercase(Trim(Environment("KLINA_CLAUDE_BRIDGE")));
    if (value.empty() || value == "auto")
    {
        return BridgeManageMode::Auto;
    }
    if (value == "on" || value == "1" || value == "true" || value == "yes")
    {
        return BridgeManageMode::On;
    }
    if (value == "off" || value == "0" || value == "false" || value == "no")
    {
        return BridgeManageMode::Off;
    }
    return BridgeManageMode::Auto;
}

bool BridgeConfigRequires(const std::string& runtime_dir, std::string* error)
{
    if (error != nullptr)
    {
        error->clear();
    }
    const common::Result<intelligence::AssistantBook> loaded =
        intelligence::LoadAssistantBook(runtime_dir);
    if (!loaded.ok())
    {
        if (loaded.GetError().code == common::ErrorCode::NotFound)
        {
            return false;
        }
        if (error != nullptr)
        {
            *error = loaded.GetError().message;
        }
        return false;
    }
    for (const intelligence::AssistantProfile& profile : loaded.Value().profiles)
    {
        if (profile.config.executor
            == intelligence::AssistantConfig::Executor::ClaudeCode)
        {
            return true;
        }
    }
    return false;
}

std::string FindExecutableInPath(const std::string& name,
                                 const std::string& path_env)
{
    if (name.empty())
    {
        return {};
    }
    if (name.find('/') != std::string::npos)
    {
        return IsExecutableFile(name) ? name : std::string();
    }
    std::size_t start = 0;
    while (start <= path_env.size())
    {
        const std::size_t separator = path_env.find(':', start);
        const std::string directory = path_env.substr(
            start, separator == std::string::npos ? std::string::npos
                                                  : separator - start);
        const std::string prefix = directory.empty() ? std::string(".") : directory;
        const std::string candidate = prefix + "/" + name;
        if (IsExecutableFile(candidate))
        {
            return candidate;
        }
        if (separator == std::string::npos)
        {
            break;
        }
        start = separator + 1;
    }
    return {};
}

std::string ResolveClaudeBinary(const std::string& override_value,
                                const std::string& path_env)
{
    if (!override_value.empty())
    {
        return override_value;
    }
    return FindExecutableInPath("claude", path_env);
}

int ResolveBridgePortFromEnvironment(std::string* error)
{
    if (error != nullptr)
    {
        error->clear();
    }
    const std::string text = Trim(Environment("KLINA_CLAUDE_BRIDGE_PORT"));
    if (text.empty())
    {
        return 8788;
    }
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0' || value < 1
        || value > 65535)
    {
        if (error != nullptr)
        {
            *error = "KLINA_CLAUDE_BRIDGE_PORT must be an integer in 1..65535; "
                     "using 8788";
        }
        return 8788;
    }
    return static_cast<int>(value);
}

BridgeSupervisor::BridgeSupervisor(BridgeSupervisorOptions options)
    : m_Options(std::move(options))
{
    if (m_Options.port < 1 || m_Options.port > 65535)
    {
        m_Options.port = 8788;
    }
    if (m_Options.tick_interval.count() <= 0)
    {
        m_Options.tick_interval = std::chrono::milliseconds(200);
    }
    if (m_Options.initial_backoff.count() <= 0)
    {
        m_Options.initial_backoff = std::chrono::milliseconds(1);
    }
    if (m_Options.max_backoff < m_Options.initial_backoff)
    {
        m_Options.max_backoff = m_Options.initial_backoff;
    }
    if (m_Options.stop_grace.count() < 0)
    {
        m_Options.stop_grace = std::chrono::milliseconds(0);
    }
}

BridgeSupervisor::~BridgeSupervisor()
{
    try
    {
        Stop();
    }
    catch (...)
    {
    }
}

std::string BridgeSupervisor::ManagedModeName(BridgeManageMode mode)
{
    switch (mode)
    {
    case BridgeManageMode::On:
        return "on";
    case BridgeManageMode::Off:
        return "off";
    case BridgeManageMode::Auto:
    default:
        return "auto";
    }
}

common::Result<void> BridgeSupervisor::Start()
{
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Started)
        {
            return common::Result<void>::Ok();
        }
        if (m_Stopping)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "bridge supervisor is stopping"));
        }
        m_Started = true;
    }

    // The first tick decides the policy and, when needed, starts the bridge
    // before the daemon accepts turns.
    Tick();

    if (!m_Options.manage_thread)
    {
        return common::Result<void>::Ok();
    }

    try
    {
        m_Thread = std::thread([this] { RunLoop(); });
    }
    catch (...)
    {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Stopping = true;
            TerminateLocked(true);
        }
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "cannot start the bridge supervisor thread"));
    }
    return common::Result<void>::Ok();
}

void BridgeSupervisor::Stop()
{
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Stopping = true;
    }
    m_Wake.notify_all();
    if (m_Thread.joinable())
    {
        if (std::this_thread::get_id() == m_Thread.get_id())
        {
            // The supervisor thread may observe shutdown itself; there is
            // nothing useful to join when Stop is called from inside it.
            return;
        }
        m_Thread.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        TerminateLocked(false);
    }
}

void BridgeSupervisor::KillNow()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Stopping = true;
    if (m_ChildPid > 0)
    {
        SignalChild(m_ChildPid, SIGKILL);
        m_ChildPid = -1;
    }
    m_Wake.notify_all();
}

void BridgeSupervisor::Tick()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    TickLocked();
}

void BridgeSupervisor::TickLocked()
{
    if (!m_Started || m_Stopping)
    {
        return;
    }
    const Clock::time_point now = Clock::now();
    if (now >= m_NextConfigCheck)
    {
        RefreshDesiredLocked();
        m_NextConfigCheck = now + m_Options.config_interval;
    }

    if (m_ChildPid > 0)
    {
        ReapLocked(now);
    }

    if (!m_Desired)
    {
        if (m_ChildPid > 0)
        {
            LOG_INFO("daemon: claude bridge no longer needed; stopping pid="
                     << m_ChildPid);
            TerminateLocked(false);
        }
        return;
    }
    if (m_ChildPid > 0)
    {
        return;
    }
    if (now < m_NextAttempt)
    {
        return;
    }
    if (m_Options.check_port && PortInUse())
    {
        ScheduleRetryLocked(
            now,
            "port " + m_Options.host + ":"
                + std::to_string(m_Options.port) + " is already in use",
            true);
        return;
    }
    SpawnLocked();
}

void BridgeSupervisor::RefreshDesiredLocked()
{
    bool desired = false;
    std::string reason;
    if (m_Options.desired_provider)
    {
        desired = m_Options.desired_provider();
        reason = "policy override";
    }
    else
    {
        switch (m_Options.mode)
        {
        case BridgeManageMode::Off:
            reason = "KLINA_CLAUDE_BRIDGE=off";
            break;
        case BridgeManageMode::On:
            desired = true;
            reason = "KLINA_CLAUDE_BRIDGE=on";
            break;
        case BridgeManageMode::Auto:
        default:
        {
            std::string error;
            const bool required = BridgeConfigRequires(
                m_Options.runtime_dir, &error);
            if (!error.empty())
            {
                if (error != m_ConfigError)
                {
                    LOG_WARN("daemon: cannot read assistant.json for the "
                             "claude bridge: "
                             << error << " (keeping the current state)");
                }
                m_ConfigError = error;
                reason = "assistant.json is unreadable";
                // Keep the previous decision: a transient read failure must
                // not kill a bridge that is serving a configured profile.
                desired = m_Desired;
            }
            else
            {
                m_ConfigError.clear();
                desired = required;
                reason = required
                    ? "an assistant profile uses the Claude Code executor"
                    : "no assistant profile uses the Claude Code executor";
            }
            break;
        }
        }
    }

    if (!m_PolicyLogged || desired != m_Desired)
    {
        LOG_INFO("daemon: claude bridge supervisor "
                 << (desired ? "active" : "idle") << " [" << ManagedModeName(
                        m_Options.mode) << "] (" << reason << ")");
        m_PolicyLogged = true;
    }
    m_Desired = desired;
}

bool BridgeSupervisor::SpawnLocked()
{
    std::vector<std::string> arguments = m_Options.command;
    if (arguments.empty())
    {
        if (m_Options.python_path.empty() || m_Options.bridge_script.empty())
        {
            m_LastError = "bridge script or python interpreter is not configured";
            LOG_ERROR("daemon: " << m_LastError);
            ScheduleRetryLocked(Clock::now(), m_LastError, false);
            return false;
        }
        arguments = {m_Options.python_path, m_Options.bridge_script};
    }

    std::vector<std::string> environment;
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry)
    {
        environment.emplace_back(*entry);
    }
    if (!m_Options.runtime_dir.empty())
    {
        UpsertEnvironment(environment, "KLINA_RUNTIME_DIR",
                          m_Options.runtime_dir);
    }
    UpsertEnvironment(environment, "KLINA_CLAUDE_BRIDGE_PORT",
                      std::to_string(m_Options.port));
    if (!m_Options.claude_bin.empty())
    {
        UpsertEnvironment(environment, "KLINA_CLAUDE_BIN",
                          m_Options.claude_bin);
    }
    for (const auto& override : m_Options.environment)
    {
        UpsertEnvironment(environment, override.first, override.second);
    }

    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    for (std::string& argument : arguments)
    {
        argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);
    std::vector<char*> envp;
    envp.reserve(environment.size() + 1);
    for (std::string& entry : environment)
    {
        envp.push_back(const_cast<char*>(entry.c_str()));
    }
    envp.push_back(nullptr);

    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    // pgroup 0: the child leads a new group. Stop() can then reap the bridge
    // and every `claude` process it started with one signal.
    posix_spawnattr_setpgroup(&attributes, 0);

    pid_t pid = -1;
    const int spawned = posix_spawnp(&pid, argv[0], nullptr, &attributes,
                                     argv.data(), envp.data());
    posix_spawnattr_destroy(&attributes);
    if (spawned != 0)
    {
        m_LastError = "cannot start " + arguments.front() + ": "
            + std::string(std::strerror(spawned));
        LOG_ERROR("daemon: claude bridge " << m_LastError);
        ScheduleRetryLocked(Clock::now(), m_LastError, false);
        return false;
    }

    if (m_EverSpawned)
    {
        ++m_Restarts;
    }
    m_EverSpawned = true;
    m_ChildPid = static_cast<int>(pid);
    m_ChildStarted = Clock::now();
    m_Attempt = 0;
    m_PortBlockLogged = false;
    m_LastError.clear();

    LOG_INFO("daemon: claude bridge started pid="
             << m_ChildPid << " command=\"" << JoinCommand(arguments) << "\""
             << " runtime=\"" << m_Options.runtime_dir << "\""
             << " port=" << m_Options.port);
    if (m_Options.claude_bin.empty() && !m_ClaudeWarningLogged)
    {
        m_ClaudeWarningLogged = true;
        LOG_WARN("daemon: claude CLI was not found on PATH and KLINA_CLAUDE_BIN "
                 "is unset; the bridge is up (health only), but every Claude "
                 "Code turn will fail until the CLI is installed");
    }
    return true;
}

void BridgeSupervisor::ReapLocked(Clock::time_point now)
{
    if (m_ChildPid <= 0)
    {
        return;
    }
    int status = 0;
    const pid_t result = ::waitpid(m_ChildPid, &status, WNOHANG);
    if (result == 0)
    {
        return;
    }
    const int pid = m_ChildPid;
    m_ChildPid = -1;
    if (result < 0)
    {
        m_LastError = "waitpid failed for bridge pid " + std::to_string(pid);
        LOG_WARN("daemon: " << m_LastError);
        if (m_Desired)
        {
            ScheduleRetryLocked(now, m_LastError, false);
        }
        return;
    }

    std::string how;
    if (WIFEXITED(status))
    {
        how = "exited code " + std::to_string(WEXITSTATUS(status));
    }
    else if (WIFSIGNALED(status))
    {
        how = "was killed by signal " + std::to_string(WTERMSIG(status));
    }
    else
    {
        how = "ended";
    }
    LOG_WARN("daemon: claude bridge pid=" << pid << " " << how);

    if (now - m_ChildStarted >= m_Options.stable_after)
    {
        m_Attempt = 0;
    }
    if (!m_Desired || m_Stopping)
    {
        return;
    }
    ScheduleRetryLocked(now, "pid " + std::to_string(pid) + " " + how, false);
}

void BridgeSupervisor::ScheduleRetryLocked(Clock::time_point now,
                                           const std::string& reason,
                                           bool port_blocked)
{
    if (m_Attempt < 20)
    {
        ++m_Attempt;
    }
    long long backoff = m_Options.initial_backoff.count();
    for (int step = 1; step < m_Attempt; ++step)
    {
        if (backoff >= m_Options.max_backoff.count())
        {
            break;
        }
        backoff *= 2;
    }
    backoff = std::min<long long>(backoff, m_Options.max_backoff.count());
    m_NextAttempt = now + std::chrono::milliseconds(backoff);
    m_LastError = reason;

    if (port_blocked)
    {
        // Once per blocked episode; the backoff keeps the log quiet without
        // hiding the cause from the first event.
        if (!m_PortBlockLogged)
        {
            m_PortBlockLogged = true;
            LOG_WARN("daemon: " << reason
                     << "; delaying the claude bridge start (attempt "
                     << m_Attempt << ", retry in " << backoff << "ms)");
        }
        return;
    }
    LOG_WARN("daemon: claude bridge restart scheduled in "
             << backoff << "ms (attempt " << m_Attempt << "): " << reason);
}

void BridgeSupervisor::TerminateLocked(bool force)
{
    if (m_ChildPid <= 0)
    {
        return;
    }
    const int pid = m_ChildPid;
    m_ChildPid = -1;

    if (!force)
    {
        SignalChild(pid, SIGTERM);
        const Clock::time_point deadline = Clock::now() + m_Options.stop_grace;
        while (Clock::now() < deadline)
        {
            int status = 0;
            const pid_t result = ::waitpid(pid, &status, WNOHANG);
            if (result == pid || result < 0)
            {
                LOG_INFO("daemon: claude bridge pid=" << pid << " stopped");
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        LOG_WARN("daemon: claude bridge pid=" << pid
                 << " ignored SIGTERM; killing it");
    }

    SignalChild(pid, SIGKILL);
    // Bounded reap so a stuck child does not block shutdown forever.
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        int status = 0;
        const pid_t result = ::waitpid(pid, &status, WNOHANG);
        if (result == pid || result < 0)
        {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LOG_INFO("daemon: claude bridge pid=" << pid << " stopped");
}

bool BridgeSupervisor::PortInUse() const
{
    in_addr address{};
    if (::inet_pton(AF_INET, m_Options.host.c_str(), &address) != 1)
    {
        // Only the loopback default is supported; an unparsable host is left
        // to the child, which reports its own bind error.
        return false;
    }
    const int descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0)
    {
        return false;
    }
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_port = htons(static_cast<std::uint16_t>(m_Options.port));
    endpoint.sin_addr = address;
    const int result = ::bind(
        descriptor, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint));
    const int saved = errno;
    ::close(descriptor);
    return result != 0 && saved == EADDRINUSE;
}

void BridgeSupervisor::RunLoop()
{
    for (;;)
    {
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            m_Wake.wait_for(lock, m_Options.tick_interval,
                            [this] { return m_Stopping; });
            if (m_Stopping)
            {
                return;
            }
        }
        Tick();
    }
}

bool BridgeSupervisor::Desired() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Desired;
}

bool BridgeSupervisor::Running() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_ChildPid > 0;
}

int BridgeSupervisor::ChildPid() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_ChildPid;
}

std::uint64_t BridgeSupervisor::RestartCount() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Restarts;
}

std::string BridgeSupervisor::LastError() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_LastError;
}

} // namespace klina::daemon
