#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "klina/agents/ExternalAgent.h"
#include "klina/client/ClientEvents.h"

namespace klina::daemon
{

// Ephemeral high-frequency plane for one running turn.
//
// The durable event store is intentionally not used here: token deltas would
// bloat SQLite, replay old text on reconnect and defeat the bounded PollEvents
// queue. This hub keeps a small per-turn ring of already-validated stream
// events. Losing one is safe because the terminal ClientEvent still carries
// the authoritative reply.
//
// Identity is enforced twice:
//   * SinkFor binds a sink to one (session, turn); the backend validates the
//     envelope lines before calling it;
//   * PushLine rejects an event whose envelope ids differ from the binding.
class TurnStreamHub
{
public:
    using Event = client::ClientStreamEvent;

    struct Limits
    {
        std::size_t max_events_per_turn = 1024;
        std::size_t max_bytes_per_turn = 256u * 1024u;
        std::size_t max_turns = 32;
        std::chrono::seconds idle_ttl{300};
    };

    TurnStreamHub();
    explicit TurnStreamHub(Limits limits);

    TurnStreamHub(const TurnStreamHub&) = delete;
    TurnStreamHub& operator=(const TurnStreamHub&) = delete;

    // Returns a sink bound to the identity. An empty session/turn yields an
    // empty sink so streaming stays off rather than losing its identity.
    agents::ExternalAgentStreamSink SinkFor(std::string session_id,
                                            std::string turn_id);

    // Validates and stores one NDJSON line. Never throws. Invalid lines and
    // out-of-order duplicates are dropped.
    void PushLine(const std::string& session_id, const std::string& turn_id,
                  const std::string& line);

    // Drains up to max events. An empty turn filters nothing; a non-empty turn
    // only returns that turn's events.
    std::vector<Event> Poll(const std::string& turn_id, std::size_t max);

    // Removes one turn (e.g. after an explicit cancellation) or every turn.
    void DropTurn(const std::string& turn_id);
    void DropAll();

    std::size_t Pending(const std::string& turn_id) const;

private:
    struct TurnState
    {
        std::deque<Event> events;
        std::uint64_t last_seq = 0;
        std::size_t bytes = 0;
        std::chrono::steady_clock::time_point touched;
    };

    void PruneLocked(std::chrono::steady_clock::time_point now);
    static std::size_t EventBytes(const Event& event);

    Limits m_Limits;
    mutable std::mutex m_Mutex;
    std::map<std::string, TurnState> m_Turns;
};

} // namespace klina::daemon
