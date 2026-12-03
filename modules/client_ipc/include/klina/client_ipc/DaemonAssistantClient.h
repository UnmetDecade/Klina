#pragma once

#include <chrono>
#include <cstddef>
#include <memory>

#include "klina/client/IAssistantClient.h"
#include "klina/common/Result.h"
#include "klina/ipc/RuntimePaths.h"

namespace klina::client_ipc
{

struct DaemonClientOptions
{
    ipc::RuntimePaths paths;
    std::chrono::milliseconds request_timeout{2000};
    std::chrono::milliseconds poll_interval{50};
    // Liveness check cadence while idle. A dead daemon is detected on the next
    // ping even if no event poll is due, which keeps reconnect prompt.
    std::chrono::milliseconds ping_interval{2000};
    std::chrono::milliseconds reconnect_delay{250};
    // Cadence for re-reading snapshots of submitted tasks that are still
    // locally non-terminal. The daemon event queue is shared by every front
    // end, so another client can consume this client's terminal event; the
    // snapshot poll is what still proves the turn finished. Zero disables the
    // periodic pass (reconnect resync stays enabled).
    std::chrono::milliseconds reconcile_interval{5000};
    std::size_t max_queued_events = 1024;
    // Cadence for the ephemeral stream poll. Zero (the default) disables it
    // and preserves the buffered-only path. The daemon must also have
    // KLINA_TURN_STREAM=1; otherwise this poll returns nothing.
    std::chrono::milliseconds stream_poll_interval{0};
    std::size_t max_queued_stream_events = 1024;
};

// Desktop-side IAssistantClient backed by the local daemon. SubmitTurn and
// CancelTask only enqueue work; a background thread performs IPC, so the UI
// thread never blocks on the daemon. PollEvents drains a local queue and does
// no I/O. On reconnect the client resynchronizes unfinished tasks from durable
// snapshots and drops nothing it already delivered.
class DaemonAssistantClient final : public client::IAssistantClient
{
public:
    explicit DaemonAssistantClient(DaemonClientOptions options);
    ~DaemonAssistantClient() override;

    DaemonAssistantClient(const DaemonAssistantClient&) = delete;
    DaemonAssistantClient& operator=(const DaemonAssistantClient&) = delete;

    common::Result<client::TurnHandle> SubmitTurn(
        const client::SubmitTurnRequest& request) override;
    common::Result<void> CancelTask(domain::TaskId task_id) override;
    void PollEvents(const client::EventBatchSink& sink,
                    std::size_t max_events = 64) const override;
    // Drains the ephemeral stream queue. An empty turn_id returns events for
    // every turn; the caller still filters by its active turn.
    void PollStreamEvents(const client::StreamEventSink& sink,
                          const std::string& turn_id,
                          std::size_t max_events = 64) const override;
    std::optional<client::TaskSnapshot> GetTaskSnapshot(
        domain::TaskId task_id) const override;
    client::ConnectionState Connection() const override;
    std::optional<client::ClientError> LastError() const override;

    // Waits until the background worker has authenticated once, or the timeout
    // expires. Intended for startup and diagnostics; never call from the UI
    // thread.
    bool WaitForConnection(std::chrono::milliseconds timeout) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace klina::client_ipc
