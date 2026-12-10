#include "klina/protocol/IpcProtocol.h"

#include <algorithm>
#include <cstdint>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/protocol/TaskProtocol.h"

namespace klina::protocol
{

namespace
{

using common::ErrorCode;
using common::JsonValue;
using common::MakeError;

bool TryParseClientEventKind(std::string_view text,
                             client::ClientEventKind& kind)
{
    if (text == "turn_accepted")
    {
        kind = client::ClientEventKind::TurnAccepted;
        return true;
    }
    if (text == "turn_progress")
    {
        kind = client::ClientEventKind::TurnProgress;
        return true;
    }
    if (text == "turn_reply")
    {
        kind = client::ClientEventKind::TurnReply;
        return true;
    }
    if (text == "turn_completed")
    {
        kind = client::ClientEventKind::TurnCompleted;
        return true;
    }
    if (text == "turn_failed")
    {
        kind = client::ClientEventKind::TurnFailed;
        return true;
    }
    if (text == "turn_cancelled")
    {
        kind = client::ClientEventKind::TurnCancelled;
        return true;
    }
    return false;
}

const char* ClientEventKindWireName(client::ClientEventKind kind)
{
    switch (kind)
    {
    case client::ClientEventKind::TurnAccepted:
        return "turn_accepted";
    case client::ClientEventKind::TurnProgress:
        return "turn_progress";
    case client::ClientEventKind::TurnReply:
        return "turn_reply";
    case client::ClientEventKind::TurnCompleted:
        return "turn_completed";
    case client::ClientEventKind::TurnFailed:
        return "turn_failed";
    case client::ClientEventKind::TurnCancelled:
        return "turn_cancelled";
    }
    return "unknown";
}

std::optional<common::Uuid> ReadUuid(const JsonValue& object, const char* key)
{
    const JsonValue* value = object.Find(key);
    if (value == nullptr || !value->IsString())
    {
        return std::nullopt;
    }
    common::Uuid uuid;
    if (!common::Uuid::TryParse(value->AsString(), uuid))
    {
        return std::nullopt;
    }
    return uuid;
}

bool PayloadObject(std::string_view payload_json, JsonValue& out,
                   common::Error& error)
{
    if (payload_json.size() > kMaxIpcPayload)
    {
        error = MakeError(ErrorCode::InvalidArgument,
                          "ipc payload exceeds the size limit");
        return false;
    }
    if (!JsonValue::TryParse(payload_json, out) || !out.IsObject())
    {
        error = MakeError(ErrorCode::InvalidArgument,
                          "ipc payload is not a JSON object");
        return false;
    }
    return true;
}

std::string PayloadOf(const JsonValue::Object& object)
{
    return JsonValue(object).Dump();
}

} // namespace

const char* IpcKindName(IpcKind kind)
{
    switch (kind)
    {
    case IpcKind::Hello:
        return "hello";
    case IpcKind::Welcome:
        return "welcome";
    case IpcKind::Error:
        return "error";
    case IpcKind::Ping:
        return "ping";
    case IpcKind::Pong:
        return "pong";
    case IpcKind::SubmitTurn:
        return "submit_turn";
    case IpcKind::CancelTask:
        return "cancel_task";
    case IpcKind::PollEvents:
        return "poll_events";
    case IpcKind::PollStreamEvents:
        return "poll_stream_events";
    case IpcKind::GetTaskSnapshot:
        return "get_task_snapshot";
    case IpcKind::ListDevices:
        return "list_devices";
    case IpcKind::ListEntities:
        return "list_entities";
    case IpcKind::SetDevicePower:
        return "set_device_power";
    case IpcKind::SetDeviceBrightness:
        return "set_device_brightness";
    case IpcKind::SetDeviceTemperature:
        return "set_device_temperature";
    case IpcKind::Shutdown:
        return "shutdown";
    case IpcKind::MemoryCommand:
        return "memory_command";
    case IpcKind::ReadVisualProjectFile:
        return "read_visual_project_file";
    case IpcKind::ReindexVisualProjects:
        return "reindex_visual_projects";
    case IpcKind::VisualProjectLifecycle:
        return "visual_project_lifecycle";
    case IpcKind::RenameSession:
        return "rename_session";
    }
    return "unknown";
}

bool TryParseIpcKind(std::string_view text, IpcKind& kind)
{
    if (text == "hello")
    {
        kind = IpcKind::Hello;
        return true;
    }
    if (text == "welcome")
    {
        kind = IpcKind::Welcome;
        return true;
    }
    if (text == "error")
    {
        kind = IpcKind::Error;
        return true;
    }
    if (text == "ping")
    {
        kind = IpcKind::Ping;
        return true;
    }
    if (text == "pong")
    {
        kind = IpcKind::Pong;
        return true;
    }
    if (text == "submit_turn")
    {
        kind = IpcKind::SubmitTurn;
        return true;
    }
    if (text == "cancel_task")
    {
        kind = IpcKind::CancelTask;
        return true;
    }
    if (text == "poll_events")
    {
        kind = IpcKind::PollEvents;
        return true;
    }
    if (text == "poll_stream_events")
    {
        kind = IpcKind::PollStreamEvents;
        return true;
    }
    if (text == "get_task_snapshot")
    {
        kind = IpcKind::GetTaskSnapshot;
        return true;
    }
    if (text == "list_devices")
    {
        kind = IpcKind::ListDevices;
        return true;
    }
    if (text == "list_entities")
    {
        kind = IpcKind::ListEntities;
        return true;
    }
    if (text == "set_device_power")
    {
        kind = IpcKind::SetDevicePower;
        return true;
    }
    if (text == "set_device_brightness")
    {
        kind = IpcKind::SetDeviceBrightness;
        return true;
    }
    if (text == "set_device_temperature")
    {
        kind = IpcKind::SetDeviceTemperature;
        return true;
    }
    if (text == "shutdown")
    {
        kind = IpcKind::Shutdown;
        return true;
    }
    if (text == "memory_command")
    {
        kind = IpcKind::MemoryCommand;
        return true;
    }
    if (text == "read_visual_project_file")
    {
        kind = IpcKind::ReadVisualProjectFile;
        return true;
    }
    if (text == "reindex_visual_projects")
    {
        kind = IpcKind::ReindexVisualProjects;
        return true;
    }
    if (text == "visual_project_lifecycle")
    {
        kind = IpcKind::VisualProjectLifecycle;
        return true;
    }
    if (text == "rename_session")
    {
        kind = IpcKind::RenameSession;
        return true;
    }
    return false;
}

common::Result<std::string> EncodeIpcEnvelope(const IpcEnvelope& envelope)
{
    if (envelope.version != kIpcProtocolVersion)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::ProtocolVersionMismatch,
            "refusing to encode a foreign ipc version"));
    }
    if (envelope.request_id.empty() || envelope.request_id.size() > 64)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "ipc request id is invalid"));
    }
    JsonValue payload;
    common::Error payload_error;
    if (!PayloadObject(envelope.payload_json, payload, payload_error))
    {
        return common::Result<std::string>::Err(std::move(payload_error));
    }
    const JsonValue::Object object{
        {"kind", JsonValue(IpcKindName(envelope.kind))},
        {"payload", std::move(payload)},
        {"request_id", JsonValue(envelope.request_id)},
        {"version", JsonValue(envelope.version)},
    };
    return common::Result<std::string>::Ok(JsonValue(object).Dump());
}

common::Result<IpcEnvelope> DecodeIpcEnvelope(std::string_view json)
{
    JsonValue value;
    if (!JsonValue::TryParse(json, value) || !value.IsObject())
    {
        return common::Result<IpcEnvelope>::Err(MakeError(
            ErrorCode::InvalidArgument, "ipc envelope is not a JSON object"));
    }
    const std::int64_t version = value.IntOr("version", 0);
    if (version != kIpcProtocolVersion)
    {
        return common::Result<IpcEnvelope>::Err(MakeError(
            ErrorCode::ProtocolVersionMismatch,
            "unsupported ipc protocol version"));
    }
    IpcEnvelope envelope;
    envelope.version = static_cast<int>(version);
    envelope.request_id = value.StringOr("request_id", "");
    if (envelope.request_id.empty() || envelope.request_id.size() > 64)
    {
        return common::Result<IpcEnvelope>::Err(MakeError(
            ErrorCode::InvalidArgument, "ipc request id is invalid"));
    }
    IpcKind kind;
    if (!TryParseIpcKind(value.StringOr("kind", ""), kind))
    {
        return common::Result<IpcEnvelope>::Err(MakeError(
            ErrorCode::InvalidArgument, "ipc kind is unknown"));
    }
    envelope.kind = kind;
    const JsonValue* payload = value.Find("payload");
    if (payload == nullptr || !payload->IsObject())
    {
        return common::Result<IpcEnvelope>::Err(MakeError(
            ErrorCode::InvalidArgument, "ipc payload is not a JSON object"));
    }
    envelope.payload_json = payload->Dump();
    if (envelope.payload_json.size() > kMaxIpcPayload)
    {
        return common::Result<IpcEnvelope>::Err(MakeError(
            ErrorCode::InvalidArgument, "ipc payload exceeds the size limit"));
    }
    return common::Result<IpcEnvelope>::Ok(std::move(envelope));
}

std::string EncodeClientEventJson(const client::ClientEvent& event)
{
    JsonValue::Object object{
        {"event_id", JsonValue(event.event_id.Value().ToString())},
        {"kind", JsonValue(ClientEventKindWireName(event.kind))},
        {"occurred_at", JsonValue(common::UnixMillis(event.occurred_at))},
        {"task_id", JsonValue(event.task_id.Value().ToString())},
        {"text", JsonValue(event.text)},
        {"turn_id", JsonValue(event.turn_id.Value().ToString())},
    };
    // Additive optional field. Older decoders ignore it,
    // older daemons omit it, and the wire version stays unchanged.
    if (!event.payload_json.empty() && event.payload_json != "{}"
        && event.payload_json.size() <= client::kMaxClientEventPayloadBytes)
    {
        object.emplace("payload_json", JsonValue(event.payload_json));
    }
    return JsonValue(object).Dump();
}

bool TryDecodeClientEvent(const JsonValue& value, client::ClientEvent& event,
                          common::Error* error)
{
    const auto fail = [error](const char* message) {
        if (error != nullptr)
        {
            *error = MakeError(ErrorCode::InvalidArgument, message);
        }
        return false;
    };
    if (!value.IsObject())
    {
        return fail("client event is not an object");
    }
    const std::optional<common::Uuid> event_id = ReadUuid(value, "event_id");
    const std::optional<common::Uuid> task_id = ReadUuid(value, "task_id");
    const std::optional<common::Uuid> turn_id = ReadUuid(value, "turn_id");
    if (!event_id.has_value() || !task_id.has_value()
        || !turn_id.has_value())
    {
        return fail("client event ids are malformed");
    }
    client::ClientEventKind kind;
    if (!TryParseClientEventKind(value.StringOr("kind", ""), kind))
    {
        return fail("client event kind is unknown");
    }
    const std::string text = value.StringOr("text", "");
    if (text.size() > 8192)
    {
        return fail("client event text exceeds the size limit");
    }
    event.event_id = domain::EventId(*event_id);
    event.kind = kind;
    event.turn_id = domain::TurnId(*turn_id);
    event.task_id = domain::TaskId(*task_id);
    event.text = text;
    // The optional payload is a presentation hint. A missing, mistyped or
    // oversized value is ignored: the event itself still delivers the reply,
    // and the desktop re-validates the plan before rendering anything.
    const JsonValue* payload = value.Find("payload_json");
    if (payload != nullptr && payload->IsString())
    {
        const std::string& candidate = payload->AsString();
        if (!candidate.empty()
            && candidate.size() <= client::kMaxClientEventPayloadBytes)
        {
            event.payload_json = candidate;
        }
    }
    event.occurred_at = common::Timestamp(
        std::chrono::milliseconds(value.IntOr("occurred_at", 0)));
    return true;
}

common::Result<client::ClientEvent> DecodeClientEvent(std::string_view json)
{
    JsonValue value;
    if (!JsonValue::TryParse(json, value))
    {
        return common::Result<client::ClientEvent>::Err(MakeError(
            ErrorCode::InvalidArgument, "client event is not valid JSON"));
    }
    client::ClientEvent event;
    common::Error error;
    if (!TryDecodeClientEvent(value, event, &error))
    {
        return common::Result<client::ClientEvent>::Err(std::move(error));
    }
    return common::Result<client::ClientEvent>::Ok(std::move(event));
}

common::Result<std::string> EncodeSubmitTurnPayload(
    const client::SubmitTurnRequest& request)
{
    if (request.session_id.IsNil() || request.correlation_id.IsNil()
        || request.utterance.empty())
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "submit turn requires session, correlation and utterance"));
    }
    if (request.utterance.size() > 8192)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "utterance exceeds the size limit"));
    }
    JsonValue::Object object{
        {"correlation_id", JsonValue(request.correlation_id.Value().ToString())},
        {"session_id", JsonValue(request.session_id.Value().ToString())},
        {"utterance", JsonValue(request.utterance)},
    };
    if (request.turn_id.has_value() && !request.turn_id->IsNil())
    {
        object.emplace("turn_id",
                       JsonValue(request.turn_id->Value().ToString()));
    }
    if (request.task_id.has_value() && !request.task_id->IsNil())
    {
        object.emplace("task_id",
                       JsonValue(request.task_id->Value().ToString()));
    }
    return common::Result<std::string>::Ok(PayloadOf(object));
}

common::Result<client::SubmitTurnRequest> DecodeSubmitTurnPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<client::SubmitTurnRequest>::Err(
            std::move(error));
    }
    const std::optional<common::Uuid> session_id =
        ReadUuid(value, "session_id");
    const std::optional<common::Uuid> correlation_id =
        ReadUuid(value, "correlation_id");
    const std::string utterance = value.StringOr("utterance", "");
    if (!session_id.has_value() || !correlation_id.has_value()
        || utterance.empty() || utterance.size() > 8192)
    {
        return common::Result<client::SubmitTurnRequest>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "submit turn payload is malformed"));
    }
    client::SubmitTurnRequest request;
    request.session_id = domain::SessionId(*session_id);
    request.correlation_id = domain::CorrelationId(*correlation_id);
    request.utterance = utterance;
    const std::optional<common::Uuid> turn_id = ReadUuid(value, "turn_id");
    const std::optional<common::Uuid> task_id = ReadUuid(value, "task_id");
    if (turn_id.has_value() != task_id.has_value())
    {
        return common::Result<client::SubmitTurnRequest>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "turn and task ids must be supplied together"));
    }
    if (turn_id.has_value())
    {
        request.turn_id = domain::TurnId(*turn_id);
        request.task_id = domain::TaskId(*task_id);
    }
    return common::Result<client::SubmitTurnRequest>::Ok(std::move(request));
}

common::Result<std::string> EncodeTurnHandlePayload(
    const client::TurnHandle& handle)
{
    if (handle.turn_id.IsNil() || handle.task_id.IsNil())
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "turn handle ids are required"));
    }
    return common::Result<std::string>::Ok(
        PayloadOf(JsonValue::Object{
            {"task_id", JsonValue(handle.task_id.Value().ToString())},
            {"turn_id", JsonValue(handle.turn_id.Value().ToString())},
        }));
}

common::Result<client::TurnHandle> DecodeTurnHandlePayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<client::TurnHandle>::Err(std::move(error));
    }
    const std::optional<common::Uuid> task_id = ReadUuid(value, "task_id");
    const std::optional<common::Uuid> turn_id = ReadUuid(value, "turn_id");
    if (!task_id.has_value() || !turn_id.has_value())
    {
        return common::Result<client::TurnHandle>::Err(MakeError(
            ErrorCode::InvalidArgument, "turn handle ids are malformed"));
    }
    return common::Result<client::TurnHandle>::Ok(
        client::TurnHandle{domain::TurnId(*turn_id),
                           domain::TaskId(*task_id)});
}

common::Result<std::string> EncodeTaskIdPayload(const domain::TaskId& task_id)
{
    if (task_id.IsNil())
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "task id is required"));
    }
    return common::Result<std::string>::Ok(
        PayloadOf(JsonValue::Object{
            {"task_id", JsonValue(task_id.Value().ToString())},
        }));
}

common::Result<domain::TaskId> DecodeTaskIdPayload(std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<domain::TaskId>::Err(std::move(error));
    }
    const std::optional<common::Uuid> task_id = ReadUuid(value, "task_id");
    if (!task_id.has_value())
    {
        return common::Result<domain::TaskId>::Err(MakeError(
            ErrorCode::InvalidArgument, "task id is malformed"));
    }
    return common::Result<domain::TaskId>::Ok(domain::TaskId(*task_id));
}

common::Result<std::string> EncodeRenameSessionPayload(
    const RenameSessionRequest& request)
{
    common::Uuid session_uuid;
    if (!common::Uuid::TryParse(request.session_id, session_uuid))
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "session id is malformed"));
    }
    if (request.title.empty() || request.title.size() > 120)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "session title must be 1..120 UTF-8 bytes"));
    }
    return common::Result<std::string>::Ok(
        PayloadOf(JsonValue::Object{
            {"session_id", JsonValue(request.session_id)},
            {"title", JsonValue(request.title)},
        }));
}

common::Result<RenameSessionRequest> DecodeRenameSessionPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<RenameSessionRequest>::Err(std::move(error));
    }
    const std::optional<common::Uuid> session_id = ReadUuid(value, "session_id");
    const std::string title = value.StringOr("title", "");
    if (!session_id.has_value() || title.empty() || title.size() > 120)
    {
        return common::Result<RenameSessionRequest>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "rename session payload is malformed"));
    }
    RenameSessionRequest request;
    request.session_id = session_id->ToString();
    request.title = title;
    return common::Result<RenameSessionRequest>::Ok(std::move(request));
}

std::string EncodePollPayload(std::size_t max_events)
{
    const std::size_t bounded = std::max<std::size_t>(
        1, std::min<std::size_t>(max_events, 256));
    return PayloadOf(JsonValue::Object{
        {"max_events", JsonValue(static_cast<std::int64_t>(bounded))},
    });
}

common::Result<std::size_t> DecodePollPayload(std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::size_t>::Err(std::move(error));
    }
    const std::int64_t max_events = value.IntOr("max_events", 32);
    if (max_events <= 0 || max_events > 256)
    {
        return common::Result<std::size_t>::Err(MakeError(
            ErrorCode::InvalidArgument, "poll size is out of range"));
    }
    return common::Result<std::size_t>::Ok(
        static_cast<std::size_t>(max_events));
}

common::Result<std::string> EncodeClientEventsPayload(
    const std::vector<client::ClientEvent>& events)
{
    if (events.size() > 256)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "too many client events"));
    }
    JsonValue::Array items;
    items.reserve(events.size());
    for (const client::ClientEvent& event : events)
    {
        JsonValue parsed;
        const std::string text = EncodeClientEventJson(event);
        if (!JsonValue::TryParse(text, parsed))
        {
            return common::Result<std::string>::Err(MakeError(
                ErrorCode::Internal, "failed to encode a client event"));
        }
        items.push_back(std::move(parsed));
    }
    return common::Result<std::string>::Ok(
        PayloadOf(JsonValue::Object{{"events", JsonValue(std::move(items))}}));
}

common::Result<std::vector<client::ClientEvent>> DecodeClientEventsPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::vector<client::ClientEvent>>::Err(
            std::move(error));
    }
    const JsonValue* events = value.Find("events");
    if (events == nullptr || !events->IsArray()
        || events->Items().size() > 256)
    {
        return common::Result<std::vector<client::ClientEvent>>::Err(
            MakeError(ErrorCode::InvalidArgument,
                      "client events payload is malformed"));
    }
    std::vector<client::ClientEvent> decoded;
    decoded.reserve(events->Items().size());
    for (const JsonValue& item : events->Items())
    {
        client::ClientEvent event;
        if (!TryDecodeClientEvent(item, event, &error))
        {
            return common::Result<std::vector<client::ClientEvent>>::Err(
                std::move(error));
        }
        decoded.push_back(std::move(event));
    }
    return common::Result<std::vector<client::ClientEvent>>::Ok(
        std::move(decoded));
}

std::string EncodeStreamPollPayload(const StreamPollRequest& request)
{
    const std::size_t bounded = std::max<std::size_t>(
        1, std::min<std::size_t>(request.max_events, 256));
    JsonValue::Object object{
        {"max_events", JsonValue(static_cast<std::int64_t>(bounded))},
    };
    if (!request.turn_id.empty() && request.turn_id.size() <= 160)
    {
        object.emplace("turn_id", JsonValue(request.turn_id));
    }
    return PayloadOf(object);
}

common::Result<StreamPollRequest> DecodeStreamPollPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<StreamPollRequest>::Err(std::move(error));
    }
    StreamPollRequest request;
    request.turn_id = value.StringOr("turn_id", std::string());
    if (request.turn_id.size() > 160)
    {
        return common::Result<StreamPollRequest>::Err(MakeError(
            ErrorCode::InvalidArgument, "stream poll turn id is too long"));
    }
    const std::int64_t max_events = value.IntOr("max_events", 64);
    if (max_events <= 0 || max_events > 256)
    {
        return common::Result<StreamPollRequest>::Err(MakeError(
            ErrorCode::InvalidArgument, "stream poll size is out of range"));
    }
    request.max_events = static_cast<std::size_t>(max_events);
    return common::Result<StreamPollRequest>::Ok(std::move(request));
}

common::Result<std::string> EncodeClientStreamEventsPayload(
    const std::vector<client::ClientStreamEvent>& events)
{
    if (events.size() > 256)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "too many client stream events"));
    }
    JsonValue::Array items;
    items.reserve(events.size());
    for (const client::ClientStreamEvent& event : events)
    {
        JsonValue data;
        if (!JsonValue::TryParse(event.data_json, data) || !data.IsObject()
            || event.data_json.size() > client::kMaxClientStreamEventBytes)
        {
            return common::Result<std::string>::Err(MakeError(
                ErrorCode::Internal, "failed to encode a stream event"));
        }
        JsonValue::Object item{
            {"data", std::move(data)},
            {"event", JsonValue(event.event)},
            {"seq", JsonValue(static_cast<std::int64_t>(event.seq))},
            {"session_id", JsonValue(event.session_id)},
            {"timestamp", JsonValue(event.timestamp_ms)},
            {"turn_id", JsonValue(event.turn_id)},
        };
        items.emplace_back(std::move(item));
    }
    return common::Result<std::string>::Ok(
        PayloadOf(JsonValue::Object{{"events", JsonValue(std::move(items))}}));
}

common::Result<std::vector<client::ClientStreamEvent>>
DecodeClientStreamEventsPayload(std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::vector<client::ClientStreamEvent>>::Err(
            std::move(error));
    }
    const JsonValue* events = value.Find("events");
    if (events == nullptr || !events->IsArray()
        || events->Items().size() > 256)
    {
        return common::Result<std::vector<client::ClientStreamEvent>>::Err(
            MakeError(ErrorCode::InvalidArgument,
                      "client stream events payload is malformed"));
    }
    std::vector<client::ClientStreamEvent> decoded;
    decoded.reserve(events->Items().size());
    for (const JsonValue& item : events->Items())
    {
        if (!item.IsObject())
        {
            return common::Result<std::vector<client::ClientStreamEvent>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "client stream event is not an object"));
        }
        const JsonValue* data = item.Find("data");
        if (data == nullptr || !data->IsObject())
        {
            return common::Result<std::vector<client::ClientStreamEvent>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "client stream event data is missing"));
        }
        client::ClientStreamEvent event;
        event.session_id = item.StringOr("session_id", std::string());
        event.turn_id = item.StringOr("turn_id", std::string());
        event.event = item.StringOr("event", std::string());
        event.seq = static_cast<std::uint64_t>(
            std::max<std::int64_t>(0, item.IntOr("seq", 0)));
        event.data_json = data->Dump();
        event.timestamp_ms = item.Find("timestamp") != nullptr
            ? item.Find("timestamp")->AsDouble() : 0.0;
        if (event.session_id.size() > 160 || event.turn_id.size() > 160
            || event.event.size() > 40
            || event.data_json.size() > client::kMaxClientStreamEventBytes)
        {
            return common::Result<std::vector<client::ClientStreamEvent>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "client stream event exceeds its bounds"));
        }
        decoded.push_back(std::move(event));
    }
    return common::Result<std::vector<client::ClientStreamEvent>>::Ok(
        std::move(decoded));
}

std::string EncodeHelloPayload(std::string_view token,
                               std::string_view client_name)
{
    return PayloadOf(JsonValue::Object{
        {"client", JsonValue(std::string(client_name))},
        {"token", JsonValue(std::string(token))},
    });
}

common::Result<std::pair<std::string, std::string>> DecodeHelloPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::pair<std::string, std::string>>::Err(
            std::move(error));
    }
    const std::string token = value.StringOr("token", "");
    const std::string client_name = value.StringOr("client", "");
    if (token.empty() || token.size() > 128 || client_name.size() > 64)
    {
        return common::Result<std::pair<std::string, std::string>>::Err(
            MakeError(ErrorCode::PermissionDenied, "hello payload is invalid"));
    }
    return common::Result<std::pair<std::string, std::string>>::Ok(
        std::make_pair(token, client_name));
}

std::string EncodeErrorPayload(common::ErrorCode code,
                               std::string_view message)
{
    return PayloadOf(JsonValue::Object{
        {"code", JsonValue(static_cast<std::int64_t>(code))},
        {"message", JsonValue(std::string(message))},
    });
}

bool TryDecodeErrorPayload(std::string_view json, common::Error& error)
{
    JsonValue value;
    common::Error parse_error;
    if (!PayloadObject(json, value, parse_error))
    {
        error = std::move(parse_error);
        return false;
    }
    const std::int64_t code = value.IntOr("code", -1);
    if (code < 0
        || code > static_cast<std::int64_t>(
               ErrorCode::ProtocolVersionMismatch))
    {
        error = MakeError(ErrorCode::InvalidArgument,
                          "error payload code is unknown");
        return false;
    }
    error = MakeError(static_cast<ErrorCode>(code),
                      value.StringOr("message", ""));
    return true;
}

common::Result<std::string> EncodeSnapshotPayload(
    const std::optional<client::TaskSnapshot>& snapshot)
{
    if (!snapshot.has_value())
    {
        return common::Result<std::string>::Ok(
            PayloadOf(JsonValue::Object{{"found", JsonValue(false)}}));
    }
    const common::Result<std::string> encoded =
        EncodeTaskSnapshot(*snapshot);
    if (!encoded.ok())
    {
        return common::Result<std::string>::Err(encoded.GetError());
    }
    JsonValue snapshot_value;
    if (!JsonValue::TryParse(encoded.Value(), snapshot_value))
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::Internal, "failed to encode a task snapshot"));
    }
    return common::Result<std::string>::Ok(
        PayloadOf(JsonValue::Object{
            {"found", JsonValue(true)},
            {"snapshot", std::move(snapshot_value)},
        }));
}

common::Result<std::optional<client::TaskSnapshot>> DecodeSnapshotPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::optional<client::TaskSnapshot>>::Err(
            std::move(error));
    }
    if (!value.BoolOr("found", false))
    {
        return common::Result<std::optional<client::TaskSnapshot>>::Ok(
            std::nullopt);
    }
    const JsonValue* snapshot = value.Find("snapshot");
    if (snapshot == nullptr || !snapshot->IsObject())
    {
        return common::Result<std::optional<client::TaskSnapshot>>::Err(
            MakeError(ErrorCode::InvalidArgument,
                      "snapshot payload is malformed"));
    }
    const common::Result<client::TaskSnapshot> decoded =
        DecodeTaskSnapshot(snapshot->Dump());
    if (!decoded.ok())
    {
        return common::Result<std::optional<client::TaskSnapshot>>::Err(
            decoded.GetError());
    }
    return common::Result<std::optional<client::TaskSnapshot>>::Ok(
        decoded.Value());
}

common::Result<std::string> EncodeDeviceListPayload(
    const std::vector<IpcDeviceSummary>& devices)
{
    JsonValue::Array items;
    items.reserve(devices.size());
    for (const IpcDeviceSummary& device : devices)
    {
        JsonValue::Array capabilities;
        for (const std::string& capability : device.capabilities)
        {
            capabilities.emplace_back(capability);
        }
        JsonValue::Array speeds;
        for (const std::string& speed : device.speed_list)
        {
            speeds.emplace_back(speed);
        }
        JsonValue::Array presets;
        for (const std::string& preset : device.preset_modes)
        {
            presets.emplace_back(preset);
        }
        items.emplace_back(JsonValue::Object{
            {"device_id", JsonValue(device.device_id)},
            {"name", JsonValue(device.name)},
            {"area", JsonValue(device.area)},
            {"external_id", JsonValue(device.external_id)},
            {"capabilities", JsonValue(std::move(capabilities))},
            {"online", JsonValue(device.online)},
            {"available", JsonValue(device.available)},
            {"power", JsonValue(device.power)},
            {"brightness", JsonValue(device.brightness)},
            {"target_temperature", JsonValue(device.target_temperature)},
            {"locked", JsonValue(device.locked)},
            {"has_state", JsonValue(device.has_state)},
            {"stale", JsonValue(device.stale)},
            {"observed_at", JsonValue(device.observed_at)},
            {"domain", JsonValue(device.domain)},
            {"device_class", JsonValue(device.device_class)},
            {"percentage_step", JsonValue(device.percentage_step)},
            {"speed_list", JsonValue(std::move(speeds))},
            {"preset_modes", JsonValue(std::move(presets))},
        });
    }
    return common::Result<std::string>::Ok(PayloadOf(JsonValue::Object{
        {"devices", JsonValue(std::move(items))},
    }));
}

common::Result<std::vector<IpcDeviceSummary>> DecodeDeviceListPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::vector<IpcDeviceSummary>>::Err(
            std::move(error));
    }
    const JsonValue* devices = value.Find("devices");
    if (devices == nullptr || !devices->IsArray())
    {
        return common::Result<std::vector<IpcDeviceSummary>>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "device list payload is malformed"));
    }
    std::vector<IpcDeviceSummary> out;
    out.reserve(devices->Items().size());
    for (const JsonValue& item : devices->Items())
    {
        if (!item.IsObject())
        {
            return common::Result<std::vector<IpcDeviceSummary>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "device entry is not an object"));
        }
        IpcDeviceSummary summary;
        summary.device_id = item.StringOr("device_id", std::string());
        if (summary.device_id.empty())
        {
            return common::Result<std::vector<IpcDeviceSummary>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "device entry has no device id"));
        }
        summary.name = item.StringOr("name", std::string());
        summary.area = item.StringOr("area", std::string());
        summary.external_id = item.StringOr("external_id", std::string());
        const JsonValue* capabilities = item.Find("capabilities");
        if (capabilities != nullptr && capabilities->IsArray())
        {
            for (const JsonValue& capability : capabilities->Items())
            {
                if (capability.IsString())
                {
                    summary.capabilities.push_back(capability.AsString());
                }
            }
        }
        summary.online = item.BoolOr("online", false);
        summary.available = item.BoolOr("available", false);
        summary.power = item.BoolOr("power", false);
        summary.brightness =
            static_cast<int>(item.IntOr("brightness", 0));
        summary.target_temperature =
            static_cast<int>(item.IntOr("target_temperature", 0));
        summary.locked = item.BoolOr("locked", false);
        summary.has_state = item.BoolOr("has_state", false);
        summary.stale = item.BoolOr("stale", false);
        summary.observed_at = item.IntOr("observed_at", 0);
        summary.domain = item.StringOr("domain", std::string());
        summary.device_class = item.StringOr("device_class", std::string());
        const JsonValue* step = item.Find("percentage_step");
        if (step != nullptr && step->IsNumber())
        {
            summary.percentage_step = step->AsDouble();
        }
        const JsonValue* speeds = item.Find("speed_list");
        if (speeds != nullptr && speeds->IsArray())
        {
            for (const JsonValue& speed : speeds->Items())
            {
                if (speed.IsString())
                {
                    summary.speed_list.push_back(speed.AsString());
                }
            }
        }
        const JsonValue* presets = item.Find("preset_modes");
        if (presets != nullptr && presets->IsArray())
        {
            for (const JsonValue& preset : presets->Items())
            {
                if (preset.IsString())
                {
                    summary.preset_modes.push_back(preset.AsString());
                }
            }
        }
        out.push_back(std::move(summary));
    }
    return common::Result<std::vector<IpcDeviceSummary>>::Ok(std::move(out));
}

std::string EncodeListDevicesPayload(bool refresh)
{
    return PayloadOf(JsonValue::Object{{"refresh", JsonValue(refresh)}});
}

common::Result<bool> DecodeListDevicesPayload(std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<bool>::Err(std::move(error));
    }
    return common::Result<bool>::Ok(value.BoolOr("refresh", false));
}

common::Result<std::string> EncodeSetPowerPayload(
    std::string_view device_id, bool on)
{
    if (device_id.empty())
    {
        return common::Result<std::string>::Err(
            MakeError(ErrorCode::InvalidArgument, "device id is empty"));
    }
    return common::Result<std::string>::Ok(PayloadOf(JsonValue::Object{
        {"device_id", JsonValue(std::string(device_id))},
        {"on", JsonValue(on)},
    }));
}

common::Result<std::pair<std::string, bool>> DecodeSetPowerPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::pair<std::string, bool>>::Err(
            std::move(error));
    }
    const std::string device_id = value.StringOr("device_id", std::string());
    const JsonValue* on = value.Find("on");
    if (device_id.empty() || on == nullptr || !on->IsBool())
    {
        return common::Result<std::pair<std::string, bool>>::Err(MakeError(
            ErrorCode::InvalidArgument, "power payload is malformed"));
    }
    return common::Result<std::pair<std::string, bool>>::Ok(
        std::make_pair(device_id, on->AsBool()));
}

common::Result<std::string> EncodeSetBrightnessPayload(
    std::string_view device_id, int brightness)
{
    if (device_id.empty())
    {
        return common::Result<std::string>::Err(
            MakeError(ErrorCode::InvalidArgument, "device id is empty"));
    }
    if (brightness < 0 || brightness > 100)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "brightness must be 0..100"));
    }
    return common::Result<std::string>::Ok(PayloadOf(JsonValue::Object{
        {"device_id", JsonValue(std::string(device_id))},
        {"brightness", JsonValue(brightness)},
    }));
}

common::Result<std::pair<std::string, int>> DecodeSetBrightnessPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::pair<std::string, int>>::Err(
            std::move(error));
    }
    const std::string device_id = value.StringOr("device_id", std::string());
    const JsonValue* brightness = value.Find("brightness");
    if (device_id.empty() || brightness == nullptr || !brightness->IsInt())
    {
        return common::Result<std::pair<std::string, int>>::Err(MakeError(
            ErrorCode::InvalidArgument, "brightness payload is malformed"));
    }
    const std::int64_t raw = brightness->AsInt();
    if (raw < 0 || raw > 100)
    {
        return common::Result<std::pair<std::string, int>>::Err(MakeError(
            ErrorCode::InvalidArgument, "brightness must be 0..100"));
    }
    return common::Result<std::pair<std::string, int>>::Ok(
        std::make_pair(device_id, static_cast<int>(raw)));
}

common::Result<std::string> EncodeSetTemperaturePayload(
    std::string_view device_id, int celsius)
{
    if (device_id.empty())
    {
        return common::Result<std::string>::Err(
            MakeError(ErrorCode::InvalidArgument, "device id is empty"));
    }
    if (celsius < 16 || celsius > 30)
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "temperature must be 16..30"));
    }
    return common::Result<std::string>::Ok(PayloadOf(JsonValue::Object{
        {"device_id", JsonValue(std::string(device_id))},
        {"temperature", JsonValue(celsius)},
    }));
}

common::Result<std::pair<std::string, int>> DecodeSetTemperaturePayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::pair<std::string, int>>::Err(
            std::move(error));
    }
    const std::string device_id = value.StringOr("device_id", std::string());
    const JsonValue* temperature = value.Find("temperature");
    if (device_id.empty() || temperature == nullptr || !temperature->IsInt())
    {
        return common::Result<std::pair<std::string, int>>::Err(MakeError(
            ErrorCode::InvalidArgument, "temperature payload is malformed"));
    }
    const std::int64_t raw = temperature->AsInt();
    if (raw < 16 || raw > 30)
    {
        return common::Result<std::pair<std::string, int>>::Err(MakeError(
            ErrorCode::InvalidArgument, "temperature must be 16..30"));
    }
    return common::Result<std::pair<std::string, int>>::Ok(
        std::make_pair(device_id, static_cast<int>(raw)));
}

common::Result<std::string> EncodeDeviceControlResultPayload(
    const IpcDeviceControlResult& result)
{
    return common::Result<std::string>::Ok(PayloadOf(JsonValue::Object{
        {"status", JsonValue(result.status)},
        {"message", JsonValue(result.message)},
        {"accepted", JsonValue(result.accepted)},
        {"verified", JsonValue(result.verified)},
    }));
}

common::Result<IpcDeviceControlResult> DecodeDeviceControlResultPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<IpcDeviceControlResult>::Err(std::move(error));
    }
    IpcDeviceControlResult result;
    result.status = value.StringOr("status", std::string());
    result.message = value.StringOr("message", std::string());
    result.accepted = value.BoolOr("accepted", false);
    result.verified = value.BoolOr("verified", false);
    if (result.status.empty())
    {
        return common::Result<IpcDeviceControlResult>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "device control result has no status"));
    }
    return common::Result<IpcDeviceControlResult>::Ok(std::move(result));
}

common::Result<std::string> EncodeHaEntityListPayload(
    const std::vector<IpcHaEntitySummary>& entities)
{
    JsonValue::Array items;
    items.reserve(entities.size());
    for (const IpcHaEntitySummary& entity : entities)
    {
        JsonValue::Array capabilities;
        for (const std::string& capability : entity.capabilities)
        {
            capabilities.emplace_back(capability);
        }
        JsonValue::Array speeds;
        for (const std::string& speed : entity.speed_list)
        {
            speeds.emplace_back(speed);
        }
        JsonValue::Array presets;
        for (const std::string& preset : entity.preset_modes)
        {
            presets.emplace_back(preset);
        }
        items.emplace_back(JsonValue::Object{
            {"entity_id", JsonValue(entity.entity_id)},
            {"name", JsonValue(entity.name)},
            {"domain", JsonValue(entity.domain)},
            {"area", JsonValue(entity.area)},
            {"state", JsonValue(entity.state)},
            {"unit", JsonValue(entity.unit)},
            {"device_class", JsonValue(entity.device_class)},
            {"available", JsonValue(entity.available)},
            {"controllable", JsonValue(entity.controllable)},
            {"power", JsonValue(entity.power)},
            {"locked", JsonValue(entity.locked)},
            {"has_brightness", JsonValue(entity.has_brightness)},
            {"brightness", JsonValue(entity.brightness)},
            {"percentage_step", JsonValue(entity.percentage_step)},
            {"speed_list", JsonValue(std::move(speeds))},
            {"preset_modes", JsonValue(std::move(presets))},
            {"supported_features", JsonValue(entity.supported_features)},
            {"capabilities", JsonValue(std::move(capabilities))},
        });
    }
    return common::Result<std::string>::Ok(PayloadOf(JsonValue::Object{
        {"entities", JsonValue(std::move(items))},
    }));
}

common::Result<std::vector<IpcHaEntitySummary>> DecodeHaEntityListPayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::vector<IpcHaEntitySummary>>::Err(
            std::move(error));
    }
    const JsonValue* entities = value.Find("entities");
    if (entities == nullptr || !entities->IsArray())
    {
        return common::Result<std::vector<IpcHaEntitySummary>>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "entity list payload is malformed"));
    }
    std::vector<IpcHaEntitySummary> out;
    out.reserve(entities->Items().size());
    for (const JsonValue& item : entities->Items())
    {
        if (!item.IsObject())
        {
            return common::Result<std::vector<IpcHaEntitySummary>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "entity entry is not an object"));
        }
        IpcHaEntitySummary summary;
        summary.entity_id = item.StringOr("entity_id", std::string());
        if (summary.entity_id.empty())
        {
            return common::Result<std::vector<IpcHaEntitySummary>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "entity entry has no entity id"));
        }
        summary.name = item.StringOr("name", std::string());
        summary.domain = item.StringOr("domain", std::string());
        summary.area = item.StringOr("area", std::string());
        summary.state = item.StringOr("state", std::string());
        summary.unit = item.StringOr("unit", std::string());
        summary.device_class = item.StringOr("device_class", std::string());
        summary.available = item.BoolOr("available", false);
        summary.controllable = item.BoolOr("controllable", false);
        summary.power = item.BoolOr("power", false);
        summary.locked = item.BoolOr("locked", false);
        summary.has_brightness = item.BoolOr("has_brightness", false);
        summary.brightness =
            static_cast<int>(item.IntOr("brightness", 0));
        summary.percentage_step = item.IntOr("percentage_step", 0);
        if (const JsonValue* step = item.Find("percentage_step");
            step != nullptr && step->IsDouble())
        {
            summary.percentage_step = step->AsDouble();
        }
        summary.supported_features =
            item.IntOr("supported_features", 0);
        const JsonValue* speeds = item.Find("speed_list");
        if (speeds != nullptr && speeds->IsArray())
        {
            for (const JsonValue& speed : speeds->Items())
            {
                if (speed.IsString())
                {
                    summary.speed_list.push_back(speed.AsString());
                }
            }
        }
        const JsonValue* presets = item.Find("preset_modes");
        if (presets != nullptr && presets->IsArray())
        {
            for (const JsonValue& preset : presets->Items())
            {
                if (preset.IsString())
                {
                    summary.preset_modes.push_back(preset.AsString());
                }
            }
        }
        const JsonValue* capabilities = item.Find("capabilities");
        if (capabilities != nullptr && capabilities->IsArray())
        {
            for (const JsonValue& capability : capabilities->Items())
            {
                if (capability.IsString())
                {
                    summary.capabilities.push_back(capability.AsString());
                }
            }
        }
        out.push_back(std::move(summary));
    }
    return common::Result<std::vector<IpcHaEntitySummary>>::Ok(std::move(out));
}

std::string EncodeListEntitiesPayload(bool refresh)
{
    return PayloadOf(JsonValue::Object{{"refresh", JsonValue(refresh)}});
}

common::Result<bool> DecodeListEntitiesPayload(std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<bool>::Err(std::move(error));
    }
    return common::Result<bool>::Ok(value.BoolOr("refresh", false));
}

std::string EncodeVisualProjectFilePayload(std::string_view artifact_id,
                                           std::string_view path)
{
    return PayloadOf(JsonValue::Object{
        {"artifact_id", JsonValue(std::string(artifact_id))},
        {"path", JsonValue(std::string(path))},
    });
}

common::Result<std::pair<std::string, std::string>>
DecodeVisualProjectFilePayload(std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<std::pair<std::string, std::string>>::Err(
            std::move(error));
    }
    const std::string artifact_id = value.StringOr("artifact_id", "");
    const std::string path = value.StringOr("path", "");
    if (artifact_id.empty() || path.empty())
    {
        return common::Result<std::pair<std::string, std::string>>::Err(
            MakeError(ErrorCode::InvalidArgument,
                      "artifact_id and path are required"));
    }
    return common::Result<std::pair<std::string, std::string>>::Ok(
        std::make_pair(artifact_id, path));
}

common::Result<std::string> EncodeVisualLifecyclePayload(
    const VisualLifecycleRequest& request)
{
    return common::Result<std::string>::Ok(PayloadOf(JsonValue::Object{
        {"action", JsonValue(request.action)},
        {"artifact_id", JsonValue(request.artifact_id)},
        {"idempotency_key", JsonValue(request.idempotency_key)},
        {"operation_id", JsonValue(request.operation_id)},
        {"expected_state", JsonValue(request.expected_state)},
    }));
}

common::Result<VisualLifecycleRequest> DecodeVisualLifecyclePayload(
    std::string_view json)
{
    JsonValue value;
    common::Error error;
    if (!PayloadObject(json, value, error))
    {
        return common::Result<VisualLifecycleRequest>::Err(std::move(error));
    }
    VisualLifecycleRequest request;
    request.action = value.StringOr("action", "");
    request.artifact_id = value.StringOr("artifact_id", "");
    request.idempotency_key = value.StringOr("idempotency_key", "");
    request.operation_id = value.StringOr("operation_id", "");
    request.expected_state = value.StringOr("expected_state", "");
    if (request.action != "archive" && request.action != "restore"
        && request.action != "trash"
        && request.action != "restore_from_trash")
    {
        return common::Result<VisualLifecycleRequest>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "action must be archive, restore, trash or restore_from_trash"));
    }
    if (request.artifact_id.empty() || request.artifact_id.size() > 200)
    {
        return common::Result<VisualLifecycleRequest>::Err(MakeError(
            ErrorCode::InvalidArgument, "artifact_id is required"));
    }
    if (request.idempotency_key.empty()
        || request.idempotency_key.size() > 128
        || request.operation_id.empty() || request.operation_id.size() > 128)
    {
        return common::Result<VisualLifecycleRequest>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "idempotency_key and operation_id are required"));
    }
    if (request.expected_state.size() > 32)
    {
        return common::Result<VisualLifecycleRequest>::Err(MakeError(
            ErrorCode::InvalidArgument, "expected_state is too long"));
    }
    return common::Result<VisualLifecycleRequest>::Ok(std::move(request));
}

} // namespace klina::protocol
