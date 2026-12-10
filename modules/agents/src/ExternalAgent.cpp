#include "klina/agents/ExternalAgent.h"

#include <algorithm>
#include <map>
#include <utility>

namespace klina::agents
{

namespace
{

using common::ErrorCode;
using common::MakeError;

const char* kFallbackReply = "外部 Agent 已完成任务。";

bool ContainsTool(const std::vector<domain::ToolDefinition>& tools,
                  const std::string& tool_id)
{
    return std::any_of(
        tools.begin(), tools.end(),
        [&tool_id](const domain::ToolDefinition& definition) {
            return definition.tool_id == tool_id;
        });
}

common::Result<void> ValidateProposal(const ExternalAgentProposal& proposal,
                                     const domain::AgentDescriptor& descriptor,
                                     const ExternalAgentLimits& limits,
                                     const std::vector<domain::ToolDefinition>&
                                         available)
{
    if (proposal.reply.size() > limits.max_reply_chars)
    {
        return common::Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument, "external agent reply is too large"));
    }
    if (proposal.rationale.size() > limits.max_rationale_chars)
    {
        return common::Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "external agent rationale is too large"));
    }
    if (proposal.calls.size() > limits.max_calls)
    {
        return common::Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "external agent proposed too many tool calls"));
    }

    std::map<std::string, std::size_t> per_tool;
    std::size_t total_arguments = 0;
    for (const domain::PlannedToolCall& call : proposal.calls)
    {
        if (call.tool_id.empty())
        {
            return common::Result<void>::Err(MakeError(
                ErrorCode::InvalidArgument,
                "external agent proposed an empty tool id"));
        }
        if (!ContainsTool(available, call.tool_id))
        {
            return common::Result<void>::Err(MakeError(
                ErrorCode::PermissionDenied,
                "external agent proposed a tool outside the catalog"));
        }
        if (!descriptor.tool_ids.empty()
            && descriptor.tool_ids.count(call.tool_id) == 0)
        {
            return common::Result<void>::Err(MakeError(
                ErrorCode::PermissionDenied,
                "external agent proposed a tool it does not own"));
        }
        const std::size_t used = ++per_tool[call.tool_id];
        if (used > limits.max_calls_per_tool)
        {
            return common::Result<void>::Err(MakeError(
                ErrorCode::InvalidArgument,
                "external agent proposed the same tool too many times"));
        }
        for (const auto& argument : call.arguments)
        {
            if (argument.first.empty())
            {
                return common::Result<void>::Err(MakeError(
                    ErrorCode::InvalidArgument,
                    "external agent proposed an empty argument name"));
            }
            if (argument.first.size() > limits.max_argument_chars
                || argument.second.size() > limits.max_argument_chars)
            {
                return common::Result<void>::Err(MakeError(
                    ErrorCode::InvalidArgument,
                    "external agent argument is too large"));
            }
            total_arguments += argument.first.size() + argument.second.size();
        }
    }
    if (total_arguments > limits.max_total_argument_chars)
    {
        return common::Result<void>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "external agent arguments exceed the turn budget"));
    }
    return common::Result<void>::Ok();
}

} // namespace

ExternalAgentAdapter::ExternalAgentAdapter(
    IExternalAgentBackend& backend, domain::AgentDescriptor descriptor,
    ExternalAgentLimits limits, ContextProvider context,
    ExternalAgentStreamProvider stream)
    : m_Backend(backend)
    , m_Descriptor(std::move(descriptor))
    , m_Limits(limits)
    , m_Context(std::move(context))
    , m_Stream(std::move(stream))
{
}

domain::AgentDescriptor ExternalAgentAdapter::Describe() const
{
    return m_Descriptor;
}

common::Result<domain::AgentPlan> ExternalAgentAdapter::Plan(
    const domain::AgentTask& task,
    const std::vector<domain::ToolDefinition>& available_tools)
{
    ExternalAgentRequest request;
    request.request_text = task.request_text;
    request.tools = available_tools;
    request.session_id = task.session_id.Value().ToString();
    request.turn_id = task.turn_id.Value().ToString();
    request.task_id = task.task_id.Value().ToString();
    if (m_Context)
    {
        request.context = m_Context(task);
    }
    if (m_Stream)
    {
        request.on_stream = m_Stream(request.session_id, request.turn_id);
    }

    const common::Result<ExternalAgentProposal> proposed =
        m_Backend.Propose(request);
    if (!proposed.ok())
    {
        return common::Result<domain::AgentPlan>::Err(proposed.GetError());
    }
    const common::Result<void> valid = ValidateProposal(
        proposed.Value(), m_Descriptor, m_Limits, available_tools);
    if (!valid.ok())
    {
        return common::Result<domain::AgentPlan>::Err(valid.GetError());
    }

    domain::AgentPlan plan;
    plan.agent_id = m_Descriptor.agent_id;
    plan.reply = proposed.Value().reply;
    plan.calls = proposed.Value().calls;
    plan.rationale = proposed.Value().rationale.empty()
        ? "external agent proposal"
        : proposed.Value().rationale;
    // Defense in depth: the backend already dropped a malformed object, but a
    // custom backend may still hand us an oversized string. It is optional, so
    // drop it rather than failing an otherwise valid plan.
    if (proposed.Value().presentation.size()
        <= m_Limits.max_presentation_chars)
    {
        plan.presentation = proposed.Value().presentation;
    }
    if (proposed.Value().audit.size() <= m_Limits.max_audit_chars)
    {
        plan.audit = proposed.Value().audit;
    }
    if (proposed.Value().display.size() <= m_Limits.max_display_chars)
    {
        plan.display = proposed.Value().display;
    }
    // Lifecycle evidence is optional. The backend already filtered malformed
    // entries; the adapter repeats the bounds because another backend may not.
    for (const domain::TaskEventDraft& draft : proposed.Value().events)
    {
        if (plan.events.size() >= 256)
        {
            break;
        }
        if (draft.payload_json.size() > 8u * 1024u)
        {
            continue;
        }
        plan.events.push_back(draft);
    }
    return common::Result<domain::AgentPlan>::Ok(std::move(plan));
}

std::string ExternalAgentAdapter::Compose(
    const domain::AgentTask&, const domain::AgentPlan& plan,
    const std::vector<domain::ToolResult>&)
{
    // Only validated, bounded plan text reaches the user. Results are rendered
    // by the runtime; the external agent does not get a second chance to speak.
    return plan.reply.empty() ? kFallbackReply : plan.reply;
}

} // namespace klina::agents
