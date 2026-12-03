#include "doctest.h"

#include <atomic>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "apps/assistant/InteractionSession.h"
#include "klina/common/Uuid.h"

namespace
{

using klina::app::AssistantPresentationState;
using klina::app::InteractionSession;

class FakeClient final : public klina::client::IAssistantClient
{
public:
    klina::common::Result<klina::client::TurnHandle> SubmitTurn(
        const klina::client::SubmitTurnRequest& request) override
    {
        ++submitted;
        utterances.push_back(request.utterance);
        klina::client::TurnHandle handle;
        handle.turn_id = klina::domain::TurnId(
            klina::common::Uuid::Generate());
        handle.task_id = klina::domain::TaskId(
            klina::common::Uuid::Generate());
        last_handle = handle;
        return klina::common::Result<klina::client::TurnHandle>::Ok(handle);
    }

    klina::common::Result<void> CancelTask(
        klina::domain::TaskId task_id) override
    {
        ++cancelled;
        cancelled_task = task_id;
        return klina::common::Result<void>::Ok();
    }

    void PollEvents(const klina::client::EventBatchSink& sink,
                    std::size_t max_events) const override
    {
        std::size_t count = 0;
        while (!events.empty() && count < max_events)
        {
            sink(events.front());
            events.pop_front();
            ++count;
        }
    }

    std::optional<klina::client::TaskSnapshot> GetTaskSnapshot(
        klina::domain::TaskId) const override
    {
        return std::nullopt;
    }

    klina::client::ConnectionState Connection() const override
    {
        return klina::client::ConnectionState::Connected;
    }

    std::optional<klina::client::ClientError> LastError() const override
    {
        return std::nullopt;
    }

    void Push(klina::client::ClientEvent event)
    {
        event.occurred_at = klina::common::Now();
        events.push_back(std::move(event));
    }

    mutable std::deque<klina::client::ClientEvent> events;
    klina::client::TurnHandle last_handle;
    std::vector<std::string> utterances;
    int submitted = 0;
    int cancelled = 0;
    klina::domain::TaskId cancelled_task;
};

class FakeSynthesizer final : public klina::voice::ISpeechSynthesizer
{
public:
    bool Synthesize(const std::string&, const std::string&) override
    {
        return true;
    }
};

class FakePlayer final : public klina::voice::IAudioPlayer
{
public:
    bool Play(const std::string&) override
    {
        playing = true;
        return true;
    }
    void Stop() override { playing = false; }
    bool IsPlaying() const override { return playing; }
    float Level() const override { return playing ? 0.5f : 0.0f; }
    float Progress() const override { return 0.5f; }
    float Duration() const override { return 1.0f; }

    bool playing = false;
};

std::unique_ptr<InteractionSession> MakeSession(FakeClient& client)
{
    return std::make_unique<InteractionSession>(
        client, std::make_unique<FakeSynthesizer>(),
        std::make_unique<FakePlayer>());
}

klina::client::ClientEvent Event(klina::client::ClientEventKind kind,
                                 const klina::client::TurnHandle& handle,
                                 std::string text)
{
    klina::client::ClientEvent event;
    event.kind = kind;
    event.turn_id = handle.turn_id;
    event.task_id = handle.task_id;
    event.text = std::move(text);
    event.occurred_at = klina::common::Now();
    return event;
}

} // namespace

TEST_CASE("A wake during thinking interrupts the task and starts listening")
{
    FakeClient client;
    std::unique_ptr<InteractionSession> session = MakeSession(client);

    session->Wake("utterance-1", "asr_fallback");
    session->SubmitFinal("查阅一下今天的天气", "utterance-1");
    REQUIRE(client.submitted == 1);
    const klina::client::TurnHandle first = client.last_handle;

    // A duplicate final from the same utterance cannot create a second task.
    session->SubmitFinal("查阅一下今天的天气", "utterance-1");
    CHECK(client.submitted == 1);

    client.Push(Event(klina::client::ClientEventKind::TurnAccepted, first,
                      "accepted"));
    session->Update(0.01f);
    REQUIRE(session->Presentation().phase
            == AssistantPresentationState::Phase::Thinking);

    // Barge-in: the wake cancels the running task, drops its audio/synthesis
    // and opens a fresh listening session with the new utterance id.
    session->Wake("utterance-2", "asr_fallback");
    CHECK(client.cancelled == 1);
    CHECK(client.cancelled_task == first.task_id);
    CHECK(session->Presentation().phase
          == AssistantPresentationState::Phase::Listening);
    CHECK(session->Presentation().utterance_id == "utterance-2");

    session->SubmitFinal("那明天呢", "utterance-2");
    CHECK(client.submitted == 2);
    CHECK(client.utterances.back() == "那明天呢");
}

TEST_CASE("Late finals from an older utterance are rejected")
{
    FakeClient client;
    std::unique_ptr<InteractionSession> session = MakeSession(client);

    session->Wake("utterance-1", "asr_fallback");
    session->SubmitFinal("迟到的旧命令", "utterance-0");
    CHECK(client.submitted == 0);

    session->SubmitFinal("正常命令", "utterance-1");
    CHECK(client.submitted == 1);
}

TEST_CASE("A voice failure returns to idle and the keyboard still works")
{
    FakeClient client;
    std::unique_ptr<InteractionSession> session = MakeSession(client);

    session->Wake("utterance-1", "asr_fallback");
    session->VoiceError("ASR_RECOGNITION_ERROR", "recognizer unavailable");
    CHECK(session->Presentation().phase
          == AssistantPresentationState::Phase::Idle);

    session->Wake();
    REQUIRE(session->Presentation().phase
            == AssistantPresentationState::Phase::Listening);
    session->SubmitFinal("用键盘提交的问题", "");
    CHECK(client.submitted == 1);
    CHECK(client.utterances.back() == "用键盘提交的问题");
}
