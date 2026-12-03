#include "klina/agents/Automation.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <utility>

namespace klina::agents
{

namespace
{

std::string ToLower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return text;
}

bool MatchesAny(const std::string& lower, const std::vector<std::string>& words)
{
    return std::any_of(words.begin(), words.end(),
                       [&lower](const std::string& word) {
                           return !word.empty()
                               && lower.find(ToLower(word)) != std::string::npos;
                       });
}

bool CatalogHas(const std::vector<domain::ToolDefinition>& tools,
                const std::string& tool_id)
{
    return std::any_of(
        tools.begin(), tools.end(),
        [&tool_id](const domain::ToolDefinition& definition) {
            return definition.tool_id == tool_id;
        });
}

} // namespace

AutomationAgent::AutomationAgent(std::vector<AutomationRule> rules)
    : m_Rules(std::move(rules))
{
    m_Descriptor.agent_id = "automation";
    m_Descriptor.name = "Automation";
    m_Descriptor.description =
        "Deterministic rules; every call still passes Policy.";
    m_Descriptor.priority = 15;
    std::set<std::string> tools;
    for (const AutomationRule& rule : m_Rules)
    {
        if (!rule.enabled || rule.keyword.empty() || rule.tool_id.empty())
        {
            continue;
        }
        m_Descriptor.intents.push_back(rule.keyword);
        tools.insert(rule.tool_id);
    }
    m_Descriptor.tool_ids = std::move(tools);
}

domain::AgentDescriptor AutomationAgent::Describe() const
{
    return m_Descriptor;
}

common::Result<domain::AgentPlan> AutomationAgent::Plan(
    const domain::AgentTask& task,
    const std::vector<domain::ToolDefinition>& available_tools)
{
    const std::string request = ToLower(task.request_text);
    for (const AutomationRule& rule : m_Rules)
    {
        if (!rule.enabled || rule.keyword.empty() || rule.tool_id.empty())
        {
            continue;
        }
        if (request.find(ToLower(rule.keyword)) == std::string::npos)
        {
            continue;
        }
        if (!CatalogHas(available_tools, rule.tool_id)
            || m_Descriptor.tool_ids.count(rule.tool_id) == 0)
        {
            return common::Result<domain::AgentPlan>::Err(common::MakeError(
                common::ErrorCode::PermissionDenied,
                "automation rule references a tool outside its grant"));
        }

        domain::AgentPlan plan;
        plan.agent_id = m_Descriptor.agent_id;
        plan.calls.push_back(domain::PlannedToolCall{rule.tool_id,
                                                     rule.arguments});
        plan.rationale = "automation rule: " + rule.rule_id;
        return common::Result<domain::AgentPlan>::Ok(std::move(plan));
    }

    domain::AgentPlan plan;
    plan.agent_id = m_Descriptor.agent_id;
    plan.reply = "没有匹配的自动化规则。";
    plan.rationale = "no rule matched";
    return common::Result<domain::AgentPlan>::Ok(std::move(plan));
}

std::string AutomationAgent::Compose(
    const domain::AgentTask&, const domain::AgentPlan& plan,
    const std::vector<domain::ToolResult>& results)
{
    if (!plan.reply.empty())
    {
        return plan.reply;
    }
    if (results.empty())
    {
        return "自动化没有执行任何操作。";
    }
    return results.back().status == domain::ToolStatus::Confirmed
        ? "自动化已执行。"
        : "自动化执行失败。";
}

SecurityAgent::SecurityAgent(SecurityPolicy policy)
    : m_Policy(std::move(policy))
{
    m_Descriptor.agent_id = "security";
    m_Descriptor.name = "Security";
    m_Descriptor.description =
        "Security guard: no tools, refuses lock/alarm changes without approval.";
    m_Descriptor.priority = 30;
    for (const std::string& intent : m_Policy.approval_intents)
    {
        m_Descriptor.intents.push_back(intent);
    }
    for (const std::string& intent : m_Policy.status_intents)
    {
        m_Descriptor.intents.push_back(intent);
    }
}

domain::AgentDescriptor SecurityAgent::Describe() const
{
    return m_Descriptor;
}

common::Result<domain::AgentPlan> SecurityAgent::Plan(
    const domain::AgentTask& task,
    const std::vector<domain::ToolDefinition>&)
{
    const std::string request = ToLower(task.request_text);
    domain::AgentPlan plan;
    plan.agent_id = m_Descriptor.agent_id;

    if (MatchesAny(request, m_Policy.approval_intents))
    {
        plan.reply =
            "门锁与安防操作需要你的明确确认，本次没有执行任何操作。";
        plan.rationale = "approval required; security agent has no tools";
        return common::Result<domain::AgentPlan>::Ok(std::move(plan));
    }
    if (MatchesAny(request, m_Policy.status_intents))
    {
        plan.reply = "安防状态：离线演示环境，未接入真实安防设备。";
        plan.rationale = "status report only";
        return common::Result<domain::AgentPlan>::Ok(std::move(plan));
    }

    plan.reply = "没有可执行的安防操作。";
    plan.rationale = "no security intent";
    return common::Result<domain::AgentPlan>::Ok(std::move(plan));
}

std::string SecurityAgent::Compose(
    const domain::AgentTask&, const domain::AgentPlan& plan,
    const std::vector<domain::ToolResult>&)
{
    return plan.reply;
}

} // namespace klina::agents
