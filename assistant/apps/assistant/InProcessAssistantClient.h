#pragma once

#include <deque>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "apps/assistant/TurnService.h"
#include "klina/client/IAssistantClient.h"

namespace klina::app
{

// Desktop-side client that runs turns inside the process. It is the first
// implementation of IAssistantClient and the compatibility path until the
// daemon/IPC client lands. Events are queued synchronously; PollEvents only
// drains local state and never blocks on execution.
class InProcessAssistantClient final : public client::IAssistantClient
{
public:
    explicit InProcessAssistantClient(TurnService service);
    ~InProcessAssistantClient() override = default;

    InProcessAssistantClient(const InProcessAssistantClient&) = delete;
    InProcessAssistantClient& operator=(const InProcessAssistantClient&) = delete;

    common::Result<client::TurnHandle> SubmitTurn(
        const client::SubmitTurnRequest& request) override;
    common::Result<void> CancelTask(domain::TaskId task_id) override;
    void PollEvents(const client::EventBatchSink& sink,
                    std::size_t max_events = 64) const override;
    std::optional<client::TaskSnapshot> GetTaskSnapshot(
        domain::TaskId task_id) const override;
    client::ConnectionState Connection() const override;
    std::optional<client::ClientError> LastError() const override;

private:
    void EnqueueLocked(client::ClientEvent event);
    void EmitLocked(client::ClientEventKind kind,
                    const client::TurnHandle& handle,
                    const std::string& text);

    TurnService m_Service;
    mutable std::mutex m_Mutex;
    mutable std::deque<client::ClientEvent> m_Events;
    std::unordered_map<domain::TaskId, client::TaskSnapshot> m_Snapshots;
    std::unordered_set<domain::EventId> m_SeenEventIds;
    std::unordered_set<domain::TaskId> m_TerminalTasks;
    std::optional<client::ClientError> m_LastError;
};

} // namespace klina::app
