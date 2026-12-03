#pragma once

#include <string>
#include <vector>

#include "klina/domain/Agent.h"

namespace klina::agents
{

// One deterministic automation: when the request contains `keyword`, plan the
// listed tool with fixed arguments. Rules are supplied by the composition
// root, never by model output or a remote agent.
struct AutomationRule
{
    std::string rule_id;
    std::string keyword;
    std::string tool_id;
    domain::ToolArguments arguments;
    bool enabled = true;
};

// Rule-based automation agent. It can only propose calls whose tool is in its
// own descriptor and in the executor catalog; the runtime and Policy still own
// execution.
class AutomationAgent final : public domain::IAgent
{
public:
    explicit AutomationAgent(std::vector<AutomationRule> rules);

    domain::AgentDescriptor Describe() const override;
    common::Result<domain::AgentPlan> Plan(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available_tools) override;
    std::string Compose(const domain::AgentTask& task,
                        const domain::AgentPlan& plan,
                        const std::vector<domain::ToolResult>& results) override;

private:
    std::vector<AutomationRule> m_Rules;
    domain::AgentDescriptor m_Descriptor;
};

struct SecurityPolicy
{
    // Requests that would change a lock, alarm or camera require explicit
    // user approval. The agent never plans these; it explains why.
    std::vector<std::string> approval_intents{"门锁", "开锁", "锁门", "门禁",
                                              "安防", "报警", "摄像头",
                                              "lock", "unlock", "alarm",
                                              "security"};
    std::vector<std::string> status_intents{"安防状态", "security status"};
};

// Security/automation guard. It has no tools and therefore no write path: it
// only produces a bounded reply. A future approval flow must return an
// explicit principal decision, not a model or remote-agent claim.
class SecurityAgent final : public domain::IAgent
{
public:
    explicit SecurityAgent(SecurityPolicy policy = {});

    domain::AgentDescriptor Describe() const override;
    common::Result<domain::AgentPlan> Plan(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available_tools) override;
    std::string Compose(const domain::AgentTask& task,
                        const domain::AgentPlan& plan,
                        const std::vector<domain::ToolResult>& results) override;

private:
    SecurityPolicy m_Policy;
    domain::AgentDescriptor m_Descriptor;
};

} // namespace klina::agents
