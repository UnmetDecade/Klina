#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "klina/client/ClientEvents.h"
#include "klina/client/TaskSnapshot.h"
#include "klina/common/Result.h"
#include "klina/domain/AgentTask.h"

namespace klina::protocol
{

// Wire codecs for durable task records. The daemon and any future transport
// use these instead of inventing a second representation. Decoding is
// bounded (JsonValue limits) and rejects unknown kinds.

bool TryParseTaskEventKind(std::string_view text,
                           domain::TaskEventKind& kind);

common::Result<std::string> EncodeTaskEvent(const domain::TaskEvent& event);
// Decoding tolerates an unknown future kind: it becomes StatusChanged with
// "original_kind" added to the payload, and the unknown name is reported
// through `unknown_kind` when supplied. Missing or non-string kind still
// fails. This keeps an older reader from dropping the whole event stream.
common::Result<domain::TaskEvent> DecodeTaskEvent(
    std::string_view json, std::string* unknown_kind = nullptr);

common::Result<std::string> EncodeTaskSnapshot(
    const client::TaskSnapshot& snapshot);
common::Result<client::TaskSnapshot> DecodeTaskSnapshot(
    std::string_view json);

client::TaskPhase TaskPhaseFor(domain::TaskStatus status);
client::TaskSnapshot SnapshotForTask(const domain::AgentTask& task);

// Maps one durable task event to the client stream. Completed produces a
// TurnReply followed by TurnCompleted; the reply text comes from task.
std::vector<client::ClientEvent> ToClientEvents(const domain::AgentTask& task,
                                                const domain::TaskEvent& event);

// Payload builders. They are JSON object strings and never carry credentials
// or raw tool arguments.
std::string StatusPayload(domain::TaskStatus status,
                          const std::string& agent_id,
                          const std::string& explanation);
std::string ToolResultPayload(const std::string& tool_id,
                              const std::string& status,
                              const std::string& message);
std::string ErrorPayload(const domain::ExecutionError& error);
std::string CompletedPayload(const std::string& reply);
// Additive overload: embeds a validated, bounded presentation object
// under "presentation". An empty, malformed or oversized value is omitted, so
// the base payload is always valid.
std::string CompletedPayload(const std::string& reply,
                             const std::string& presentation);
// Live-readings overload: embeds a validated, bounded audit object under
// "audit" next to the optional presentation. Both are dropped on malformed,
// oversized or over-budget input; the reply itself is never truncated.
std::string CompletedPayload(const std::string& reply,
                             const std::string& presentation,
                             const std::string& audit);
// Multi-backend display overload: embeds a bounded display manifest under
// "display" beside presentation/audit. Shed order under the payload cap is
// audit, then presentation, then display, so the agent-published artifact
// survives longest; the reply is never truncated.
std::string CompletedPayload(const std::string& reply,
                             const std::string& presentation,
                             const std::string& audit,
                             const std::string& display);

} // namespace klina::protocol
