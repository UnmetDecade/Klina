#pragma once

#include <cstdint>
#include <string>

#include "klina/domain/ids.h"

namespace klina::domain
{

// Authenticated actor for a request. permission_version is snapshot at
// submission time; a later revocation bumps the registry version and makes
// every permit acquired with the old snapshot fail closed.
struct Principal
{
    PrincipalId id;
    std::string display_name;
    std::uint64_t permission_version = 1;

    bool IsValid() const { return !id.IsNil(); }
};

// Identity of the turn and task that caused a tool call. It travels with the
// call so an agent cannot silently substitute another task.
struct TaskContext
{
    SessionId session_id;
    TaskId task_id;
    TurnId turn_id;
    CorrelationId correlation_id;
};

} // namespace klina::domain
