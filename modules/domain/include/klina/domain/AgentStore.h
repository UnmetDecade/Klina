#pragma once

#include <cstddef>
#include <optional>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/AgentTask.h"

namespace klina::domain
{

// Durable task/event storage contract. Implementations must write the task
// row and its event in one transaction so a crash can never leave a state
// transition without its event or vice versa.
class IAgentStore
{
public:
    virtual ~IAgentStore() = default;

    virtual common::Result<void> CreateTask(const AgentTask& task,
                                            const TaskEvent& accepted) = 0;

    virtual common::Result<void> SaveTask(const AgentTask& task,
                                          const TaskEvent& event) = 0;

    // Appends one event without touching the task row. The caller owns the
    // task-internal sequence (AgentRuntime is the single allocator); the store
    // validates task existence, turn ownership, monotonic sequence and the
    // bounded object payload, then inserts under one transaction.
    virtual common::Result<void> AppendEvent(const TaskEvent& event) = 0;

    virtual std::optional<AgentTask> FindTask(const TaskId& task_id) const = 0;

    // Tasks that never reached a terminal state. Used at startup: they are
    // reported as RecoveryRequired, never retried automatically.
    virtual std::vector<AgentTask> ListUnfinished(
        std::size_t limit) const = 0;

    virtual std::vector<TaskEvent> ListEvents(const TaskId& task_id) const = 0;
};

} // namespace klina::domain
