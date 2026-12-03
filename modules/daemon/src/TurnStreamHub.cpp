#include "klina/daemon/TurnStreamHub.h"

#include <algorithm>
#include <utility>

#include "klina/common/Json.h"

namespace klina::daemon
{

namespace
{

using common::JsonValue;

constexpr const char* kStreamSchema = "klina.turn_event.v1";

bool KnownEvent(const std::string& name)
{
    return name == "text_delta" || name == "tool_start"
        || name == "tool_complete" || name == "artifact_published"
        || name == "turn_complete" || name == "turn_error";
}

bool IsCorrection(const JsonValue& data)
{
    return data.BoolOr("correction", false);
}

} // namespace

TurnStreamHub::TurnStreamHub()
    : TurnStreamHub(Limits{})
{
}

TurnStreamHub::TurnStreamHub(Limits limits)
    : m_Limits(limits)
{
    if (m_Limits.max_events_per_turn == 0)
    {
        m_Limits.max_events_per_turn = 1;
    }
    if (m_Limits.max_bytes_per_turn == 0)
    {
        m_Limits.max_bytes_per_turn = 1;
    }
    if (m_Limits.max_turns == 0)
    {
        m_Limits.max_turns = 1;
    }
}

agents::ExternalAgentStreamSink TurnStreamHub::SinkFor(
    std::string session_id, std::string turn_id)
{
    if (session_id.empty() || turn_id.empty())
    {
        return {};
    }
    return [this, session_id = std::move(session_id),
            turn_id = std::move(turn_id)](const std::string& line) {
        PushLine(session_id, turn_id, line);
    };
}

void TurnStreamHub::PushLine(const std::string& session_id,
                             const std::string& turn_id,
                             const std::string& line)
{
    if (session_id.empty() || turn_id.empty()
        || line.size() > client::kMaxClientStreamEventBytes)
    {
        return;
    }
    JsonValue envelope;
    if (!JsonValue::TryParse(line, envelope) || !envelope.IsObject())
    {
        return;
    }
    if (envelope.StringOr("schema", std::string()) != kStreamSchema)
    {
        return;
    }
    const std::string name = envelope.StringOr("event", std::string());
    if (!KnownEvent(name))
    {
        return;
    }
    if (envelope.StringOr("session_id", std::string()) != session_id
        || envelope.StringOr("turn_id", std::string()) != turn_id)
    {
        return;
    }
    const JsonValue* seq_value = envelope.Find("seq");
    if (seq_value == nullptr || !seq_value->IsInt()
        || seq_value->AsInt() <= 0)
    {
        return;
    }
    const JsonValue* data = envelope.Find("data");
    if (data == nullptr || !data->IsObject())
    {
        return;
    }
    const std::string data_json = data->Dump();
    if (data_json.size() > client::kMaxClientStreamEventBytes)
    {
        return;
    }

    Event event;
    event.session_id = session_id;
    event.turn_id = turn_id;
    event.event = name;
    event.seq = static_cast<std::uint64_t>(seq_value->AsInt());
    event.data_json = data_json;
    const JsonValue* timestamp = envelope.Find("timestamp");
    if (timestamp != nullptr && timestamp->IsNumber())
    {
        event.timestamp_ms = timestamp->AsDouble();
    }

    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_Mutex);
    PruneLocked(now);
    auto it = m_Turns.find(turn_id);
    if (it == m_Turns.end())
    {
        while (m_Turns.size() >= m_Limits.max_turns && !m_Turns.empty())
        {
            // Evict the least recently touched turn. This is a bounded cache,
            // not a delivery guarantee.
            auto oldest = m_Turns.begin();
            for (auto candidate = m_Turns.begin(); candidate != m_Turns.end();
                 ++candidate)
            {
                if (candidate->second.touched < oldest->second.touched)
                {
                    oldest = candidate;
                }
            }
            m_Turns.erase(oldest);
        }
        it = m_Turns.emplace(turn_id, TurnState{}).first;
        it->second.touched = now;
    }
    TurnState& state = it->second;
    state.touched = now;
    // Strictly increasing seq makes duplicate or reordered lines harmless.
    if (event.seq <= state.last_seq)
    {
        return;
    }
    state.last_seq = event.seq;

    if (name == "text_delta" && !IsCorrection(*data)
        && !state.events.empty()
        && state.events.back().event == "text_delta")
    {
        // Coalesce adjacent deltas so a token stream stays a few events, not
        // one event per token. The desktop appends text either way.
        JsonValue previous;
        if (JsonValue::TryParse(state.events.back().data_json, previous)
            && previous.IsObject() && !IsCorrection(previous))
        {
            Event& last = state.events.back();
            const std::string merged = previous.StringOr("text", std::string())
                + data->StringOr("text", std::string());
            JsonValue::Object merged_data{
                {"text", JsonValue(merged)},
                {"channel", JsonValue("reply")},
            };
            const std::string merged_json = JsonValue(std::move(merged_data))
                .Dump();
            if (merged_json.size() <= client::kMaxClientStreamEventBytes)
            {
                state.bytes -= EventBytes(last);
                last.data_json = merged_json;
                last.seq = event.seq;
                state.bytes += EventBytes(last);
                return;
            }
        }
    }

    const std::size_t event_bytes = EventBytes(event);
    while (!state.events.empty()
           && (state.events.size() >= m_Limits.max_events_per_turn
               || state.bytes + event_bytes
                   > m_Limits.max_bytes_per_turn))
    {
        state.bytes -= EventBytes(state.events.front());
        state.events.pop_front();
    }
    if (event_bytes > m_Limits.max_bytes_per_turn)
    {
        return;
    }
    state.bytes += event_bytes;
    state.events.push_back(std::move(event));
}

std::vector<TurnStreamHub::Event> TurnStreamHub::Poll(
    const std::string& turn_id, std::size_t max)
{
    std::vector<Event> drained;
    if (max == 0)
    {
        return drained;
    }
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_Mutex);
    PruneLocked(now);
    const auto drain = [&](TurnState& state) {
        while (!state.events.empty() && drained.size() < max)
        {
            state.bytes -= EventBytes(state.events.front());
            drained.push_back(std::move(state.events.front()));
            state.events.pop_front();
        }
        state.touched = now;
    };
    if (!turn_id.empty())
    {
        const auto it = m_Turns.find(turn_id);
        if (it != m_Turns.end())
        {
            drain(it->second);
        }
        return drained;
    }
    for (auto& entry : m_Turns)
    {
        drain(entry.second);
        if (drained.size() >= max)
        {
            break;
        }
    }
    return drained;
}

void TurnStreamHub::DropTurn(const std::string& turn_id)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Turns.erase(turn_id);
}

void TurnStreamHub::DropAll()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Turns.clear();
}

std::size_t TurnStreamHub::Pending(const std::string& turn_id) const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_Turns.find(turn_id);
    return it == m_Turns.end() ? 0 : it->second.events.size();
}

void TurnStreamHub::PruneLocked(std::chrono::steady_clock::time_point now)
{
    for (auto it = m_Turns.begin(); it != m_Turns.end();)
    {
        if (now - it->second.touched > m_Limits.idle_ttl)
        {
            it = m_Turns.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

std::size_t TurnStreamHub::EventBytes(const Event& event)
{
    return event.session_id.size() + event.turn_id.size() + event.event.size()
        + event.data_json.size() + sizeof(std::uint64_t)
        + sizeof(double);
}

} // namespace klina::daemon
