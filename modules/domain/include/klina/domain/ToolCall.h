#pragma once

#include <map>
#include <string>
#include <string_view>

#include "klina/domain/Principal.h"
#include "klina/domain/ids.h"

namespace klina::domain
{

// Arguments are a flat, schema-validated string map. A later protocol version
// can carry typed JSON without changing the executor contract.
using ToolArguments = std::map<std::string, std::string>;

struct ToolCall
{
    ToolCallId tool_call_id;
    IdempotencyKey idempotency_key;
    SubmissionId submission_id;
    TaskId task_id;
    TurnId turn_id;
    SessionId session_id;
    CorrelationId correlation_id;
    std::string tool_id;
    ToolArguments arguments;
};

// Canonical, order-independent representation of the arguments. Length
// prefixes make concatenation unambiguous. The representation never contains
// credentials: tool arguments are validated before reaching this point.
std::string NormalizeArguments(const ToolArguments& arguments);

// Fingerprint of everything that makes a logical command distinct. It is
// stored verbatim in the journal (not hashed), so two calls collide only when
// every field matches. Includes the schema version because a schema change
// can change the meaning of the same arguments.
std::string ComputeRequestFingerprint(const Principal& principal,
                                      const ToolCall& call,
                                      std::string_view schema_version);

} // namespace klina::domain
