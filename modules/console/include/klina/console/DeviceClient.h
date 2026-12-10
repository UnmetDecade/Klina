#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/ipc/IpcClient.h"
#include "klina/protocol/IpcProtocol.h"

namespace klina::console
{

struct AssistantTurnResult
{
    std::string task_id;
    std::string turn_id;
    std::string phase;
    std::string reply;
    std::string error;
    bool completed = false;
};

// Console-side device control. The console is not an executor: it authenticates
// to the daemon over the local Unix socket with the daemon access token and
// forwards each request as an authenticated IPC envelope. The token is read
// from the runtime directory and never reaches the browser.
class DeviceClient
{
public:
    // The device socket is optional for compatibility: when empty it falls
    // back to the main socket. A full agent turn can block the main socket for
    // minutes, so production passes the daemon's device-only socket here.
    DeviceClient(std::string socket_path, std::string token_path,
                 std::chrono::milliseconds timeout =
                     std::chrono::milliseconds(10000),
                 std::chrono::milliseconds turn_timeout =
                     std::chrono::milliseconds(330000),
                 std::string device_socket_path = std::string());

    common::Result<std::vector<protocol::IpcDeviceSummary>> List(bool refresh);
    common::Result<std::vector<protocol::IpcHaEntitySummary>> ListEntities(
        bool refresh);
    common::Result<protocol::IpcDeviceControlResult> SetPower(
        const std::string& device_id, bool on);
    common::Result<protocol::IpcDeviceControlResult> SetBrightness(
        const std::string& device_id, int brightness);

    // Forwards one MemoryCommand payload to the daemon. The console never
    // writes memory tables directly; MemoryManager remains the only policy
    // and write path. The device socket is used because it stays responsive
    // while a long agent turn is running.
    common::Result<std::string> MemoryCommand(const std::string& payload_json);

    // Renames one conversation session through the daemon's device socket so
    // the write stays reachable while a long turn runs on the main socket.
    common::Result<std::string> RenameSession(const std::string& session_id,
                                              const std::string& title);

    // Submits one natural-language turn and waits for the terminal snapshot.
    // SubmitTurn is never retried: repeating it could schedule a second write.
    common::Result<AssistantTurnResult> Turn(const std::string& utterance);

    // Reads one manifest-listed visual project file through the daemon. The
    // daemon re-validates the path, size and hash; the console never reads
    // artifact files directly.
    common::Result<std::string> ReadVisualProjectFile(
        const std::string& artifact_id, const std::string& path);

    // Requests cancellation through the existing daemon task service. The
    // daemon remains the only owner of task state and the bridge lifecycle.
    common::Result<void> CancelTask(const std::string& task_id);

    // Rebuilds the derived Visual Project index through the daemon's fixed
    // bridge operation. Returns the bridge/library JSON result. The console
    // never writes the index and never runs a shell command itself.
    common::Result<std::string> ReindexVisualProjects();

    // Applies one metadata-only lifecycle transition through the daemon's
    // fixed bridge operation (`POST /v1/visual/lifecycle`). Artifact files are
    // not moved or deleted. Returns the library JSON result so the console can
    // surface the durable state and error code verbatim.
    common::Result<std::string> VisualProjectLifecycle(
        const protocol::VisualLifecycleRequest& request);

    // Authenticated graceful shutdown. Succeeds when no daemon is running.
    common::Result<void> Shutdown();

private:
    common::Result<void> EnsureConnected(ipc::IpcClient& client,
                                         const std::string& socket_path);
    // Device reads/writes use the device-only socket. Retried once after a
    // re-authentication, because these requests are safe to repeat only at the
    // transport level (the daemon's own idempotency still applies).
    // A zero timeout selects the client default.
    common::Result<protocol::IpcEnvelope> RequestDevice(
        protocol::IpcKind kind, const std::string& payload_json,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
    // Turns and snapshots use the main socket.
    common::Result<protocol::IpcEnvelope> RequestMain(
        protocol::IpcKind kind, const std::string& payload_json,
        std::chrono::milliseconds timeout);
    // Single attempt: submitting a turn twice could run the same writes twice.
    common::Result<protocol::IpcEnvelope> RequestOnceMain(
        protocol::IpcKind kind, const std::string& payload_json,
        std::chrono::milliseconds timeout);

    std::mutex m_Mutex;
    ipc::IpcClient m_Client;
    std::mutex m_DeviceMutex;
    ipc::IpcClient m_DeviceClient;
    std::string m_SocketPath;
    std::string m_DeviceSocketPath;
    std::string m_TokenPath;
    std::chrono::milliseconds m_Timeout;
    std::chrono::milliseconds m_TurnTimeout;
};

} // namespace klina::console
