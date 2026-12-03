#pragma once

#include "klina/client/ClientEvents.h"
#include "klina/client/ConnectionState.h"
#include "klina/client/TaskSnapshot.h"
#include "klina/common/Error.h"
#include "klina/common/Result.h"
#include "klina/domain/ids.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

namespace klina::client
{

struct SubmitTurnRequest
{
    domain::SessionId session_id;
    std::string utterance;
    domain::CorrelationId correlation_id;
    // Optional caller-preallocated ids. A transport that answers asynchronously
    // uses them so the caller can cancel/query before the first response. If
    // one is set, both must be set.
    std::optional<domain::TurnId> turn_id;
    std::optional<domain::TaskId> task_id;
};

struct ClientError
{
    common::ErrorCode code = common::ErrorCode::Unknown;
    std::string message;
};

// Non-blocking consumer for PollEvents. Implementations must bound both the
// number of events and the time spent per call.
using EventBatchSink = std::function<void(const ClientEvent&)>;

// Non-blocking consumer for the ephemeral stream plane. It is intentionally
// separate from EventBatchSink: stream events never become durable and a
// consumer must be able to ignore them without affecting turn completion.
using StreamEventSink = std::function<void(const ClientStreamEvent&)>;

class IAssistantClient
{
public:
    virtual ~IAssistantClient() = default;

    // Returns a TurnHandle for a durably admitted turn. The handle does not
    // mean the turn finished: an implementation may execute asynchronously.
    // Both ids are known before returning, and GetTaskSnapshot(handle.task_id)
    // is immediately available, so the caller can poll or cancel right away.
    // Queue saturation is reported as Unavailable; reusing a task id for
    // different content is Conflict. InProcessAssistantClient remains
    // synchronous and satisfies the same contract.
    virtual common::Result<TurnHandle> SubmitTurn(const SubmitTurnRequest& request) = 0;

    // Ok means cancellation is registered, not that the task is terminal. For
    // running work the terminal state arrives through events or the snapshot.
    virtual common::Result<void> CancelTask(domain::TaskId task_id) = 0;

    // Drains at most max_events local events. Never performs network or file IO.
    // Events come from a bounded in-process queue shared by all consumers, so a
    // batch without a terminal event does not mean the task never terminates:
    // callers must combine polling with GetTaskSnapshot to observe the outcome.
    virtual void PollEvents(const EventBatchSink& sink,
                            std::size_t max_events = 64) const = 0;

    // Drains ephemeral progress. The default is intentionally empty so every
    // existing client (including the in-process demo) keeps
    // compiling and behaving exactly as before. Stream events never carry
    // authority and are never required for a turn to finish.
    virtual void PollStreamEvents(const StreamEventSink& sink,
                                  const std::string& turn_id,
                                  std::size_t max_events = 64) const
    {
        (void)sink;
        (void)turn_id;
        (void)max_events;
    }

    virtual std::optional<TaskSnapshot> GetTaskSnapshot(domain::TaskId task_id) const = 0;

    virtual ConnectionState Connection() const = 0;

    virtual std::optional<ClientError> LastError() const = 0;
};

} // namespace klina::client
