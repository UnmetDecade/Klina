#include "klina/protocol/TaskProtocol.h"

#include <chrono>
#include <optional>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"

namespace klina::protocol
{

namespace
{

using common::JsonValue;
using common::MakeError;
using common::ErrorCode;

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

JsonValue::Object MakeEventObject(const domain::TaskEvent& event)
{
    JsonValue payload;
    if (!JsonValue::TryParse(event.payload_json, payload))
    {
        payload = JsonValue(JsonValue::Object{});
    }
    return JsonValue::Object{
        {"created_at", JsonValue(common::UnixMillis(event.created_at))},
        {"event_id", JsonValue(event.event_id.Value().ToString())},
        {"kind", JsonValue(domain::TaskEventKindName(event.kind))},
        {"payload", std::move(payload)},
        {"sequence", JsonValue(static_cast<std::int64_t>(event.sequence))},
        {"task_id", JsonValue(event.task_id.Value().ToString())},
        {"turn_id", JsonValue(event.turn_id.Value().ToString())},
    };
}

std::string PayloadMessage(const std::string& payload_json)
{
    JsonValue payload;
    if (!JsonValue::TryParse(payload_json, payload))
    {
        return {};
    }
    return payload.StringOr("message", "");
}

} // namespace

bool TryParseTaskEventKind(std::string_view text, domain::TaskEventKind& kind)
{
    // One mapping, shared with the agent backends and storage.
    return domain::TryParseTaskEventKind(text, kind);
}

common::Result<std::string> EncodeTaskEvent(const domain::TaskEvent& event)
{
    if (event.event_id.IsNil())
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event has no event id"));
    }
    JsonValue payload;
    if (!JsonValue::TryParse(event.payload_json, payload)
        || !payload.IsObject())
    {
        return common::Result<std::string>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "task event payload is not a JSON object"));
    }
    return common::Result<std::string>::Ok(
        JsonValue(MakeEventObject(event)).Dump());
}

common::Result<domain::TaskEvent> DecodeTaskEvent(std::string_view json,
                                                   std::string* unknown_kind)
{
    JsonValue value;
    if (!JsonValue::TryParse(json, value) || !value.IsObject())
    {
        return common::Result<domain::TaskEvent>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event is not a JSON object"));
    }
    domain::TaskEvent event;
    const std::optional<common::Uuid> event_id =
        ReadUuid(value, "event_id");
    const std::optional<common::Uuid> task_id = ReadUuid(value, "task_id");
    const std::optional<common::Uuid> turn_id = ReadUuid(value, "turn_id");
    if (!event_id.has_value() || !task_id.has_value()
        || !turn_id.has_value())
    {
        return common::Result<domain::TaskEvent>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event ids are malformed"));
    }
    event.event_id = domain::EventId(*event_id);
    event.task_id = domain::TaskId(*task_id);
    event.turn_id = domain::TurnId(*turn_id);
    const JsonValue* kind = value.Find("kind");
    if (kind == nullptr || !kind->IsString() || kind->AsString().empty())
    {
        return common::Result<domain::TaskEvent>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event kind is missing"));
    }
    if (!protocol::TryParseTaskEventKind(kind->AsString(), event.kind))
    {
        // Forward compatibility: an older reader keeps the event as a generic
        // progress entry instead of failing the whole batch.
        event.kind = domain::TaskEventKind::StatusChanged;
        if (unknown_kind != nullptr)
        {
            *unknown_kind = kind->AsString();
        }
    }
    const JsonValue* sequence = value.Find("sequence");
    if (sequence == nullptr || !sequence->IsInt()
        || sequence->AsInt() < 0)
    {
        return common::Result<domain::TaskEvent>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event sequence is invalid"));
    }
    event.sequence = static_cast<std::uint64_t>(sequence->AsInt());
    const JsonValue* payload = value.Find("payload");
    if (payload == nullptr || !payload->IsObject())
    {
        return common::Result<domain::TaskEvent>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "task event payload is not an object"));
    }
    if (unknown_kind != nullptr && !unknown_kind->empty())
    {
        JsonValue::Object object = payload->Members();
        if (object.find("original_kind") == object.end())
        {
            object["original_kind"] = JsonValue(*unknown_kind);
        }
        event.payload_json = JsonValue(std::move(object)).Dump();
    }
    else
    {
        event.payload_json = payload->Dump();
    }
    const JsonValue* created_at = value.Find("created_at");
    if (created_at == nullptr || !created_at->IsInt()
        || created_at->AsInt() < 0)
    {
        return common::Result<domain::TaskEvent>::Err(MakeError(
            ErrorCode::InvalidArgument, "task event created_at is invalid"));
    }
    event.created_at = common::Timestamp(std::chrono::milliseconds(
        created_at->AsInt()));
    return common::Result<domain::TaskEvent>::Ok(std::move(event));
}

client::TaskPhase TaskPhaseFor(domain::TaskStatus status)
{
    switch (status)
    {
    case domain::TaskStatus::Queued:
    case domain::TaskStatus::Planning:
        return client::TaskPhase::Accepted;
    case domain::TaskStatus::Running:
    case domain::TaskStatus::WaitingForConfirmation:
        return client::TaskPhase::Running;
    case domain::TaskStatus::Completed:
        return client::TaskPhase::Completed;
    case domain::TaskStatus::Cancelled:
        return client::TaskPhase::Cancelled;
    case domain::TaskStatus::Failed:
    case domain::TaskStatus::RecoveryRequired:
        return client::TaskPhase::Failed;
    }
    return client::TaskPhase::Failed;
}

client::TaskSnapshot SnapshotForTask(const domain::AgentTask& task)
{
    client::TaskSnapshot snapshot;
    snapshot.handle.turn_id = task.turn_id;
    snapshot.handle.task_id = task.task_id;
    snapshot.phase = TaskPhaseFor(task.status);
    snapshot.last_reply = task.reply;
    snapshot.error = task.error.ok() ? std::string() : task.error.message;
    snapshot.updated_at = task.updated_at;
    return snapshot;
}

common::Result<std::string> EncodeTaskSnapshot(
    const client::TaskSnapshot& snapshot)
{
    const JsonValue::Object object{
        {"error", JsonValue(snapshot.error)},
        {"last_reply", JsonValue(snapshot.last_reply)},
        {"phase", JsonValue(client::TaskPhaseName(snapshot.phase))},
        {"task_id", JsonValue(snapshot.handle.task_id.Value().ToString())},
        {"turn_id", JsonValue(snapshot.handle.turn_id.Value().ToString())},
        {"updated_at", JsonValue(common::UnixMillis(snapshot.updated_at))},
    };
    return common::Result<std::string>::Ok(JsonValue(object).Dump());
}

common::Result<client::TaskSnapshot> DecodeTaskSnapshot(std::string_view json)
{
    JsonValue value;
    if (!JsonValue::TryParse(json, value) || !value.IsObject())
    {
        return common::Result<client::TaskSnapshot>::Err(MakeError(
            ErrorCode::InvalidArgument, "task snapshot is not a JSON object"));
    }
    client::TaskSnapshot snapshot;
    const std::optional<common::Uuid> task_id = ReadUuid(value, "task_id");
    const std::optional<common::Uuid> turn_id = ReadUuid(value, "turn_id");
    if (!task_id.has_value() || !turn_id.has_value())
    {
        return common::Result<client::TaskSnapshot>::Err(MakeError(
            ErrorCode::InvalidArgument, "task snapshot ids are malformed"));
    }
    snapshot.handle.task_id = domain::TaskId(*task_id);
    snapshot.handle.turn_id = domain::TurnId(*turn_id);
    const std::string phase = value.StringOr("phase", "");
    if (phase == "accepted")
    {
        snapshot.phase = client::TaskPhase::Accepted;
    }
    else if (phase == "running")
    {
        snapshot.phase = client::TaskPhase::Running;
    }
    else if (phase == "completed")
    {
        snapshot.phase = client::TaskPhase::Completed;
    }
    else if (phase == "failed")
    {
        snapshot.phase = client::TaskPhase::Failed;
    }
    else if (phase == "cancelled")
    {
        snapshot.phase = client::TaskPhase::Cancelled;
    }
    else
    {
        return common::Result<client::TaskSnapshot>::Err(MakeError(
            ErrorCode::InvalidArgument, "task snapshot phase is unknown"));
    }
    snapshot.last_reply = value.StringOr("last_reply", "");
    snapshot.error = value.StringOr("error", "");
    const JsonValue* updated_at = value.Find("updated_at");
    if (updated_at == nullptr || !updated_at->IsInt()
        || updated_at->AsInt() < 0)
    {
        return common::Result<client::TaskSnapshot>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "task snapshot updated_at is invalid"));
    }
    snapshot.updated_at = common::Timestamp(
        std::chrono::milliseconds(updated_at->AsInt()));
    return common::Result<client::TaskSnapshot>::Ok(std::move(snapshot));
}

std::vector<client::ClientEvent> ToClientEvents(const domain::AgentTask& task,
                                                const domain::TaskEvent& event)
{
    std::vector<client::ClientEvent> events;
    const auto base = [&]() {
        client::ClientEvent client_event;
        client_event.event_id = event.event_id;
        client_event.turn_id = task.turn_id;
        client_event.task_id = task.task_id;
        client_event.occurred_at =
            common::UnixMillis(event.created_at) == 0 ? common::Now()
                                                      : event.created_at;
        return client_event;
    };

    switch (event.kind)
    {
    case domain::TaskEventKind::Accepted:
    {
        client::ClientEvent client_event = base();
        client_event.kind = client::ClientEventKind::TurnAccepted;
        events.push_back(std::move(client_event));
        break;
    }
    case domain::TaskEventKind::StatusChanged:
    case domain::TaskEventKind::ToolResult:
    case domain::TaskEventKind::ToolCallStarted:
    case domain::TaskEventKind::ToolCallProgress:
    case domain::TaskEventKind::ToolCallFinished:
    case domain::TaskEventKind::AgentProcessStarted:
    case domain::TaskEventKind::AgentProcessExited:
    case domain::TaskEventKind::AgentProcessCrashed:
    {
        client::ClientEvent client_event = base();
        client_event.kind = client::ClientEventKind::TurnProgress;
        client_event.text = PayloadMessage(event.payload_json);
        if (client_event.text.empty())
        {
            client_event.text = domain::TaskEventKindName(event.kind);
        }
        events.push_back(std::move(client_event));
        break;
    }
    case domain::TaskEventKind::Completed:
    {
        client::ClientEvent reply = base();
        reply.kind = client::ClientEventKind::TurnReply;
        reply.text = task.reply.empty() ? PayloadMessage(event.payload_json)
                                        : task.reply;
        // Forward the Completed payload only when it actually carries an
        // additive hint (presentation, audit or display). All other payload
        // shapes stay as before, so older clients and daemons see no change.
        if (event.payload_json.size()
            <= client::kMaxClientEventPayloadBytes)
        {
            JsonValue payload;
            if (JsonValue::TryParse(event.payload_json, payload)
                && payload.IsObject()
                && (payload.Find("presentation") != nullptr
                    || payload.Find("audit") != nullptr
                    || payload.Find("display") != nullptr))
            {
                reply.payload_json = event.payload_json;
            }
        }
        reply.event_id = domain::EventId(common::Uuid::Generate());
        client::ClientEvent done = base();
        done.kind = client::ClientEventKind::TurnCompleted;
        events.push_back(std::move(reply));
        events.push_back(std::move(done));
        break;
    }
    case domain::TaskEventKind::Failed:
    {
        client::ClientEvent client_event = base();
        client_event.kind = client::ClientEventKind::TurnFailed;
        client_event.text = task.error.ok() ? PayloadMessage(event.payload_json)
                                            : task.error.message;
        events.push_back(std::move(client_event));
        break;
    }
    case domain::TaskEventKind::Cancelled:
    {
        client::ClientEvent client_event = base();
        client_event.kind = client::ClientEventKind::TurnCancelled;
        client_event.text = task.reply.empty() ? "cancelled" : task.reply;
        events.push_back(std::move(client_event));
        break;
    }
    }
    return events;
}

std::string StatusPayload(domain::TaskStatus status,
                          const std::string& agent_id,
                          const std::string& explanation)
{
    const JsonValue::Object object{
        {"agent_id", JsonValue(agent_id)},
        {"explanation", JsonValue(explanation)},
        {"message", JsonValue(std::string("status: ")
                              + domain::TaskStatusName(status))},
        {"status", JsonValue(domain::TaskStatusName(status))},
    };
    return JsonValue(object).Dump();
}

std::string ToolResultPayload(const std::string& tool_id,
                              const std::string& status,
                              const std::string& message)
{
    const JsonValue::Object object{
        {"message", JsonValue(message)},
        {"status", JsonValue(status)},
        {"tool_id", JsonValue(tool_id)},
    };
    return JsonValue(object).Dump();
}

std::string ErrorPayload(const domain::ExecutionError& error)
{
    const JsonValue::Object object{
        {"kind", JsonValue(domain::ExecutionErrorKindName(error.kind))},
        {"message", JsonValue(error.message)},
        {"retryable", JsonValue(error.retryable)},
    };
    return JsonValue(object).Dump();
}

std::string CompletedPayload(const std::string& reply)
{
    const JsonValue::Object object{
        {"message", JsonValue(reply)},
        {"status", JsonValue(domain::TaskStatusName(
                       domain::TaskStatus::Completed))},
    };
    return JsonValue(object).Dump();
}

std::string CompletedPayload(const std::string& reply,
                             const std::string& presentation)
{
    const auto base = [&reply]() {
        return JsonValue::Object{
            {"message", JsonValue(reply)},
            {"status", JsonValue(domain::TaskStatusName(
                           domain::TaskStatus::Completed))},
        };
    };
    if (presentation.empty()
        || presentation.size() > client::kMaxClientEventPayloadBytes)
    {
        return JsonValue(base()).Dump();
    }
    JsonValue parsed;
    if (!JsonValue::TryParse(presentation, parsed) || !parsed.IsObject())
    {
        // The brain's hint is optional. A malformed one is dropped here and
        // the renderer's local compiler remains the source of truth.
        return JsonValue(base()).Dump();
    }
    JsonValue::Object object = base();
    object.emplace("presentation", std::move(parsed));
    std::string encoded = JsonValue(object).Dump();
    // The 64 KB cap applies to the whole Completed payload, not only the
    // nested object. If the reply plus presentation would exceed it, drop the
    // hint; the reply itself is never truncated.
    if (encoded.size() > client::kMaxClientEventPayloadBytes)
    {
        return JsonValue(base()).Dump();
    }
    return encoded;
}

std::string CompletedPayload(const std::string& reply,
                             const std::string& presentation,
                             const std::string& audit,
                             const std::string& display)
{
    const auto base = [&reply]() {
        return JsonValue::Object{
            {"message", JsonValue(reply)},
            {"status", JsonValue(domain::TaskStatusName(
                           domain::TaskStatus::Completed))},
        };
    };
    JsonValue presentation_value;
    const bool has_presentation =
        !presentation.empty()
        && presentation.size() <= client::kMaxClientEventPayloadBytes
        && JsonValue::TryParse(presentation, presentation_value)
        && presentation_value.IsObject();
    JsonValue audit_value;
    const bool has_audit =
        !audit.empty()
        && audit.size() <= client::kMaxClientEventPayloadBytes
        && JsonValue::TryParse(audit, audit_value) && audit_value.IsObject();
    JsonValue display_value;
    const bool has_display =
        !display.empty()
        && display.size() <= client::kMaxClientEventPayloadBytes
        && JsonValue::TryParse(display, display_value)
        && display_value.IsObject();
    if (!has_presentation && !has_audit && !has_display)
    {
        return JsonValue(base()).Dump();
    }
    const auto encode = [&](bool with_presentation, bool with_audit,
                            bool with_display) {
        JsonValue::Object object = base();
        if (with_presentation)
        {
            object.emplace("presentation", presentation_value);
        }
        if (with_audit)
        {
            object.emplace("audit", audit_value);
        }
        if (with_display)
        {
            object.emplace("display", display_value);
        }
        return JsonValue(object).Dump();
    };
    // The 64 KB cap applies to the whole Completed payload. Shed in this
    // order: audit (small, redundant), then presentation (the native scene),
    // then display (the agent-published artifact manifest). A display is the
    // product of a real backend loop, so it is the last optional hint to go;
    // the reply itself is never truncated.
    std::string encoded = encode(has_presentation, has_audit, has_display);
    if (encoded.size() <= client::kMaxClientEventPayloadBytes)
    {
        return encoded;
    }
    if (has_audit)
    {
        encoded = encode(has_presentation, false, has_display);
        if (encoded.size() <= client::kMaxClientEventPayloadBytes)
        {
            return encoded;
        }
    }
    if (has_presentation)
    {
        encoded = encode(false, false, has_display);
        if (encoded.size() <= client::kMaxClientEventPayloadBytes)
        {
            return encoded;
        }
    }
    if (has_display)
    {
        encoded = encode(false, false, true);
        if (encoded.size() <= client::kMaxClientEventPayloadBytes)
        {
            return encoded;
        }
    }
    return JsonValue(base()).Dump();
}

std::string CompletedPayload(const std::string& reply,
                             const std::string& presentation,
                             const std::string& audit)
{
    return CompletedPayload(reply, presentation, audit, std::string());
}

} // namespace klina::protocol
