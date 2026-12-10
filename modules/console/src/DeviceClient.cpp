#include "klina/console/DeviceClient.h"

#include <algorithm>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "klina/client/IAssistantClient.h"
#include "klina/common/Uuid.h"
#include "klina/domain/ids.h"
#include "klina/ipc/RuntimePaths.h"

namespace klina::console
{

namespace
{

common::Result<std::vector<protocol::IpcDeviceSummary>> DecodeDevices(
    const protocol::IpcEnvelope& envelope)
{
    return protocol::DecodeDeviceListPayload(envelope.payload_json);
}

common::Result<protocol::IpcDeviceControlResult> DecodeControl(
    const protocol::IpcEnvelope& envelope)
{
    return protocol::DecodeDeviceControlResultPayload(envelope.payload_json);
}

} // namespace

DeviceClient::DeviceClient(std::string socket_path, std::string token_path,
                           std::chrono::milliseconds timeout,
                           std::chrono::milliseconds turn_timeout,
                           std::string device_socket_path)
    : m_SocketPath(std::move(socket_path))
    , m_DeviceSocketPath(device_socket_path.empty() ? m_SocketPath
                                                    : std::move(device_socket_path))
    , m_TokenPath(std::move(token_path))
    , m_Timeout(timeout)
    , m_TurnTimeout(turn_timeout)
{
}

common::Result<void> DeviceClient::EnsureConnected(
    ipc::IpcClient& client, const std::string& socket_path)
{
    if (client.Connected())
    {
        return common::Result<void>::Ok();
    }
    const common::Result<std::string> token =
        ipc::ReadAccessToken(m_TokenPath);
    if (!token.ok())
    {
        return common::Result<void>::Err(token.GetError());
    }
    return client.Connect(socket_path, token.Value(), m_Timeout);
}

common::Result<protocol::IpcEnvelope> DeviceClient::RequestDevice(
    protocol::IpcKind kind, const std::string& payload_json,
    std::chrono::milliseconds timeout)
{
    const std::chrono::milliseconds bound =
        timeout.count() > 0 ? timeout : m_Timeout;
    std::lock_guard<std::mutex> lock(m_DeviceMutex);
    const common::Result<void> connected =
        EnsureConnected(m_DeviceClient, m_DeviceSocketPath);
    if (!connected.ok())
    {
        return common::Result<protocol::IpcEnvelope>::Err(
            connected.GetError());
    }
    common::Result<protocol::IpcEnvelope> response =
        m_DeviceClient.Request(kind, payload_json, bound);
    if (response.ok())
    {
        return response;
    }
    // The daemon may have restarted. Reconnect once; the request is retried
    // only after authentication succeeds again.
    const common::Error first = response.GetError();
    m_DeviceClient.Disconnect();
    const common::Result<void> reconnected =
        EnsureConnected(m_DeviceClient, m_DeviceSocketPath);
    if (!reconnected.ok())
    {
        return common::Result<protocol::IpcEnvelope>::Err(first);
    }
    return m_DeviceClient.Request(kind, payload_json, bound);
}

common::Result<protocol::IpcEnvelope> DeviceClient::RequestMain(
    protocol::IpcKind kind, const std::string& payload_json,
    std::chrono::milliseconds timeout)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const common::Result<void> connected =
        EnsureConnected(m_Client, m_SocketPath);
    if (!connected.ok())
    {
        return common::Result<protocol::IpcEnvelope>::Err(
            connected.GetError());
    }
    common::Result<protocol::IpcEnvelope> response =
        m_Client.Request(kind, payload_json, timeout);
    if (response.ok())
    {
        return response;
    }
    const common::Error first = response.GetError();
    m_Client.Disconnect();
    const common::Result<void> reconnected =
        EnsureConnected(m_Client, m_SocketPath);
    if (!reconnected.ok())
    {
        return common::Result<protocol::IpcEnvelope>::Err(first);
    }
    return m_Client.Request(kind, payload_json, timeout);
}

common::Result<protocol::IpcEnvelope> DeviceClient::RequestOnceMain(
    protocol::IpcKind kind, const std::string& payload_json,
    std::chrono::milliseconds timeout)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const common::Result<void> connected =
        EnsureConnected(m_Client, m_SocketPath);
    if (!connected.ok())
    {
        return common::Result<protocol::IpcEnvelope>::Err(
            connected.GetError());
    }
    return m_Client.Request(kind, payload_json, timeout);
}

common::Result<AssistantTurnResult> DeviceClient::Turn(
    const std::string& utterance)
{
    client::SubmitTurnRequest request;
    common::Uuid session_uuid;
    if (!common::Uuid::TryParse("22222222-2222-4222-8222-222222222222",
                                session_uuid))
    {
        session_uuid = common::Uuid::Generate();
    }
    request.session_id = domain::SessionId(session_uuid);
    request.utterance = utterance;
    request.correlation_id = domain::CorrelationId(common::Uuid::Generate());
    // Preallocate both ids so the task can be inspected even if the daemon
    // finishes slowly.
    request.turn_id = domain::TurnId(common::Uuid::Generate());
    request.task_id = domain::TaskId(common::Uuid::Generate());

    const common::Result<std::string> payload =
        protocol::EncodeSubmitTurnPayload(request);
    if (!payload.ok())
    {
        return common::Result<AssistantTurnResult>::Err(payload.GetError());
    }
    // m_TurnTimeout bounds the whole turn, not just the submit request.
    const auto deadline =
        std::chrono::steady_clock::now() + m_TurnTimeout;
    // SubmitTurn executes a turn; retrying after a dropped response could run
    // the same commands twice, so it gets exactly one attempt.
    const common::Result<protocol::IpcEnvelope> submitted = RequestOnceMain(
        protocol::IpcKind::SubmitTurn, payload.Value(), m_TurnTimeout);
    if (!submitted.ok())
    {
        return common::Result<AssistantTurnResult>::Err(
            submitted.GetError());
    }
    const common::Result<client::TurnHandle> handle =
        protocol::DecodeTurnHandlePayload(submitted.Value().payload_json);
    if (!handle.ok())
    {
        return common::Result<AssistantTurnResult>::Err(handle.GetError());
    }

    AssistantTurnResult result;
    result.task_id = handle.Value().task_id.Value().ToString();
    result.turn_id = handle.Value().turn_id.Value().ToString();
    result.phase = client::TaskPhaseName(client::TaskPhase::Accepted);
    const common::Result<std::string> task_payload =
        protocol::EncodeTaskIdPayload(handle.Value().task_id);
    if (!task_payload.ok())
    {
        return common::Result<AssistantTurnResult>::Ok(std::move(result));
    }

    // SubmitTurn now returns after durable admission. Poll the snapshot until
    // the task reaches a terminal phase or the turn deadline expires; each
    // snapshot request keeps its own short timeout.
    constexpr auto kPollInterval = std::chrono::milliseconds(150);
    for (;;)
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
        {
            break;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now);
        const auto request_timeout = std::min(m_Timeout, remaining);
        const common::Result<protocol::IpcEnvelope> snapshot_response =
            RequestMain(protocol::IpcKind::GetTaskSnapshot,
                        task_payload.Value(), request_timeout);
        if (!snapshot_response.ok())
        {
            // Return the last known phase; a client that keeps polling the
            // job still sees Accepted rather than losing the task id.
            break;
        }
        const common::Result<std::optional<client::TaskSnapshot>> snapshot =
            protocol::DecodeSnapshotPayload(
                snapshot_response.Value().payload_json);
        if (!snapshot.ok() || !snapshot.Value().has_value())
        {
            break;
        }
        const client::TaskSnapshot& value = *snapshot.Value();
        result.phase = client::TaskPhaseName(value.phase);
        result.reply = value.last_reply;
        result.error = value.error;
        result.completed = value.phase == client::TaskPhase::Completed;
        if (client::IsTerminal(value.phase))
        {
            break;
        }
        const auto after = std::chrono::steady_clock::now();
        if (after >= deadline)
        {
            break;
        }
        const auto pause =
            std::min(kPollInterval,
                     std::chrono::duration_cast<std::chrono::milliseconds>(
                         deadline - after));
        std::this_thread::sleep_for(pause);
    }
    return common::Result<AssistantTurnResult>::Ok(std::move(result));
}

common::Result<std::vector<protocol::IpcDeviceSummary>> DeviceClient::List(
    bool refresh)
{
    const std::string payload = protocol::EncodeListDevicesPayload(refresh);
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::ListDevices, payload);
    if (!response.ok())
    {
        return common::Result<std::vector<protocol::IpcDeviceSummary>>::Err(
            response.GetError());
    }
    return DecodeDevices(response.Value());
}

common::Result<std::vector<protocol::IpcHaEntitySummary>>
DeviceClient::ListEntities(bool refresh)
{
    const std::string payload = protocol::EncodeListEntitiesPayload(refresh);
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::ListEntities, payload);
    if (!response.ok())
    {
        return common::Result<std::vector<protocol::IpcHaEntitySummary>>::Err(
            response.GetError());
    }
    return protocol::DecodeHaEntityListPayload(response.Value().payload_json);
}

common::Result<std::string> DeviceClient::MemoryCommand(
    const std::string& payload_json)
{
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::MemoryCommand, payload_json);
    if (!response.ok())
    {
        return common::Result<std::string>::Err(response.GetError());
    }
    return common::Result<std::string>::Ok(response.Value().payload_json);
}

common::Result<std::string> DeviceClient::RenameSession(
    const std::string& session_id, const std::string& title)
{
    protocol::RenameSessionRequest request;
    request.session_id = session_id;
    request.title = title;
    const auto payload = protocol::EncodeRenameSessionPayload(request);
    if (!payload.ok())
    {
        return common::Result<std::string>::Err(payload.GetError());
    }
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::RenameSession, payload.Value());
    if (!response.ok())
    {
        return common::Result<std::string>::Err(response.GetError());
    }
    return common::Result<std::string>::Ok(response.Value().payload_json);
}

common::Result<std::string> DeviceClient::ReadVisualProjectFile(
    const std::string& artifact_id, const std::string& path)
{
    const std::string payload =
        protocol::EncodeVisualProjectFilePayload(artifact_id, path);
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::ReadVisualProjectFile, payload);
    if (!response.ok())
    {
        return common::Result<std::string>::Err(response.GetError());
    }
    return common::Result<std::string>::Ok(response.Value().payload_json);
}

common::Result<void> DeviceClient::CancelTask(const std::string& task_id)
{
    common::Uuid parsed;
    if (!common::Uuid::TryParse(task_id, parsed))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "invalid task id"));
    }
    const auto encoded =
        protocol::EncodeTaskIdPayload(domain::TaskId(parsed));
    if (!encoded.ok())
    {
        return common::Result<void>::Err(encoded.GetError());
    }
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::CancelTask, encoded.Value());
    if (!response.ok())
    {
        return common::Result<void>::Err(response.GetError());
    }
    return common::Result<void>::Ok();
}

common::Result<std::string> DeviceClient::ReindexVisualProjects()
{
    const common::Result<protocol::IpcEnvelope> response = RequestDevice(
        protocol::IpcKind::ReindexVisualProjects, "{}",
        std::chrono::milliseconds(35000));
    if (!response.ok())
    {
        return common::Result<std::string>::Err(response.GetError());
    }
    return common::Result<std::string>::Ok(response.Value().payload_json);
}

common::Result<std::string> DeviceClient::VisualProjectLifecycle(
    const protocol::VisualLifecycleRequest& request)
{
    const common::Result<std::string> payload =
        protocol::EncodeVisualLifecyclePayload(request);
    if (!payload.ok())
    {
        return common::Result<std::string>::Err(payload.GetError());
    }
    // A metadata write does not read manifests; 15 s covers bridge latency
    // without letting a stuck bridge block the console indefinitely.
    const common::Result<protocol::IpcEnvelope> response = RequestDevice(
        protocol::IpcKind::VisualProjectLifecycle, payload.Value(),
        std::chrono::milliseconds(15000));
    if (!response.ok())
    {
        return common::Result<std::string>::Err(response.GetError());
    }
    return common::Result<std::string>::Ok(response.Value().payload_json);
}

common::Result<protocol::IpcDeviceControlResult> DeviceClient::SetPower(
    const std::string& device_id, bool on)
{
    const common::Result<std::string> payload =
        protocol::EncodeSetPowerPayload(device_id, on);
    if (!payload.ok())
    {
        return common::Result<protocol::IpcDeviceControlResult>::Err(
            payload.GetError());
    }
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::SetDevicePower, payload.Value());
    if (!response.ok())
    {
        return common::Result<protocol::IpcDeviceControlResult>::Err(
            response.GetError());
    }
    return DecodeControl(response.Value());
}

common::Result<void> DeviceClient::Shutdown()
{
    const auto response =
        RequestMain(protocol::IpcKind::Shutdown, "{}", m_Timeout);
    m_Client.Disconnect();
    if (response.ok())
    {
        return common::Result<void>::Ok();
    }
    const common::ErrorCode code = response.GetError().code;
    if (code == common::ErrorCode::NotFound
        || code == common::ErrorCode::Unavailable)
    {
        // No daemon (or no token) to stop.
        return common::Result<void>::Ok();
    }
    return common::Result<void>::Err(response.GetError());
}

common::Result<protocol::IpcDeviceControlResult> DeviceClient::SetBrightness(
    const std::string& device_id, int brightness)
{
    const common::Result<std::string> payload =
        protocol::EncodeSetBrightnessPayload(device_id, brightness);
    if (!payload.ok())
    {
        return common::Result<protocol::IpcDeviceControlResult>::Err(
            payload.GetError());
    }
    const common::Result<protocol::IpcEnvelope> response =
        RequestDevice(protocol::IpcKind::SetDeviceBrightness, payload.Value());
    if (!response.ok())
    {
        return common::Result<protocol::IpcDeviceControlResult>::Err(
            response.GetError());
    }
    return DecodeControl(response.Value());
}

} // namespace klina::console
