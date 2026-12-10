#include "klina/daemon/DaemonIpcHandler.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "klina/artifacts/ArtifactRead.h"
#include "klina/artifacts/ArtifactTypes.h"
#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/daemon/DaemonService.h"
#include "klina/daemon/DeviceService.h"

namespace klina::daemon
{

namespace
{

common::Result<std::string> EncodeControlResult(
    const common::Result<domain::ToolCallReceipt>& receipt)
{
    if (!receipt.ok())
    {
        return common::Result<std::string>::Err(receipt.GetError());
    }
    protocol::IpcDeviceControlResult result;
    result.status = domain::ToolStatusName(receipt.Value().status);
    result.message = receipt.Value().message;
    result.accepted = receipt.Value().accepted;
    result.verified = receipt.Value().status == domain::ToolStatus::Confirmed;
    return protocol::EncodeDeviceControlResultPayload(result);
}

common::Result<std::string> MissingDeviceService()
{
    return common::Result<std::string>::Err(common::MakeError(
        common::ErrorCode::Unavailable,
        "home device control is not configured; start the daemon with "
        "KLINA_HA_URL and HA credentials"));
}

common::Result<std::string> MissingMemoryService()
{
    return common::Result<std::string>::Err(common::MakeError(
        common::ErrorCode::Unavailable,
        "memory service is not configured for this socket"));
}

common::Result<domain::MemoryId> MemoryIdFromJson(
    const common::JsonValue& body, std::string_view field)
{
    const common::JsonValue* value = body.Find(field);
    if (value == nullptr || !value->IsString())
    {
        return common::Result<domain::MemoryId>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            std::string(field) + " is required"));
    }
    common::Uuid uuid;
    if (!common::Uuid::TryParse(value->AsString(), uuid) || uuid.IsNil())
    {
        return common::Result<domain::MemoryId>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            std::string(field) + " is not a valid id"));
    }
    return common::Result<domain::MemoryId>::Ok(domain::MemoryId(uuid));
}

common::Result<memory::MemoryWrite> MemoryWriteFromJson(
    const common::JsonValue& body)
{
    memory::MemoryWrite write;

    const common::JsonValue* kind = body.Find("kind");
    if (kind != nullptr)
    {
        if (!kind->IsString()
            || !domain::TryParseMemoryKind(kind->AsString(), write.kind))
        {
            return common::Result<memory::MemoryWrite>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "unknown memory kind"));
        }
    }

    write.project_id = body.StringOr("project_id", std::string());
    const common::JsonValue* key = body.Find("key");
    const common::JsonValue* value = body.Find("value");
    if (key == nullptr || !key->IsString() || value == nullptr
        || !value->IsString())
    {
        return common::Result<memory::MemoryWrite>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "memory key and value are required strings"));
    }
    write.key = key->AsString();
    write.value = value->AsString();

    const common::JsonValue* tags = body.Find("tags");
    if (tags != nullptr)
    {
        if (!tags->IsArray())
        {
            return common::Result<memory::MemoryWrite>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "memory tags must be an array"));
        }
        for (const common::JsonValue& tag : tags->Items())
        {
            if (!tag.IsString())
            {
                return common::Result<memory::MemoryWrite>::Err(
                    common::MakeError(common::ErrorCode::InvalidArgument,
                                      "memory tags must be strings"));
            }
            write.tags.push_back(tag.AsString());
        }
    }

    const common::JsonValue* source = body.Find("source_type");
    if (source != nullptr)
    {
        if (!source->IsString()
            || !domain::TryParseMemorySource(source->AsString(),
                                             write.source_type))
        {
            return common::Result<memory::MemoryWrite>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "unknown memory source"));
        }
    }
    write.source_id = body.StringOr("source_id", std::string());

    const common::JsonValue* validation = body.Find("validation_status");
    if (validation != nullptr)
    {
        if (!validation->IsString()
            || !domain::TryParseMemoryValidation(
                validation->AsString(), write.validation_status))
        {
            return common::Result<memory::MemoryWrite>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "unknown memory validation status"));
        }
    }

    const common::JsonValue* expires = body.Find("expires_at");
    if (expires != nullptr && expires->IsNumber())
    {
        const std::int64_t millis = expires->AsInt(0);
        if (millis > 0)
        {
            write.expires_at = common::Timestamp(
                std::chrono::milliseconds(millis));
        }
    }

    const common::JsonValue* supersedes = body.Find("supersedes");
    if (supersedes != nullptr && supersedes->IsString()
        && !supersedes->AsString().empty())
    {
        common::Uuid uuid;
        if (!common::Uuid::TryParse(supersedes->AsString(), uuid)
            || uuid.IsNil())
        {
            return common::Result<memory::MemoryWrite>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "supersedes is not a valid id"));
        }
        write.supersedes = domain::MemoryId(uuid);
    }
    write.has_execution_evidence = body.BoolOr("has_execution_evidence", false);
    return common::Result<memory::MemoryWrite>::Ok(std::move(write));
}

common::JsonValue MemoryRecordJson(const domain::MemoryRecord& record)
{
    common::JsonValue::Array tags;
    for (const std::string& tag : record.tags)
    {
        tags.emplace_back(tag);
    }
    common::JsonValue::Object item;
    item["memory_id"] = common::JsonValue(record.memory_id.Value().ToString());
    item["owner_id"] = common::JsonValue(record.owner_id.Value().ToString());
    item["project_id"] = common::JsonValue(record.project_id);
    item["kind"] = common::JsonValue(domain::MemoryKindName(record.kind));
    item["key"] = common::JsonValue(record.key);
    item["value"] = common::JsonValue(record.value);
    item["tags"] = common::JsonValue(std::move(tags));
    item["source_type"] =
        common::JsonValue(domain::MemorySourceName(record.source_type));
    item["source_id"] = common::JsonValue(record.source_id);
    item["validation_status"] = common::JsonValue(
        domain::MemoryValidationName(record.validation_status));
    item["user_approved"] = common::JsonValue(record.user_approved);
    item["created_at"] =
        common::JsonValue(common::UnixMillis(record.created_at));
    item["updated_at"] =
        common::JsonValue(common::UnixMillis(record.updated_at));
    item["last_used_at"] =
        common::JsonValue(common::UnixMillis(record.last_used_at));
    item["expires_at"] =
        common::JsonValue(common::UnixMillis(record.expires_at));
    item["version"] = common::JsonValue(static_cast<std::int64_t>(
        record.version));
    item["supersedes"] = common::JsonValue(
        record.supersedes.IsNil()
            ? std::string()
            : record.supersedes.Value().ToString());
    item["legacy"] = common::JsonValue(record.legacy);
    return common::JsonValue(std::move(item));
}

common::JsonValue MemoryListJson(
    const std::vector<domain::MemoryRecord>& records)
{
    common::JsonValue::Array items;
    for (const domain::MemoryRecord& record : records)
    {
        items.push_back(MemoryRecordJson(record));
    }
    common::JsonValue::Object root;
    root["count"] = common::JsonValue(static_cast<std::int64_t>(items.size()));
    root["items"] = common::JsonValue(std::move(items));
    return common::JsonValue(std::move(root));
}

} // namespace

DaemonIpcHandler::DaemonIpcHandler(
    DaemonService& service, DeviceService* devices, bool device_only,
    memory::MemoryManager* memory, domain::Principal memory_principal,
    std::function<common::Result<std::string>()> reindex_visual,
    std::function<common::Result<std::string>(const std::string&)>
        visual_lifecycle)
    : m_Service(service)
    , m_Devices(devices)
    , m_DeviceOnly(device_only)
    , m_Memory(memory)
    , m_MemoryPrincipal(std::move(memory_principal))
    , m_ReindexVisual(std::move(reindex_visual))
    , m_VisualLifecycle(std::move(visual_lifecycle))
{
}

common::Result<std::string> DaemonIpcHandler::Handle(
    const protocol::IpcEnvelope& request)
{
    if (m_DeviceOnly)
    {
        switch (request.kind)
        {
        case protocol::IpcKind::ListDevices:
        case protocol::IpcKind::ListEntities:
        case protocol::IpcKind::SetDevicePower:
        case protocol::IpcKind::SetDeviceBrightness:
        case protocol::IpcKind::SetDeviceTemperature:
        case protocol::IpcKind::MemoryCommand:
        // Reading a published project file is a bounded, read-only operation;
        // it must not queue behind a long turn.
        case protocol::IpcKind::ReadVisualProjectFile:
        // Cancelling and reindexing are short control operations that must
        // stay reachable while the main socket serves a long turn.
        case protocol::IpcKind::CancelTask:
        case protocol::IpcKind::ReindexVisualProjects:
        // Lifecycle is a small metadata write; it must not queue behind a
        // long turn on the main socket.
        case protocol::IpcKind::VisualProjectLifecycle:
        // Renaming is a short metadata write; it must not queue behind a
        // long turn on the main socket.
        case protocol::IpcKind::RenameSession:
            break;
        default:
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "this socket only accepts device requests"));
        }
    }
    switch (request.kind)
    {
    case protocol::IpcKind::SubmitTurn:
    {
        const auto decoded =
            protocol::DecodeSubmitTurnPayload(request.payload_json);
        if (!decoded.ok())
        {
            return common::Result<std::string>::Err(decoded.GetError());
        }
        const auto handle = m_Service.SubmitTurn(decoded.Value());
        if (!handle.ok())
        {
            return common::Result<std::string>::Err(handle.GetError());
        }
        return protocol::EncodeTurnHandlePayload(handle.Value());
    }
    case protocol::IpcKind::CancelTask:
    {
        const auto task_id =
            protocol::DecodeTaskIdPayload(request.payload_json);
        if (!task_id.ok())
        {
            return common::Result<std::string>::Err(task_id.GetError());
        }
        const auto cancelled = m_Service.CancelTask(task_id.Value());
        if (!cancelled.ok())
        {
            return common::Result<std::string>::Err(cancelled.GetError());
        }
        return common::Result<std::string>::Ok("{}");
    }
    case protocol::IpcKind::PollEvents:
    {
        const auto max_events =
            protocol::DecodePollPayload(request.payload_json);
        if (!max_events.ok())
        {
            return common::Result<std::string>::Err(max_events.GetError());
        }
        std::vector<client::ClientEvent> events;
        events.reserve(max_events.Value());
        m_Service.PollEvents(
            [&events](const client::ClientEvent& event) {
                events.push_back(event);
            },
            max_events.Value());
        return protocol::EncodeClientEventsPayload(events);
    }
    case protocol::IpcKind::PollStreamEvents:
    {
        const auto poll =
            protocol::DecodeStreamPollPayload(request.payload_json);
        if (!poll.ok())
        {
            return common::Result<std::string>::Err(poll.GetError());
        }
        std::vector<client::ClientStreamEvent> events;
        m_Service.PollStreamEvents(
            [&events](const client::ClientStreamEvent& event) {
                events.push_back(event);
            },
            poll.Value().turn_id, poll.Value().max_events);
        return protocol::EncodeClientStreamEventsPayload(events);
    }
    case protocol::IpcKind::GetTaskSnapshot:
    {
        const auto task_id =
            protocol::DecodeTaskIdPayload(request.payload_json);
        if (!task_id.ok())
        {
            return common::Result<std::string>::Err(task_id.GetError());
        }
        return protocol::EncodeSnapshotPayload(
            m_Service.GetTaskSnapshot(task_id.Value()));
    }
    case protocol::IpcKind::ListDevices:
    {
        if (m_Devices == nullptr)
        {
            return MissingDeviceService();
        }
        const auto refresh =
            protocol::DecodeListDevicesPayload(request.payload_json);
        if (!refresh.ok())
        {
            return common::Result<std::string>::Err(refresh.GetError());
        }
        const auto listed = m_Devices->List(refresh.Value());
        if (!listed.ok())
        {
            return common::Result<std::string>::Err(listed.GetError());
        }
        return protocol::EncodeDeviceListPayload(listed.Value());
    }
    case protocol::IpcKind::ListEntities:
    {
        if (m_Devices == nullptr)
        {
            return MissingDeviceService();
        }
        const auto refresh =
            protocol::DecodeListEntitiesPayload(request.payload_json);
        if (!refresh.ok())
        {
            return common::Result<std::string>::Err(refresh.GetError());
        }
        const auto listed = m_Devices->ListEntities(refresh.Value());
        if (!listed.ok())
        {
            return common::Result<std::string>::Err(listed.GetError());
        }
        return protocol::EncodeHaEntityListPayload(listed.Value());
    }
    case protocol::IpcKind::SetDevicePower:
    {
        if (m_Devices == nullptr)
        {
            return MissingDeviceService();
        }
        const auto decoded =
            protocol::DecodeSetPowerPayload(request.payload_json);
        if (!decoded.ok())
        {
            return common::Result<std::string>::Err(decoded.GetError());
        }
        return EncodeControlResult(m_Devices->SetPower(decoded.Value().first,
                                                       decoded.Value().second));
    }
    case protocol::IpcKind::SetDeviceBrightness:
    {
        if (m_Devices == nullptr)
        {
            return MissingDeviceService();
        }
        const auto decoded =
            protocol::DecodeSetBrightnessPayload(request.payload_json);
        if (!decoded.ok())
        {
            return common::Result<std::string>::Err(decoded.GetError());
        }
        return EncodeControlResult(m_Devices->SetBrightness(
            decoded.Value().first, decoded.Value().second));
    }
    case protocol::IpcKind::SetDeviceTemperature:
    {
        if (m_Devices == nullptr)
        {
            return MissingDeviceService();
        }
        const auto decoded =
            protocol::DecodeSetTemperaturePayload(request.payload_json);
        if (!decoded.ok())
        {
            return common::Result<std::string>::Err(decoded.GetError());
        }
        return EncodeControlResult(m_Devices->SetTemperature(
            decoded.Value().first, decoded.Value().second));
    }
    case protocol::IpcKind::MemoryCommand:
        return HandleMemory(request.payload_json);
    case protocol::IpcKind::RenameSession:
    {
        const auto decoded =
            protocol::DecodeRenameSessionPayload(request.payload_json);
        if (!decoded.ok())
        {
            return common::Result<std::string>::Err(decoded.GetError());
        }
        const common::Result<void> renamed = m_Service.RenameSession(
            decoded.Value().session_id, decoded.Value().title);
        if (!renamed.ok())
        {
            return common::Result<std::string>::Err(renamed.GetError());
        }
        common::JsonValue::Object root;
        root["session_id"] = common::JsonValue(decoded.Value().session_id);
        root["title"] = common::JsonValue(decoded.Value().title);
        root["renamed"] = common::JsonValue(true);
        return common::Result<std::string>::Ok(
            common::JsonValue(std::move(root)).Dump());
    }
    case protocol::IpcKind::ReadVisualProjectFile:
        return HandleVisualProjectFile(request.payload_json);
    case protocol::IpcKind::ReindexVisualProjects:
    {
        if (!m_ReindexVisual)
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "visual project reindex needs a running claude bridge"));
        }
        return m_ReindexVisual();
    }
    case protocol::IpcKind::VisualProjectLifecycle:
    {
        const auto decoded =
            protocol::DecodeVisualLifecyclePayload(request.payload_json);
        if (!decoded.ok())
        {
            return common::Result<std::string>::Err(decoded.GetError());
        }
        if (!m_VisualLifecycle)
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "visual lifecycle needs a running claude bridge"));
        }
        // Re-encode the validated fields so the forwarded body has exactly
        // the canonical shape the bridge expects.
        const auto payload =
            protocol::EncodeVisualLifecyclePayload(decoded.Value());
        if (!payload.ok())
        {
            return common::Result<std::string>::Err(payload.GetError());
        }
        return m_VisualLifecycle(payload.Value());
    }
    case protocol::IpcKind::Shutdown:
        break;
    case protocol::IpcKind::Hello:
    case protocol::IpcKind::Welcome:
    case protocol::IpcKind::Error:
    case protocol::IpcKind::Ping:
    case protocol::IpcKind::Pong:
        break;
    }
    return common::Result<std::string>::Err(common::MakeError(
        common::ErrorCode::InvalidArgument,
        "ipc handler received a non-request kind"));
}

common::Result<std::string> DaemonIpcHandler::HandleVisualProjectFile(
    const std::string& payload_json)
{
    const auto decoded =
        protocol::DecodeVisualProjectFilePayload(payload_json);
    if (!decoded.ok())
    {
        return common::Result<std::string>::Err(decoded.GetError());
    }
    artifacts::Limits limits;
    artifacts::ArtifactReadResult read;
    std::string error_code;
    std::string error;
    // Leave room inside the 8 MiB IPC envelope for JSON framing; the raw file
    // itself is still capped by the artifact validator.
    constexpr std::size_t kMaxResponseContent = 7u * 1024u * 1024u;
    const std::string root = artifacts::DefaultDisplayRoot();
    if (!artifacts::ReadArtifactFile(root, decoded.Value().first,
                                     decoded.Value().second, limits,
                                     kMaxResponseContent, read, error_code,
                                     error))
    {
        common::JsonValue::Object failure{
            {"ok", common::JsonValue(false)},
            {"error_code", common::JsonValue(error_code)},
            {"error", common::JsonValue(error)},
        };
        return common::Result<std::string>::Ok(
            common::JsonValue(failure).Dump());
    }
    common::JsonValue::Object response{
        {"ok", common::JsonValue(true)},
        {"artifact_id", common::JsonValue(read.artifact_id)},
        {"path", common::JsonValue(read.path)},
        {"mime", common::JsonValue(read.mime)},
        {"bytes", common::JsonValue(static_cast<std::int64_t>(read.bytes))},
        {"sha256", common::JsonValue(read.sha256)},
        {"encoding", common::JsonValue(read.text ? "utf-8" : "base64")},
        {"content", common::JsonValue(read.content)},
    };
    return common::Result<std::string>::Ok(
        common::JsonValue(response).Dump());
}

common::Result<std::string> DaemonIpcHandler::HandleMemory(
    const std::string& payload_json)
{
    if (m_Memory == nullptr)
    {
        return MissingMemoryService();
    }
    common::JsonValue body;
    if (!common::JsonValue::TryParse(payload_json, body) || !body.IsObject())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "memory payload is not a JSON object"));
    }
    const std::string op = body.StringOr("op", std::string());
    const bool consent = body.BoolOr("consent", false);

    if (op == "remember")
    {
        const common::Result<memory::MemoryWrite> write =
            MemoryWriteFromJson(body);
        if (!write.ok())
        {
            return common::Result<std::string>::Err(write.GetError());
        }
        const common::Result<domain::MemoryId> written =
            m_Memory->Remember(m_MemoryPrincipal, write.Value(), consent);
        if (!written.ok())
        {
            return common::Result<std::string>::Err(written.GetError());
        }
        common::JsonValue::Object root;
        root["memory_id"] =
            common::JsonValue(written.Value().Value().ToString());
        return common::Result<std::string>::Ok(
            common::JsonValue(std::move(root)).Dump());
    }

    if (op == "revise")
    {
        const common::Result<domain::MemoryId> id =
            MemoryIdFromJson(body, "memory_id");
        if (!id.ok())
        {
            return common::Result<std::string>::Err(id.GetError());
        }
        const common::Result<memory::MemoryWrite> revision =
            MemoryWriteFromJson(body);
        if (!revision.ok())
        {
            return common::Result<std::string>::Err(revision.GetError());
        }
        const common::Result<domain::MemoryId> written = m_Memory->Revise(
            m_MemoryPrincipal, id.Value(), revision.Value(), consent);
        if (!written.ok())
        {
            return common::Result<std::string>::Err(written.GetError());
        }
        common::JsonValue::Object root;
        root["memory_id"] =
            common::JsonValue(written.Value().Value().ToString());
        root["superseded"] = common::JsonValue(id.Value().Value().ToString());
        return common::Result<std::string>::Ok(
            common::JsonValue(std::move(root)).Dump());
    }

    if (op == "validate")
    {
        const common::Result<domain::MemoryId> id =
            MemoryIdFromJson(body, "memory_id");
        if (!id.ok())
        {
            return common::Result<std::string>::Err(id.GetError());
        }
        const common::JsonValue* validation = body.Find("validation_status");
        domain::MemoryValidation status = domain::MemoryValidation::Unverified;
        if (validation == nullptr || !validation->IsString()
            || !domain::TryParseMemoryValidation(validation->AsString(),
                                                 status))
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "validation_status is required"));
        }
        const common::Result<void> changed = m_Memory->SetValidation(
            m_MemoryPrincipal, id.Value(), status,
            body.BoolOr("has_execution_evidence", false));
        if (!changed.ok())
        {
            return common::Result<std::string>::Err(changed.GetError());
        }
        return common::Result<std::string>::Ok("{}");
    }

    if (op == "forget")
    {
        const common::Result<domain::MemoryId> id =
            MemoryIdFromJson(body, "memory_id");
        if (!id.ok())
        {
            return common::Result<std::string>::Err(id.GetError());
        }
        const common::Result<void> forgotten =
            m_Memory->Forget(m_MemoryPrincipal, id.Value());
        if (!forgotten.ok())
        {
            return common::Result<std::string>::Err(forgotten.GetError());
        }
        return common::Result<std::string>::Ok("{}");
    }

    if (op == "list" || op == "export")
    {
        const std::int64_t requested =
            body.IntOr("limit", op == "export" ? 1000 : 200);
        const std::size_t limit = static_cast<std::size_t>(
            requested < 1 ? 200 : (requested > 1000 ? 1000 : requested));
        const common::Result<std::vector<domain::MemoryRecord>> listed =
            op == "export" ? m_Memory->Export(m_MemoryPrincipal, limit)
                           : m_Memory->List(m_MemoryPrincipal, limit);
        if (!listed.ok())
        {
            return common::Result<std::string>::Err(listed.GetError());
        }
        return common::Result<std::string>::Ok(
            MemoryListJson(listed.Value()).Dump());
    }

    if (op == "recall")
    {
        memory::MemoryRecallOptions options;
        const std::int64_t limit = body.IntOr("limit", 5);
        options.limit = static_cast<std::size_t>(
            limit < 1 ? 5 : (limit > 50 ? 50 : limit));
        const std::int64_t max_bytes = body.IntOr("max_bytes", 2048);
        options.max_bytes = static_cast<std::size_t>(
            max_bytes < 256 ? 256 : (max_bytes > 32768 ? 32768 : max_bytes));
        options.project_id = body.StringOr("project_id", std::string());
        options.include_unverified =
            body.BoolOr("include_unverified", true);
        options.trace = body.BoolOr("trace", false);
        const common::Result<memory::MemoryRecallResult> recalled =
            m_Memory->RecallWithStats(
                m_MemoryPrincipal, body.StringOr("query", std::string()),
                options);
        if (!recalled.ok())
        {
            return common::Result<std::string>::Err(recalled.GetError());
        }
        common::JsonValue document =
            MemoryListJson(recalled.Value().records);
        common::JsonValue::Object stats;
        stats["scanned"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.scanned));
        stats["matched"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.matched));
        stats["returned"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.returned));
        stats["bytes"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.bytes));
        stats["elapsed_us"] =
            common::JsonValue(recalled.Value().stats.elapsed_us);
        stats["pages"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.pages));
        stats["not_approved"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.not_approved));
        stats["wrong_project"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.wrong_project));
        stats["no_match"] = common::JsonValue(static_cast<std::int64_t>(
            recalled.Value().stats.no_match));
        common::JsonValue::Object root = document.Members();
        if (options.trace)
        {
            common::JsonValue::Array trace;
            for (const memory::MemoryRecallTrace& entry
                 : recalled.Value().trace)
            {
                common::JsonValue::Object item;
                item["memory_id"] = common::JsonValue(
                    entry.memory_id.Value().ToString());
                item["score"] =
                    common::JsonValue(static_cast<std::int64_t>(entry.score));
                item["source"] = common::JsonValue(
                    std::string(klina::domain::MemorySourceName(entry.source)));
                item["returned"] = common::JsonValue(entry.returned);
                if (!entry.filter.empty())
                {
                    item["filter"] = common::JsonValue(entry.filter);
                }
                trace.emplace_back(std::move(item));
            }
            root["trace"] =
                common::JsonValue(std::move(trace));
        }
        root["stats"] = common::JsonValue(std::move(stats));
        return common::Result<std::string>::Ok(
            common::JsonValue(std::move(root)).Dump());
    }

    if (op == "import")
    {
        const common::JsonValue* records = body.Find("records");
        if (records == nullptr || !records->IsArray())
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "records must be an array"));
        }
        std::vector<memory::MemoryWrite> writes;
        for (const common::JsonValue& item : records->Items())
        {
            if (!item.IsObject())
            {
                return common::Result<std::string>::Err(common::MakeError(
                    common::ErrorCode::InvalidArgument,
                    "every imported record must be an object"));
            }
            const common::Result<memory::MemoryWrite> write =
                MemoryWriteFromJson(item);
            if (!write.ok())
            {
                return common::Result<std::string>::Err(write.GetError());
            }
            writes.push_back(write.Value());
        }
        const common::Result<std::size_t> imported = m_Memory->Import(
            m_MemoryPrincipal, writes, consent);
        if (!imported.ok())
        {
            return common::Result<std::string>::Err(imported.GetError());
        }
        common::JsonValue::Object root;
        root["accepted"] = common::JsonValue(
            static_cast<std::int64_t>(imported.Value()));
        return common::Result<std::string>::Ok(
            common::JsonValue(std::move(root)).Dump());
    }

    if (op == "purge_expired")
    {
        const common::Result<std::size_t> purged =
            m_Memory->PurgeExpired();
        if (!purged.ok())
        {
            return common::Result<std::string>::Err(purged.GetError());
        }
        common::JsonValue::Object root;
        root["removed"] = common::JsonValue(
            static_cast<std::int64_t>(purged.Value()));
        return common::Result<std::string>::Ok(
            common::JsonValue(std::move(root)).Dump());
    }

    return common::Result<std::string>::Err(common::MakeError(
        common::ErrorCode::InvalidArgument,
        "unknown memory operation: " + op));
}

} // namespace klina::daemon
