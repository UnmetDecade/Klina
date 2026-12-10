#include "doctest.h"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <string>

#if !defined(_WIN32)
#include <sys/socket.h>
#include <unistd.h>

#include <thread>
#endif

#include "apps/assistant/perception/SocketWrite.h"
#include "apps/assistant/perception/VoiceEventQueue.h"
#include "apps/assistant/perception/WakeDetector.h"

using klina::app::AsrFallbackWakeDetector;
using klina::app::IsCriticalVoiceEvent;
using klina::app::QueuedVoiceEvent;
using klina::app::VoiceEventKind;
using klina::app::VoiceEventQueue;

namespace
{

QueuedVoiceEvent MakeEvent(VoiceEventKind kind, const std::string& text = "")
{
    QueuedVoiceEvent event;
    event.kind = kind;
    event.generation = 1;
    event.voice.text = text;
    return event;
}

std::size_t CountOf(const std::deque<QueuedVoiceEvent>& events,
                    VoiceEventKind kind)
{
    return static_cast<std::size_t>(std::count_if(
        events.begin(), events.end(),
        [kind](const QueuedVoiceEvent& event) { return event.kind == kind; }));
}

} // namespace

TEST_CASE("Critical voice events survive a full activity queue")
{
    VoiceEventQueue queue;
    for (std::size_t index = 0; index < VoiceEventQueue::kCapacity; ++index)
    {
        REQUIRE(queue.Push(MakeEvent(VoiceEventKind::Error)));
    }
    CHECK(queue.Size() == VoiceEventQueue::kCapacity);

    // High-frequency state is refused once the main capacity is full...
    CHECK_FALSE(queue.Push(MakeEvent(VoiceEventKind::SpeechActivity)));
    CHECK(queue.Dropped(VoiceEventKind::SpeechActivity) == 1);

    // ...while terminal events still use the reserved tail.
    CHECK(queue.Push(MakeEvent(VoiceEventKind::Utterance, "开灯")));
    CHECK(queue.Push(MakeEvent(VoiceEventKind::Error, "boom")));
    CHECK(queue.Push(MakeEvent(VoiceEventKind::Ready)));
    CHECK(queue.Push(MakeEvent(VoiceEventKind::Wake)));

    const std::deque<QueuedVoiceEvent> events = queue.Drain();
    CHECK(events.size() == VoiceEventQueue::kCapacity + 4);
    CHECK(CountOf(events, VoiceEventKind::Utterance) == 1);
    CHECK(CountOf(events, VoiceEventKind::Ready) == 1);
    CHECK(CountOf(events, VoiceEventKind::Wake) == 1);
    CHECK(queue.Size() == 0);
}

TEST_CASE("Speech activity coalesces and critical events evict it first")
{
    VoiceEventQueue queue;
    QueuedVoiceEvent speaking = MakeEvent(VoiceEventKind::SpeechActivity);
    speaking.speaking = true;
    CHECK(queue.Push(speaking));
    QueuedVoiceEvent stopped = MakeEvent(VoiceEventKind::SpeechActivity);
    stopped.speaking = false;
    CHECK(queue.Push(stopped));
    CHECK(queue.Size() == 1);
    CHECK(queue.Dropped(VoiceEventKind::SpeechActivity) == 0);

    // Fill the critical capacity around the single activity event.
    for (std::size_t index = 0;
         index < VoiceEventQueue::kCapacity
             + VoiceEventQueue::kCriticalReserve - 1;
         ++index)
    {
        REQUIRE(queue.Push(MakeEvent(VoiceEventKind::Error)));
    }
    CHECK(queue.Size()
          == VoiceEventQueue::kCapacity + VoiceEventQueue::kCriticalReserve);

    // The next terminal event evicts the mergeable activity slot, which is
    // counted as a speech-activity drop, not a lost final.
    CHECK(queue.Push(MakeEvent(VoiceEventKind::Utterance, "关灯")));
    CHECK(queue.Dropped(VoiceEventKind::SpeechActivity) == 1);
    CHECK(queue.Size()
          == VoiceEventQueue::kCapacity + VoiceEventQueue::kCriticalReserve);

    const std::deque<QueuedVoiceEvent> events = queue.Drain();
    CHECK(CountOf(events, VoiceEventKind::SpeechActivity) == 0);
    CHECK(CountOf(events, VoiceEventKind::Utterance) == 1);
}

TEST_CASE("The voice queue stays hard-capped")
{
    VoiceEventQueue queue;
    const std::size_t limit =
        VoiceEventQueue::kCapacity + VoiceEventQueue::kCriticalReserve;
    for (std::size_t index = 0; index < limit; ++index)
    {
        REQUIRE(queue.Push(MakeEvent(VoiceEventKind::Error)));
    }
    CHECK_FALSE(queue.Push(MakeEvent(VoiceEventKind::Utterance)));
    CHECK(queue.Size() == limit);
    CHECK(queue.Dropped(VoiceEventKind::Utterance) == 1);
    CHECK(queue.TotalDropped() == 1);
    CHECK(queue.DroppedSummary().find("Utterance=1") != std::string::npos);
    CHECK(IsCriticalVoiceEvent(VoiceEventKind::Utterance));
    CHECK_FALSE(IsCriticalVoiceEvent(VoiceEventKind::SpeechActivity));
}

TEST_CASE("The transcript wake detector keeps the strict 克琳娜 spelling")
{
    const AsrFallbackWakeDetector detector;

    CHECK(detector.Contains("克琳娜"));
    CHECK(detector.Contains("嘿克琳娜"));
    CHECK(detector.Contains("你好克琳娜"));
    // Wake phrase plus a command, or a command mentioning the name.
    CHECK(detector.Contains("克琳娜打开客厅灯"));
    CHECK(detector.Contains("请克琳娜帮忙开灯"));
    // A command without the wake phrase does not trigger.
    CHECK_FALSE(detector.Contains("开灯"));
    CHECK_FALSE(detector.Contains("打开客厅的灯"));
    CHECK_FALSE(detector.Contains(""));
    // Wrong homophones are not accepted as the name.
    CHECK_FALSE(detector.Contains("克林娜"));
    CHECK_FALSE(detector.Contains("克丽娜"));
    CHECK_FALSE(detector.Contains("hello"));

    CHECK(detector.IsWakeOnly("克琳娜"));
    CHECK(detector.IsWakeOnly("嘿克琳娜"));
    CHECK(detector.IsWakeOnly("你好克琳娜"));
    CHECK_FALSE(detector.IsWakeOnly("克琳娜打开灯"));
    CHECK_FALSE(detector.IsWakeOnly("开灯"));
    CHECK_FALSE(detector.IsWakeOnly(""));

    for (const std::string& variant : AsrFallbackWakeDetector::Vocabulary())
    {
        CHECK(detector.Contains(variant));
        CHECK(detector.IsWakeOnly(variant));
    }
}

#if !defined(_WIN32)
TEST_CASE("WriteAllFd completes partial writes and reports a closed peer")
{
    int fds[2] = {-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
#if defined(SO_NOSIGPIPE)
    int no_sigpipe = 1;
    REQUIRE(::setsockopt(fds[0], SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
                         sizeof(no_sigpipe)) == 0);
#endif

    // Larger than the socket buffer, so the loop must handle partial writes.
    const std::string payload(256 * 1024, 'x');
    std::string received(payload.size(), '\0');
    std::thread reader([&]() {
        std::size_t offset = 0;
        while (offset < received.size())
        {
            const ssize_t count =
                ::read(fds[1], received.data() + offset,
                       received.size() - offset);
            if (count <= 0)
            {
                break;
            }
            offset += static_cast<std::size_t>(count);
        }
    });
    CHECK(klina::app::WriteAllFd(fds[0], payload.data(), payload.size()));
    reader.join();
    CHECK(received == payload);

    int closed_peer[2] = {-1, -1};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, closed_peer) == 0);
#if defined(SO_NOSIGPIPE)
    REQUIRE(::setsockopt(closed_peer[0], SOL_SOCKET, SO_NOSIGPIPE,
                         &no_sigpipe, sizeof(no_sigpipe)) == 0);
#endif
    ::close(closed_peer[1]);
    CHECK_FALSE(klina::app::WriteAllFd(closed_peer[0], "x", 1));

    ::close(closed_peer[0]);
    ::close(fds[0]);
    ::close(fds[1]);
}
#endif

TEST_CASE("The wake detector can be swapped without touching command capture")
{
    class NeverWake final : public klina::app::WakeDetector
    {
    public:
        bool Contains(const std::string&) const override
        {
            return false;
        }
        bool IsWakeOnly(const std::string&) const override
        {
            return false;
        }
    };

    const NeverWake detector;
    CHECK_FALSE(detector.Contains("克琳娜"));
    CHECK_FALSE(detector.IsWakeOnly("克琳娜"));
}
