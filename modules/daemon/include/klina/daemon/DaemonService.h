#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "klina/agents/AgentRuntime.h"
#include "klina/client/IAssistantClient.h"
#include "klina/common/Result.h"
#include "klina/daemon/TurnStreamHub.h"
#include "klina/domain/AgentStore.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/Principal.h"

namespace klina::daemon
{

// Daemon service. It is the composition seam between the client
// contract, the agent runtime and the durable task store:
//
//   SubmitTurn -> AgentRuntime::Admit (durable admission)
//              -> bounded job queue -> worker pool -> AgentRuntime::Run
//              -> IAgentStore events -> protocol::ToClientEvents -> PollEvents
//
// It performs no network IO and does not execute tools itself. Tool execution
// stays behind domain::IToolInvoker, which in production is ToolExecutor.
//
// SubmitTurn returns after the task row and its Accepted event are committed
// and the job is queued; it never waits for the turn to finish. The accepted
// event and GetTaskSnapshot are therefore available before execution starts.
// Execution happens on worker threads started by Start(): the composition root
// calls RecoverUnfinished() first, then Start(), then exposes IPC. Events stay
// durable in the store; the in-memory client queue is only a bounded cache.
//
// worker_count == 0 is a temporary compatibility and rollback mode. It starts
// no workers and no queue; SubmitTurn admits and then runs the task inline, so
// the pre-ADR synchronous behaviour is preserved for A/B comparison.
class DaemonService final : public client::IAssistantClient
{
public:
    struct Dependencies
    {
        agents::AgentRuntime& runtime;
        domain::IAgentStore& store;
        domain::Principal principal;
        // Bounds the in-memory client queue. Events are durable in the store;
        // an overflow is reported through LastError. Terminal events are
        // preserved in preference to progress events.
        std::size_t max_queued_events = 4096;
        // Optional durable conversation hook. The daemon composition supplies
        // it; it must not throw and must not reach the network.
        std::function<void(const domain::AgentTask&)> turn_recorder;
        // Optional daemon -> executor per-task cancel (the bridge's
        // /v1/cancel). The composition root bounds it (3 s) and reads the
        // current assistant profile. Called only for a task a worker already
        // claimed; a built-in turn returns true without I/O. False means the
        // process could not be confirmed stopped; the local cancel still
        // proceeds and the task remains recoverable.
        std::function<bool(const domain::AgentTask&, const std::string&)>
            cancel_remote;

        // Number of execution workers. Default 1 keeps the historical serial
        // ordering. Values 1..8 are accepted; 0 selects the synchronous
        // compatibility mode and is never the default.
        std::size_t worker_count = 1;
        // Maximum number of admitted tasks waiting for a worker. Running
        // tasks do not count against this bound.
        std::size_t max_queued_turns = 64;
        // Upper bound on waiting for workers during Stop().
        std::chrono::milliseconds shutdown_grace{5000};
        // Optional ephemeral stream plane. When null (the default and the
        // rollback path) PollStreamEvents returns nothing and the turn uses
        // the buffered JSON contract.
        std::shared_ptr<TurnStreamHub> stream_hub;
        // Optional session-title write path. The composition root supplies
        // ConversationManager::RenameSession; an empty function makes
        // RenameSession return Unavailable.
        std::function<common::Result<void>(const domain::SessionId&,
                                           const std::string&)>
            session_renamer;
    };

    explicit DaemonService(Dependencies dependencies);
    ~DaemonService() override;

    DaemonService(const DaemonService&) = delete;
    DaemonService& operator=(const DaemonService&) = delete;

    // Starts the worker pool. Called after RecoverUnfinished() and before the
    // IPC servers start. Idempotent; worker_count == 0 makes this a no-op.
    common::Result<void> Start();

    // Stops accepting work, leaves queued jobs persisted as Queued, asks the
    // runtime to cancel active tasks, and joins the workers within the grace
    // period. Returns false when a worker is still running after the grace;
    // the composition root must then hard-exit instead of destroying objects
    // the worker still references. Callable more than once.
    bool Stop();
    bool Stop(std::chrono::milliseconds grace);

    common::Result<client::TurnHandle> SubmitTurn(
        const client::SubmitTurnRequest& request) override;

    common::Result<void> CancelTask(domain::TaskId task_id) override;

    // Renames one conversation session through the supplied session_renamer.
    // Fails closed when no renamer is configured.
    common::Result<void> RenameSession(const std::string& session_id,
                                       const std::string& title);

    void PollEvents(const client::EventBatchSink& sink,
                    std::size_t max_events) const override;

    // Drains ephemeral stream events for one turn (empty = any turn). This is
    // not durable and not part of IAssistantClient: only the IPC layer and
    // the desktop use it, and losing an event never changes a turn's outcome.
    void PollStreamEvents(const client::StreamEventSink& sink,
                          const std::string& turn_id,
                          std::size_t max_events) const override;

    std::optional<client::TaskSnapshot> GetTaskSnapshot(
        domain::TaskId task_id) const override;

    client::ConnectionState Connection() const override;

    std::optional<client::ClientError> LastError() const override;

    // Post-commit observer entry point. The runtime calls this outside its
    // locks after a SaveTask transaction; it drains that task's new durable
    // events into the client queue. Never throws.
    void OnTaskCommitted(const domain::TaskId& task_id) noexcept;

    // Startup reconciliation. Marks every unfinished durable task
    // RecoveryRequired and queues one failure event per task. Call once,
    // before Start() and before any SubmitTurn; a second call is a no-op and
    // SubmitTurn is refused until it has completed.
    std::vector<domain::AgentTask> RecoverUnfinished(
        std::vector<domain::AgentTask>* persistence_failures = nullptr);

private:
    struct Job
    {
        domain::TaskId task_id;
        domain::Principal principal;
    };

    // Copies durable events after the per-task cursor into the client queue.
    // A task whose terminal SaveTask failed still produces one terminal event,
    // so the client is never left waiting forever.
    void DrainTask(const domain::TaskId& task_id);
    // Locks m_Mutex and forwards to EnqueueLocked.
    void Enqueue(std::vector<client::ClientEvent> events);
    // Appends events to the bounded queue. The oldest non-terminal event is
    // evicted first; a terminal event is dropped only when nothing else is
    // left. m_Mutex must be held.
    void EnqueueLocked(std::vector<client::ClientEvent> events);
    void SetError(common::ErrorCode code, std::string message);

    // Runs one worker loop. Never lets an exception escape: a failed turn is
    // written as Failed and, if even that write fails, DrainTask synthesizes
    // the terminal event.
    void WorkerLoop();
    void RecordOnce(const domain::AgentTask& task);
    void ReleaseReservedSlot();
    bool IsKnownSubmission(const client::SubmitTurnRequest& request);
    common::Result<client::TurnHandle> AdmissionFailed(
        const agents::AdmitResult& admitted);
    void RequeueOrphan(const domain::TaskId& task_id);

    agents::AgentRuntime& m_Runtime;
    domain::IAgentStore& m_Store;
    domain::Principal m_Principal;
    std::size_t m_MaxQueuedEvents;
    std::function<void(const domain::AgentTask&)> m_TurnRecorder;
    std::function<bool(const domain::AgentTask&, const std::string&)>
        m_CancelRemote;
    std::size_t m_WorkerCount;
    std::size_t m_MaxQueuedTurns;
    std::chrono::milliseconds m_ShutdownGrace;
    std::shared_ptr<TurnStreamHub> m_StreamHub;
    std::function<common::Result<void>(const domain::SessionId&,
                                       const std::string&)>
        m_SessionRenamer;

    mutable std::mutex m_Mutex;
    mutable std::deque<client::ClientEvent> m_Events;
    std::map<domain::TaskId, std::uint64_t> m_Cursors;
    // Tasks for which a terminal event has already been delivered to the
    // client queue, whether mapped from the store or synthesized.
    std::set<domain::TaskId> m_TerminalEnqueued;
    // Tasks whose turn_recorder has already been called, best-effort.
    std::set<domain::TaskId> m_Recorded;
    std::optional<client::ClientError> m_LastError;

    // Admitted tasks waiting for a worker.
    std::deque<Job> m_Jobs;
    // Tasks claimed by a worker (including the short window before Run).
    std::set<domain::TaskId> m_Active;
    // Queue slots reserved between the capacity check and Admit.
    std::size_t m_ReservedSlots = 0;
    std::vector<std::thread> m_Workers;
    std::condition_variable m_WorkReady;

    bool m_Started = false;
    bool m_Stopping = false;
    bool m_RecoveryStarted = false;
    bool m_RecoveryDone = false;

    // Serializes event draining without holding m_Mutex across store IO.
    std::mutex m_DrainMutex;
    // Serializes the conversation recorder; ConversationManager's
    // check-then-append sequence is not atomic.
    std::mutex m_RecordMutex;
};

} // namespace klina::daemon
