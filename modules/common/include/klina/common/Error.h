#pragma once

#include <string>
#include <utility>

namespace klina::common
{

enum class ErrorCode
{
    Unknown = 0,
    InvalidArgument,
    NotFound,
    Conflict,
    Unavailable,
    Timeout,
    PermissionDenied,
    Internal,
    // Domain/tool-specific codes. They remain plain error values so callers
    // can switch without depending on a particular tool implementation.
    PolicyDenied,
    EmergencyStop,
    PermissionRevoked,
    SchemaViolation,
    IdempotencyConflict,
    SubmissionConflict,
    UnknownTool,
    RetryNotAllowed,
    RetryEvidenceMissing,
    RetryEvidenceContradictory,
    RetryPolicyStale,
    RetryStateConflict,
    RecoveryRequired,
    AmbiguousCommandLookup,
    // The real-device write gate is closed: readiness, backend, credential or
    // recovery prerequisites are not satisfied. Fail closed; never retry.
    WriteGateClosed,
    // The peer speaks a different local IPC protocol version.
    ProtocolVersionMismatch,
    // Cooperative cancellation stopped the operation before any side effect
    // could be sent. A command that may already have been sent never uses
    // this code; it stays UnknownOutcome instead.
    Cancelled,
};

struct Error
{
    ErrorCode code = ErrorCode::Unknown;
    std::string message;

    Error() = default;
    Error(ErrorCode error_code, std::string error_message)
        : code(error_code), message(std::move(error_message))
    {
    }
};

inline Error MakeError(ErrorCode code, std::string message)
{
    return Error{code, std::move(message)};
}

const char* ErrorCodeName(ErrorCode code);

} // namespace klina::common
