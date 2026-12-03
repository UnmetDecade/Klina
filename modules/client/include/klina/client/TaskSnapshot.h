#pragma once

#include "klina/common/Time.h"
#include "klina/domain/ids.h"

#include <string>

namespace klina::client
{

enum class TaskPhase
{
    Accepted = 0,
    Running,
    Completed,
    Failed,
    Cancelled,
};

const char* TaskPhaseName(TaskPhase phase);
bool IsTerminal(TaskPhase phase);

struct TurnHandle
{
    domain::TurnId turn_id;
    domain::TaskId task_id;
};

struct TaskSnapshot
{
    TurnHandle handle;
    TaskPhase phase = TaskPhase::Accepted;
    std::string last_reply;
    std::string error;
    common::Timestamp updated_at{};
};

} // namespace klina::client
