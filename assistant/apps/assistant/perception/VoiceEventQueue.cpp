#include "apps/assistant/perception/VoiceEventQueue.h"

#include <algorithm>
#include <utility>

namespace klina::app
{

const char* VoiceEventKindName(VoiceEventKind kind)
{
    switch (kind)
    {
    case VoiceEventKind::Wake:
        return "Wake";
    case VoiceEventKind::Utterance:
        return "Utterance";
    case VoiceEventKind::Error:
        return "Error";
    case VoiceEventKind::SpeechActivity:
        return "SpeechActivity";
    case VoiceEventKind::Ready:
        return "Ready";
    }
    return "Unknown";
}

std::size_t VoiceEventQueue::Index(VoiceEventKind kind)
{
    return static_cast<std::size_t>(kind);
}

bool VoiceEventQueue::Push(QueuedVoiceEvent event)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    std::uint64_t& dropped = m_Dropped[Index(event.kind)];

    if (event.kind == VoiceEventKind::SpeechActivity)
    {
        // Consecutive activity updates collapse into one slot: the consumer
        // only needs the latest speaking state.
        if (!m_Events.empty()
            && m_Events.back().kind == VoiceEventKind::SpeechActivity)
        {
            m_Events.back() = std::move(event);
            return true;
        }
        if (m_Events.size() >= kCapacity)
        {
            ++dropped;
            return false;
        }
        m_Events.push_back(std::move(event));
        return true;
    }

    // Critical events may use the reserved tail. If that is exhausted, evict
    // the oldest mergeable activity event rather than refuse the final.
    if (m_Events.size() >= kCapacity + kCriticalReserve)
    {
        const auto victim = std::find_if(
            m_Events.begin(), m_Events.end(), [](const QueuedVoiceEvent& queued) {
                return queued.kind == VoiceEventKind::SpeechActivity;
            });
        if (victim == m_Events.end())
        {
            ++dropped;
            return false;
        }
        ++m_Dropped[Index(VoiceEventKind::SpeechActivity)];
        m_Events.erase(victim);
    }
    m_Events.push_back(std::move(event));
    return true;
}

std::deque<QueuedVoiceEvent> VoiceEventQueue::Drain()
{
    std::deque<QueuedVoiceEvent> events;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        events.swap(m_Events);
    }
    return events;
}

void VoiceEventQueue::Clear()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Events.clear();
}

std::size_t VoiceEventQueue::Size() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Events.size();
}

std::uint64_t VoiceEventQueue::Dropped(VoiceEventKind kind) const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Dropped[Index(kind)];
}

std::uint64_t VoiceEventQueue::TotalDropped() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    std::uint64_t total = 0;
    for (const std::uint64_t count : m_Dropped)
    {
        total += count;
    }
    return total;
}

std::string VoiceEventQueue::DroppedSummary() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return std::string("Wake=") + std::to_string(m_Dropped[0])
        + ",Utterance=" + std::to_string(m_Dropped[1])
        + ",Error=" + std::to_string(m_Dropped[2])
        + ",SpeechActivity=" + std::to_string(m_Dropped[3])
        + ",Ready=" + std::to_string(m_Dropped[4]);
}

} // namespace klina::app
