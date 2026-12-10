#pragma once

#include <set>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/ToolCall.h"
#include "klina/domain/Usage.h"
#include "klina/domain/ToolDefinition.h"
#include "klina/domain/ToolResult.h"

namespace klina::domain
{

struct AgentDescriptor
{
    std::string agent_id;
    std::string name;
    std::string description;
    // Keywords used by the deterministic scheduler. Matching is
    // case-insensitive substring matching, not NLU.
    std::vector<std::string> intents;
    // The tools this agent may plan with. Empty means "no tools": the agent
    // only produces a reply.
    std::set<std::string> tool_ids;
    // Higher wins when keyword scores tie. A conversation fallback should be
    // negative.
    int priority = 0;
    bool enabled = true;
};

struct PlannedToolCall
{
    std::string tool_id;
    ToolArguments arguments;
};

// Produced by an agent, never executed by it. The runtime assigns all IDs and
// submits each call through IToolInvoker, which is the only write path.
struct AgentPlan
{
    std::string agent_id;
    std::vector<PlannedToolCall> calls;
    // Reply when `calls` is empty, or a prefix used by Compose.
    std::string reply;
    std::string rationale;
    // Opaque, bounded JSON object proposed by the brain for the additive
    // `payload.presentation` key. Domain code never parses
    // it: the desktop validates it against the scene schema and falls back to
    // the local compiler on any failure.
    std::string presentation;
    // Opaque, bounded audit object from the agent's tools (live readings the
    // fixed scenes are drawn from). Never interpreted by the domain; it rides
    // next to presentation on the Completed payload.
    std::string audit;
    // Opaque, bounded display manifest published by the agent through the
    // display_publish tool. It names a backend and an artifact directory; the
    // desktop Display Host verifies every file before anything renders. The
    // domain never reads it and never treats it as an instruction.
    std::string display;
    // Lifecycle evidence the executor observed while working (tool calls,
    // its own child process). Drafts carry no sequence: AgentRuntime is the
    // single allocator and appends them through IAgentStore::AppendEvent.
    std::vector<TaskEventDraft> events;
    // Accumulated model usage for the planning that produced this plan. An
    // external agent that reports no usage leaves this Unknown rather than
    // claiming zero.
    TokenUsage usage;
};

// An agent turns a goal into an ordered plan. A planner backed by a language
// model implements the same contract; it still cannot execute tools.
class IAgent
{
public:
    virtual ~IAgent() = default;

    virtual AgentDescriptor Describe() const = 0;

    // `available_tools` is the executor's catalog as definitions only. An agent
    // must not propose a tool outside its descriptor.tool_ids or the catalog.
    virtual common::Result<AgentPlan> Plan(
        const AgentTask& task,
        const std::vector<ToolDefinition>& available_tools) = 0;

    // Builds the user-facing reply from the plan and the receipts. Must not
    // perform I/O or writes.
    virtual std::string Compose(const AgentTask& task, const AgentPlan& plan,
                                const std::vector<ToolResult>& results) = 0;
};

} // namespace klina::domain
