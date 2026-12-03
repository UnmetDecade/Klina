#pragma once

#include <string>

#include "klina/common/Result.h"

namespace klina::ipc
{

// Where the daemon keeps its local socket, access token and database. The
// token is a daemon-local credential: it never leaves the machine and is
// never logged or placed in model context.
struct RuntimePaths
{
    std::string directory;
    std::string socket_path;
    // A second, device-only server. A full agent turn can block the main
    // server for minutes, so the console and the agent's MCP tools use this
    // socket for short reads/writes. Same token, same ToolExecutor path.
    std::string device_socket_path;
    std::string token_path;
};

// $KLINA_RUNTIME_DIR when set, otherwise
// ~/Library/Application Support/Klina/run on macOS and
// $XDG_RUNTIME_DIR/klina (or ~/.klina/run) elsewhere.
RuntimePaths ResolveRuntimePaths();

common::Result<void> EnsureRuntimeDirectory(const RuntimePaths& paths);

// Creates an owner-only (0600) token file when missing; reads it otherwise.
common::Result<std::string> EnsureAccessToken(const std::string& token_path);

common::Result<std::string> ReadAccessToken(const std::string& token_path);

// Removes a stale socket file. Only call for a path this process owns.
common::Result<void> RemoveSocketFile(const std::string& socket_path);

} // namespace klina::ipc
