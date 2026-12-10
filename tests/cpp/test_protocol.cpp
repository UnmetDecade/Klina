#include "doctest.h"

#include <string>

#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/domain/AgentTask.h"
#include "klina/protocol/IpcProtocol.h"
#include "klina/protocol/TaskProtocol.h"

using klina::common::ErrorCode;
using klina::common::Now;
using klina::common::Uuid;
using klina::domain::EventId;
using klina::domain::TaskEvent;
using klina::domain::TaskEventKind;
using klina::domain::TaskId;
using klina::domain::TurnId;
using klina::protocol::DecodeTaskEvent;
using klina::protocol::EncodeTaskEvent;
using klina::protocol::TryParseTaskEventKind;

namespace
{

TaskEvent MakeEvent()
{
    TaskEvent event;
    event.event_id = EventId(Uuid::Generate());
    event.task_id = TaskId(Uuid::Generate());
    event.turn_id = TurnId(Uuid::Generate());
    event.sequence = 7;
    event.kind = TaskEventKind::ToolResult;
    event.payload_json = R"({"message":"ok","status":"confirmed"})";
    event.created_at = Now();
    return event;
}

} // namespace

TEST_CASE("Task events round-trip through the wire codec")
{
    const TaskEvent event = MakeEvent();
    const auto encoded = EncodeTaskEvent(event);
    REQUIRE(encoded.ok());

    const auto decoded = DecodeTaskEvent(encoded.Value());
    REQUIRE(decoded.ok());
    CHECK(decoded.Value().event_id == event.event_id);
    CHECK(decoded.Value().task_id == event.task_id);
    CHECK(decoded.Value().turn_id == event.turn_id);
    CHECK(decoded.Value().sequence == 7);
    CHECK(decoded.Value().kind == TaskEventKind::ToolResult);
    CHECK(decoded.Value().payload_json
          == R"({"message":"ok","status":"confirmed"})");
}

TEST_CASE("New lifecycle kinds decode while genuinely unknown kinds fail")
{
    TaskEventKind kind = TaskEventKind::Accepted;
    CHECK(klina::protocol::TryParseTaskEventKind("tool_call_started", kind));
    CHECK(kind == TaskEventKind::ToolCallStarted);
    CHECK(klina::protocol::TryParseTaskEventKind("agent_process_crashed", kind));
    CHECK(kind == TaskEventKind::AgentProcessCrashed);
    CHECK_FALSE(klina::protocol::TryParseTaskEventKind("future_unknown", kind));
    CHECK_FALSE(klina::protocol::TryParseTaskEventKind("", kind));
    CHECK(klina::protocol::TryParseTaskEventKind("accepted", kind));
    CHECK(kind == TaskEventKind::Accepted);

    const std::string unknown =
        R"({"created_at":1,"event_id":"00000000-0000-4000-8000-000000000001",)"
        R"("kind":"future_unknown","payload":{},)"
        R"("sequence":1,"task_id":"00000000-0000-4000-8000-000000000002",)"
        R"("turn_id":"00000000-0000-4000-8000-000000000003"})";
    std::string original;
    const auto decoded = DecodeTaskEvent(unknown, &original);
    REQUIRE(decoded.ok());
    CHECK(original == "future_unknown");
    CHECK(decoded.Value().kind == TaskEventKind::StatusChanged);
    CHECK(decoded.Value().payload_json.find("original_kind")
          != std::string::npos);

    // A missing or empty kind is malformed and still fails.
    const std::string missing_kind =
        R"({"created_at":1,"event_id":"00000000-0000-4000-8000-000000000001",)"
        R"("payload":{},"sequence":1,)"
        R"("task_id":"00000000-0000-4000-8000-000000000002",)"
        R"("turn_id":"00000000-0000-4000-8000-000000000003"})";
    CHECK_FALSE(DecodeTaskEvent(missing_kind).ok());
}

TEST_CASE("New lifecycle events round-trip and map to client progress")
{
    TaskEvent event = MakeEvent();
    event.kind = TaskEventKind::ToolCallStarted;
    event.payload_json = R"({"message":"calling light","tool_call_id":"x"})";

    const auto encoded = EncodeTaskEvent(event);
    REQUIRE(encoded.ok());
    const auto decoded = DecodeTaskEvent(encoded.Value());
    REQUIRE(decoded.ok());
    CHECK(decoded.Value().kind == TaskEventKind::ToolCallStarted);

    klina::domain::AgentTask task;
    task.task_id = event.task_id;
    task.turn_id = event.turn_id;
    const auto client_events =
        klina::protocol::ToClientEvents(task, event);
    REQUIRE(client_events.size() == 1);
    CHECK(client_events[0].kind
          == klina::client::ClientEventKind::TurnProgress);
    CHECK(client_events[0].text == "calling light");
}

TEST_CASE("Task event payloads must be JSON objects")
{
    TaskEvent event = MakeEvent();
    event.payload_json = "[]";
    const auto encoded = EncodeTaskEvent(event);
    CHECK_FALSE(encoded.ok());
    CHECK(encoded.GetError().code == ErrorCode::InvalidArgument);
}

TEST_CASE("Visual lifecycle IPC payloads validate and round-trip")
{
    using klina::protocol::DecodeVisualLifecyclePayload;
    using klina::protocol::EncodeVisualLifecyclePayload;
    using klina::protocol::VisualLifecycleRequest;

    klina::protocol::IpcKind kind = klina::protocol::IpcKind::Hello;
    CHECK(klina::protocol::TryParseIpcKind(
        "visual_project_lifecycle", kind));
    CHECK(kind == klina::protocol::IpcKind::VisualProjectLifecycle);
    CHECK(std::string(klina::protocol::IpcKindName(kind))
          == "visual_project_lifecycle");

    VisualLifecycleRequest request;
    request.action = "trash";
    request.artifact_id = "dalpha";
    request.idempotency_key = "key-1";
    request.operation_id = "op-1";
    request.expected_state = "active";
    const auto encoded = EncodeVisualLifecyclePayload(request);
    REQUIRE(encoded.ok());
    const auto decoded = DecodeVisualLifecyclePayload(encoded.Value());
    REQUIRE(decoded.ok());
    CHECK(decoded.Value().action == "trash");
    CHECK(decoded.Value().artifact_id == "dalpha");
    CHECK(decoded.Value().idempotency_key == "key-1");
    CHECK(decoded.Value().operation_id == "op-1");
    CHECK(decoded.Value().expected_state == "active");

    // Purge is deliberately not an action, and ids cannot be empty.
    const auto purge = DecodeVisualLifecyclePayload(
        R"({"action":"purge","artifact_id":"dalpha",)"
        R"("idempotency_key":"k","operation_id":"o"})");
    CHECK_FALSE(purge.ok());
    const auto missing_key = DecodeVisualLifecyclePayload(
        R"({"action":"archive","artifact_id":"dalpha",)"
        R"("idempotency_key":"","operation_id":"o"})");
    CHECK_FALSE(missing_key.ok());
}

TEST_CASE("Rename session IPC payloads validate and round-trip")
{
    using klina::protocol::DecodeRenameSessionPayload;
    using klina::protocol::EncodeRenameSessionPayload;
    using klina::protocol::RenameSessionRequest;

    klina::protocol::IpcKind kind = klina::protocol::IpcKind::Hello;
    CHECK(klina::protocol::TryParseIpcKind("rename_session", kind));
    CHECK(kind == klina::protocol::IpcKind::RenameSession);
    CHECK(std::string(klina::protocol::IpcKindName(kind))
          == "rename_session");

    RenameSessionRequest request;
    request.session_id = Uuid::Generate().ToString();
    request.title = "新的会话标题";
    const auto encoded = EncodeRenameSessionPayload(request);
    REQUIRE(encoded.ok());
    const auto decoded = DecodeRenameSessionPayload(encoded.Value());
    REQUIRE(decoded.ok());
    CHECK(decoded.Value().session_id == request.session_id);
    CHECK(decoded.Value().title == request.title);

    // A malformed session id and an empty or over-long title are rejected on
    // both encode and decode, so the daemon never sees them.
    RenameSessionRequest bad_id;
    bad_id.session_id = "not-a-uuid";
    bad_id.title = "x";
    CHECK_FALSE(EncodeRenameSessionPayload(bad_id).ok());

    RenameSessionRequest empty_title;
    empty_title.session_id = request.session_id;
    CHECK_FALSE(EncodeRenameSessionPayload(empty_title).ok());

    RenameSessionRequest long_title;
    long_title.session_id = request.session_id;
    long_title.title = std::string(121, 'a');
    CHECK_FALSE(EncodeRenameSessionPayload(long_title).ok());
    CHECK_FALSE(DecodeRenameSessionPayload(
                    std::string(R"({"session_id":"not-a-uuid","title":"x"})"))
                    .ok());
    CHECK_FALSE(
        DecodeRenameSessionPayload(std::string(R"({"session_id":")")
                                   + request.session_id
                                   + std::string(R"(","title":""})"))
            .ok());
}
