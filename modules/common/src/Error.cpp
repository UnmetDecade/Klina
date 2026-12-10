#include "klina/common/Error.h"

namespace klina::common
{

const char* ErrorCodeName(ErrorCode code)
{
    switch (code)
    {
    case ErrorCode::Unknown:
        return "Unknown";
    case ErrorCode::InvalidArgument:
        return "InvalidArgument";
    case ErrorCode::NotFound:
        return "NotFound";
    case ErrorCode::Conflict:
        return "Conflict";
    case ErrorCode::Unavailable:
        return "Unavailable";
    case ErrorCode::Timeout:
        return "Timeout";
    case ErrorCode::PermissionDenied:
        return "PermissionDenied";
    case ErrorCode::Internal:
        return "Internal";
    case ErrorCode::PolicyDenied:
        return "PolicyDenied";
    case ErrorCode::EmergencyStop:
        return "EmergencyStop";
    case ErrorCode::PermissionRevoked:
        return "PermissionRevoked";
    case ErrorCode::SchemaViolation:
        return "SchemaViolation";
    case ErrorCode::IdempotencyConflict:
        return "IdempotencyConflict";
    case ErrorCode::SubmissionConflict:
        return "SubmissionConflict";
    case ErrorCode::UnknownTool:
        return "UnknownTool";
    case ErrorCode::RetryNotAllowed:
        return "RetryNotAllowed";
    case ErrorCode::RetryEvidenceMissing:
        return "RetryEvidenceMissing";
    case ErrorCode::RetryEvidenceContradictory:
        return "RetryEvidenceContradictory";
    case ErrorCode::RetryPolicyStale:
        return "RetryPolicyStale";
    case ErrorCode::RetryStateConflict:
        return "RetryStateConflict";
    case ErrorCode::RecoveryRequired:
        return "RecoveryRequired";
    case ErrorCode::AmbiguousCommandLookup:
        return "AmbiguousCommandLookup";
    case ErrorCode::WriteGateClosed:
        return "WriteGateClosed";
    case ErrorCode::ProtocolVersionMismatch:
        return "ProtocolVersionMismatch";
    case ErrorCode::Cancelled:
        return "Cancelled";
    }
    return "Unknown";
}

} // namespace klina::common
