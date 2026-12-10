#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

#include "apps/assistant/perception/VoiceEvent.h"

namespace klina::app
{

// Delivery kinds between the helper reader thread and the UI pump. Wake,
// final utterance, error and ready are terminal state: losing one can strand
// the interaction. Speech activity is a high-frequency, mergeable signal.
enum class VoiceEventKind
{
    Wake,
    Utterance,
    Error,
    SpeechActivity,
    Ready,
};

const char* VoiceEventKindName(VoiceEventKind kind);
inline constexpr bool IsCriticalVoiceEvent(VoiceEventKind kind)
{
    return kind != VoiceEventKind::SpeechActivity;
}

struct QueuedVoiceEvent
{
    VoiceEventKind kind = VoiceEventKind::Error;
    bool speaking = false;
    // Connection generation that produced the event. Drain drops events from
    // a session that has already been replaced by Start().
    std::uint64_t generation = 0;
    VoiceEvent voice;
};

// Bounded, priority-aware delivery queue. Critical events may use a reserved
// tail of the capacity so a burst of speech-activity updates can never push
// out an ASR final. Speech activity coalesces in place: only the latest
// speaking state matters, so a chatty helper cannot exhaust the queue. The
// total depth stays hard-capped, so a stalled UI cannot grow memory.
class VoiceEventQueue
{
public:
    static constexpr std::size_t kCapacity = 128;
    static constexpr std::size_t kCriticalReserve = 32;

    VoiceEventQueue() = default;
    VoiceEventQueue(const VoiceEventQueue&) = delete;
    VoiceEventQueue& operator=(const VoiceEventQueue&) = delete;

    // Returns true when accepted, including when a consecutive
    // SpeechActivity event replaced the queued one.
    bool Push(QueuedVoiceEvent event);

    std::deque<QueuedVoiceEvent> Drain();
    void Clear();

    std::size_t Size() const;
    std::uint64_t Dropped(VoiceEventKind kind) const;
    std::uint64_t TotalDropped() const;
    // "Wake=0,Utterance=1,..." for diagnostics logs.
    std::string DroppedSummary() const;

private:
    static std::size_t Index(VoiceEventKind kind);

    mutable std::mutex m_Mutex;
    std::deque<QueuedVoiceEvent> m_Events;
    std::uint64_t m_Dropped[5]{};
};

} // namespace klina::app
