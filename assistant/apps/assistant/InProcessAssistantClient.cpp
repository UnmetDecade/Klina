#include "apps/assistant/InProcessAssistantClient.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>
#include <vector>

#include "klina/common/Log.h"
#include "klina/common/Uuid.h"

namespace klina::app
{

namespace
{

const char* kFallbackSpeech = "抱歉，我没有听懂。";
constexpr auto kPollBudget = std::chrono::milliseconds(2);

bool IsTerminalEvent(client::ClientEventKind kind)
{
    return kind == client::ClientEventKind::TurnCompleted
        || kind == client::ClientEventKind::TurnFailed
        || kind == client::ClientEventKind::TurnCancelled;
}

bool IsBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

domain::EventId NewEventId()
{
    return domain::EventId(common::Uuid::Generate());
}

} // namespace

InProcessAssistantClient::InProcessAssistantClient(TurnService service)
    : m_Service(std::move(service))
{
}

void InProcessAssistantClient::EnqueueLocked(client::ClientEvent event)
{
    if (!m_SeenEventIds.insert(event.event_id).second)
    {
        return; // duplicate event_id is delivered at most once
    }
    m_Events.push_back(std::move(event));
}

void InProcessAssistantClient::EmitLocked(client::ClientEventKind kind,
                                          const client::TurnHandle& handle,
                                          const std::string& text)
{
    // A turn has exactly one terminal event and no business events afterwards.
    if (m_TerminalTasks.count(handle.task_id) != 0)
    {
        return;
    }
    if (IsTerminalEvent(kind))
    {
        m_TerminalTasks.insert(handle.task_id);
    }

    client::ClientEvent event;
    event.event_id = NewEventId();
    event.kind = kind;
    event.turn_id = handle.turn_id;
    event.task_id = handle.task_id;
    event.text = text;
    event.occurred_at = common::Now();
    EnqueueLocked(std::move(event));
}

common::Result<client::TurnHandle> InProcessAssistantClient::SubmitTurn(
    const client::SubmitTurnRequest& request)
{
    if (IsBlank(request.utterance))
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_LastError = client::ClientError{common::ErrorCode::InvalidArgument,
                                          "utterance must not be empty"};
        return common::Result<client::TurnHandle>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "utterance must not be empty"));
    }

    const client::TurnHandle handle{
        domain::TurnId(common::Uuid::Generate()),
        domain::TaskId(common::Uuid::Generate())};

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_LastError.reset();

        client::TaskSnapshot snapshot;
        snapshot.handle = handle;
        snapshot.phase = client::TaskPhase::Accepted;
        snapshot.updated_at = common::Now();
        m_Snapshots[handle.task_id] = snapshot;
        EmitLocked(client::ClientEventKind::TurnAccepted, handle, "");
    }

    domain::TaskContext context;
    context.session_id = request.session_id;
    context.task_id = handle.task_id;
    context.turn_id = handle.turn_id;
    context.correlation_id = request.correlation_id;

    skills::SkillResult result;
    std::string failure;
    try
    {
        result = m_Service.RunTurn(request.utterance, context);
    }
    catch (const std::exception& error)
    {
        failure = error.what();
    }
    catch (...)
    {
        failure = "unknown error while executing turn";
    }

    std::lock_guard<std::mutex> lock(m_Mutex);
    client::TaskSnapshot& snapshot = m_Snapshots[handle.task_id];

    // A concurrent CancelTask may already have produced the terminal state;
    // never overwrite it with a later completion.
    if (client::IsTerminal(snapshot.phase))
    {
        return common::Result<client::TurnHandle>::Ok(handle);
    }

    if (!failure.empty())
    {
        snapshot.phase = client::TaskPhase::Failed;
        snapshot.error = failure;
        snapshot.updated_at = common::Now();
        m_LastError = client::ClientError{common::ErrorCode::Internal, failure};
        EmitLocked(client::ClientEventKind::TurnFailed, handle, failure);
        return common::Result<client::TurnHandle>::Ok(handle);
    }

    const std::string speech =
        result.speech.empty() ? kFallbackSpeech : result.speech;
    snapshot.phase = client::TaskPhase::Running;
    snapshot.last_reply = speech;
    snapshot.updated_at = common::Now();
    EmitLocked(client::ClientEventKind::TurnReply, handle, speech);

    snapshot.phase = client::TaskPhase::Completed;
    snapshot.updated_at = common::Now();
    EmitLocked(client::ClientEventKind::TurnCompleted, handle, "");
    return common::Result<client::TurnHandle>::Ok(handle);
}

common::Result<void> InProcessAssistantClient::CancelTask(
    domain::TaskId task_id)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_Snapshots.find(task_id);
    if (it == m_Snapshots.end())
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::NotFound, "unknown task"));
    }

    // A terminal task has already emitted its terminal event; cancelling is a
    // no-op rather than a second terminal event.
    if (client::IsTerminal(it->second.phase))
    {
        return common::Result<void>::Ok();
    }

    it->second.phase = client::TaskPhase::Cancelled;
    it->second.updated_at = common::Now();
    EmitLocked(client::ClientEventKind::TurnCancelled, it->second.handle, "");
    return common::Result<void>::Ok();
}

void InProcessAssistantClient::PollEvents(const client::EventBatchSink& sink,
                                          std::size_t max_events) const
{
    if (!sink || max_events == 0)
    {
        return;
    }

    std::vector<client::ClientEvent> batch;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const std::size_t count = std::min(max_events, m_Events.size());
        batch.reserve(count);
        for (std::size_t index = 0; index < count; ++index)
        {
            batch.push_back(std::move(m_Events.front()));
            m_Events.pop_front();
        }
    }

    const auto start = std::chrono::steady_clock::now();
    std::size_t delivered = 0;
    for (; delivered < batch.size(); ++delivered)
    {
        try
        {
            sink(batch[delivered]);
        }
        catch (const std::exception& error)
        {
            LOG_WARN("Client event sink failed: " << error.what());
        }
        catch (...)
        {
            LOG_WARN("Client event sink failed with unknown exception");
        }

        if (std::chrono::steady_clock::now() - start >= kPollBudget)
        {
            ++delivered;
            break;
        }
    }

    if (delivered < batch.size())
    {
        // Budget exhausted: put the rest back in order for the next poll.
        std::lock_guard<std::mutex> lock(m_Mutex);
        for (std::size_t index = batch.size(); index > delivered; --index)
        {
            m_Events.push_front(std::move(batch[index - 1]));
        }
    }
}

std::optional<client::TaskSnapshot> InProcessAssistantClient::GetTaskSnapshot(
    domain::TaskId task_id) const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_Snapshots.find(task_id);
    if (it == m_Snapshots.end())
    {
        return std::nullopt;
    }
    return it->second;
}

client::ConnectionState InProcessAssistantClient::Connection() const
{
    return client::ConnectionState::Connected;
}

std::optional<client::ClientError> InProcessAssistantClient::LastError() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_LastError;
}

} // namespace klina::app
