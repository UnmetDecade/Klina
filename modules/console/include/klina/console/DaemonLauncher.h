#pragma once

#include <chrono>
#include <cstddef>
#include <string>

#include "klina/common/Result.h"

namespace klina::console
{

struct DaemonLaunchConfig
{
    std::string daemon_path;
    std::string runtime_dir;
    std::string url;
    std::string read_credential;
    std::string write_credential;
};

// Empty override -> look for ../daemon/klina_daemon_host next to this binary,
// then a sibling klina_daemon_host. Fails when no executable is found.
common::Result<std::string> LocateDaemonBinary(
    const std::string& override_path);

// Detaches a daemon process with the HA environment and appends stdout/stderr
// to runtime_dir/daemon.log (0600). Does not wait for readiness.
common::Result<void> SpawnDaemon(const DaemonLaunchConfig& config);

// True when an authenticated Hello/Welcome handshake succeeds. A stale socket
// file from a crashed daemon reports false.
bool IsDaemonRunning(const std::string& socket_path,
                     const std::string& token_path);

// Polls the socket until an authenticated Hello/Welcome handshake succeeds.
common::Result<void> WaitForDaemon(const std::string& socket_path,
                                   const std::string& token_path,
                                   std::chrono::milliseconds timeout);

// Waits until the socket file is gone (after an authenticated Shutdown).
common::Result<void> WaitForSocketGone(const std::string& socket_path,
                                       std::chrono::milliseconds timeout);

// Last bytes of the daemon log, for setup error messages.
std::string TailDaemonLog(const std::string& runtime_dir,
                          std::size_t max_bytes);

} // namespace klina::console
