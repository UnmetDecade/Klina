#pragma once

#include <string>

#include "klina/common/Result.h"
#include "klina/domain/Principal.h"
#include "klina/domain/ToolCall.h"
#include "klina/domain/ToolDefinition.h"
#include "klina/domain/ToolResult.h"

namespace klina::domain
{

enum class RetryReason
{
    UserRequest = 0,
    UpperLayerPolicy,
};

inline const char* RetryReasonName(RetryReason reason)
{
    return reason == RetryReason::UserRequest ? "user_request"
                                              : "upper_layer_policy";
}

struct ToolSubmitRequest
{
    Principal principal;
    TaskContext context;
    ToolCall call;
};

// retry_request_id makes a retry request itself idempotent. The claimed
// failure class and policy version are diagnostics only; the journal's
// evidence decides whether a retry is allowed.
struct RetryCommandRequest
{
    RetryRequestId retry_request_id;
    Principal principal;
    TaskContext context;
    CommandRecordId command_record_id;
    AttemptNo expected_attempt_no = 0;
    FailureClass claimed_failure_class = FailureClass::None;
    RetryReason requested_by = RetryReason::UserRequest;
    RetryPolicyVersion claimed_policy_version = 0;
};

class IToolInvoker
{
public:
    virtual ~IToolInvoker() = default;

    virtual common::Result<ToolCallReceipt> Submit(
        const ToolSubmitRequest& request) = 0;

    // Explicit retry of a failed, provably-unsent command. Never a generic
    // "try again" switch for unknown outcomes.
    virtual common::Result<ToolCallReceipt> RetryCommand(
        const RetryCommandRequest& request) = 0;
};

} // namespace klina::domain
