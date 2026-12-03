#pragma once

#include "klina/common/Time.h"
#include "klina/domain/ids.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace klina::client
{

// A TurnReply may carry an opaque payload with an additive
// `presentation` object proposed by the brain. The desktop validates it and
// falls back to the local compiler; an older client simply ignores the field.
// v4 raised the bound from 8 KB to 24 KB for low-level geometry coordinates.
// v5 raises it to 64 KB: a full scene document authored by the brain (no
// template) needs room for nodes, materials, lights, animation and labels,
// while a mesh or texture still travels through an asset reference and never
// through this payload.
inline constexpr std::size_t kMaxClientEventPayloadBytes = 64u * 1024u;

enum class ClientEventKind
{
    TurnAccepted = 0,
    TurnProgress,
    TurnReply,
    TurnCompleted,
    TurnFailed,
    TurnCancelled,
};

const char* ClientEventKindName(ClientEventKind kind);

// One event in the per-turn stream:
//   TurnAccepted -> zero or more TurnProgress/TurnReply -> exactly one terminal
//   (TurnCompleted / TurnFailed / TurnCancelled).
struct ClientEvent
{
    domain::EventId event_id;
    ClientEventKind kind = ClientEventKind::TurnAccepted;
    domain::TurnId turn_id;
    domain::TaskId task_id;
    std::string text; // reply text, progress note or failure description
    // Optional, bounded JSON object carried on TurnReply. It only ever holds
    // presentation hints, never authority. "{}" means absent.
    std::string payload_json = "{}";
    common::Timestamp occurred_at{};
};

// Ephemeral per-turn progress from the external agent. Unlike ClientEvent it
// is never persisted, has no EventId and is not replayable: it exists only to
// shorten the time to visible text and to announce artifacts while the turn
// is still running. Losing a stream event is acceptable; the terminal
// ClientEvent remains the authority.
struct ClientStreamEvent
{
    std::string session_id;
    std::string turn_id;
    // text_delta, tool_start, tool_complete, artifact_published,
    // turn_complete, turn_error.
    std::string event;
    std::uint64_t seq = 0;
    // Bounded JSON object copied from the bridge envelope. It never carries
    // tool arguments or results.
    std::string data_json = "{}";
    // Milliseconds since the bridge started the turn; 0 when unavailable.
    double timestamp_ms = 0.0;
};

inline constexpr std::size_t kMaxClientStreamEventBytes = 64u * 1024u;

} // namespace klina::client
