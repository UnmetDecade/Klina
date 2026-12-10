#pragma once

#include <string>

#include "klina/domain/ids.h"

namespace klina::domain
{

// Failure taxonomy used by retry policy. TransportUnknown must never be
// retried automatically: the request may already have reached the device.
enum class FailureClass
{
    None = 0,
    SchemaInvalid,
    PolicyDenied,
    ConnectionFailed,
    SendBeforeWrite,
    TransportUnknown,
    DeviceRejected,
    Timeout,
    Canceled,
};

inline const char* FailureClassName(FailureClass failure)
{
    switch (failure)
    {
    case FailureClass::None:
        return "none";
    case FailureClass::SchemaInvalid:
        return "schema_invalid";
    case FailureClass::PolicyDenied:
        return "policy_denied";
    case FailureClass::ConnectionFailed:
        return "connection_failed";
    case FailureClass::SendBeforeWrite:
        return "send_before_write";
    case FailureClass::TransportUnknown:
        return "transport_unknown";
    case FailureClass::DeviceRejected:
        return "device_rejected";
    case FailureClass::Timeout:
        return "timeout";
    case FailureClass::Canceled:
        return "canceled";
    }
    return "unknown";
}

// Status of one logical command after an attempt. Prepared and Dispatched are
// non-terminal; the executor only exposes them for an existing command when a
// duplicate Submit arrives while work is still in flight.
enum class ToolStatus
{
    Prepared = 0,
    Dispatched,
    Confirmed,
    Failed,
    UnknownOutcome,
    RecoveryRequired,
};

inline const char* ToolStatusName(ToolStatus status)
{
    switch (status)
    {
    case ToolStatus::Prepared:
        return "prepared";
    case ToolStatus::Dispatched:
        return "dispatched";
    case ToolStatus::Confirmed:
        return "confirmed";
    case ToolStatus::Failed:
        return "failed";
    case ToolStatus::UnknownOutcome:
        return "unknown_outcome";
    case ToolStatus::RecoveryRequired:
        return "recovery_required";
    }
    return "unknown";
}

inline bool IsTerminalToolStatus(ToolStatus status)
{
    return status == ToolStatus::Confirmed || status == ToolStatus::Failed
        || status == ToolStatus::UnknownOutcome
        || status == ToolStatus::RecoveryRequired;
}

// Result returned by a tool handler. message is user-facing; detail stays in
// audit/trace output. verified is true only when the gateway confirmed state.
struct ToolResult
{
    ToolCallId tool_call_id;
    AttemptId attempt_id;
    ToolStatus status = ToolStatus::Failed;
    std::string message;
    std::string detail;
    bool verified = false;
};

// Synchronous receipt for Submit/RetryCommand. accepted means the command was
// admitted (including an idempotent replay of an existing command), not that
// the device already acted.
struct ToolCallReceipt
{
    SubmissionId submission_id;
    ToolCallId tool_call_id;
    IdempotencyKey idempotency_key;
    CommandRecordId command_record_id;
    ToolStatus status = ToolStatus::Prepared;
    bool accepted = false;
    std::string message;
    // Side channels for durability problems. The tool outcome in `status` is
    // never rewritten because an audit or journal write failed; callers can
    // distinguish "the device did X" from "we failed to record that we know".
    bool result_audit_persisted = true;
    std::string result_audit_error;
    bool dispatch_completed = true;
    std::string dispatch_error;
    bool journal_persisted = true;
    std::string journal_error;
};

} // namespace klina::domain
