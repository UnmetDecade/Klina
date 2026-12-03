#pragma once

#include "klina/common/Time.h"
#include "klina/domain/ids.h"

namespace klina::domain
{

// Minimal event shape. Event types add their own payload next to it;
// the bus only relies on the id and timestamp.
struct EventBase
{
    EventId id;
    common::Timestamp occurred_at{};
    CorrelationId correlation_id;
};

// Task lifecycle event used by the runtime.
struct TaskLifecycleEvent : EventBase
{
    TaskId task_id;
};

} // namespace klina::domain
