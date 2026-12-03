#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "klina/domain/Principal.h"
#include "klina/domain/Risk.h"
#include "klina/domain/ToolCall.h"
#include "klina/domain/ToolResult.h"

namespace klina::domain
{

struct ToolDefinition
{
    std::string tool_id;
    std::string schema_version = "v1";
    RiskLevel risk = RiskLevel::L1;
    bool retryable = false;
    std::vector<FailureClass> retryable_failures;
    std::chrono::milliseconds timeout{2000};
};

inline bool IsRetryableFailure(const ToolDefinition& definition,
                               FailureClass failure)
{
    if (!definition.retryable)
    {
        return false;
    }
    for (FailureClass allowed : definition.retryable_failures)
    {
        if (allowed == failure)
        {
            return true;
        }
    }
    return false;
}

// What a handler reports about the attempt. The executor owns entered_sending
// (only it can prove a send was linearized); the handler reports whether bytes
// may have reached the gateway and why a failure is provably unsent.
struct ToolExecution
{
    ToolResult result;
    FailureClass failure = FailureClass::None;
    bool bytes_written = false;
    // True only when the handler can prove the command never reached the
    // device. Missing proof is treated as "possibly sent".
    bool provably_unsent = false;
    std::string evidence_kind;
};

class IToolHandler
{
public:
    virtual ~IToolHandler() = default;

    // Returns a user-facing validation message, or nullopt when valid.
    virtual std::optional<std::string> Validate(const ToolCall& call) const = 0;

    virtual ToolExecution Execute(const ToolCall& call,
                                  const Principal& principal,
                                  const TaskContext& context) = 0;
};

class IToolCatalog
{
public:
    virtual ~IToolCatalog() = default;

    virtual std::optional<ToolDefinition> Find(
        const std::string& tool_id) const = 0;
};

struct RegisteredTool
{
    ToolDefinition definition;
    std::shared_ptr<IToolHandler> handler;
};

} // namespace klina::domain
