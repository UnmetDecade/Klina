#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/Agent.h"
#include "klina/domain/AgentTask.h"
#include "klina/intelligence/LLM.h"

namespace klina::intelligence
{

// Owns prompt construction and catalog validation. It is deliberately separate
// from the provider so validation holds for any provider output.
class TaskPlanner
{
public:
    using ContextProvider = std::function<std::string(const domain::AgentTask&)>;

    explicit TaskPlanner(LLMGateway& gateway,
                         ContextProvider context = {},
                         std::size_t max_calls = 4);

    std::string BuildPrompt(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available) const;

    // Validates a proposal against the supplied catalog. Unknown tools,
    // duplicate calls beyond the budget and calls outside the catalog fail
    // closed before the runtime can submit anything.
    common::Result<domain::AgentPlan> Interpret(
        const PlanProposal& proposal,
        const std::vector<domain::ToolDefinition>& available) const;

    common::Result<domain::AgentPlan> Plan(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available);

private:
    LLMGateway& m_Gateway;
    ContextProvider m_Context;
    std::size_t m_MaxCalls;
};

// Adds a bounded retry for genuinely unavailable providers. It never retries a
// successful plan, and model output is untrusted on every attempt.
class ReasoningCoordinator
{
public:
    explicit ReasoningCoordinator(TaskPlanner& planner,
                                  std::size_t max_attempts = 1);

    common::Result<domain::AgentPlan> Plan(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available);

private:
    TaskPlanner& m_Planner;
    std::size_t m_MaxAttempts;
};

// IAgent adapter. The model only proposes; this class returns an AgentPlan and
// the AgentRuntime still submits every call through IToolInvoker.
class PlannerAgent final : public domain::IAgent
{
public:
    static domain::AgentDescriptor HomeDescriptor();

    PlannerAgent(ReasoningCoordinator& coordinator,
                 domain::AgentDescriptor descriptor,
                 std::shared_ptr<domain::IAgent> fallback = nullptr);

    domain::AgentDescriptor Describe() const override;
    common::Result<domain::AgentPlan> Plan(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available_tools) override;
    std::string Compose(const domain::AgentTask& task,
                        const domain::AgentPlan& plan,
                        const std::vector<domain::ToolResult>& results) override;

private:
    ReasoningCoordinator& m_Coordinator;
    domain::AgentDescriptor m_Descriptor;
    std::shared_ptr<domain::IAgent> m_Fallback;
};

} // namespace klina::intelligence
