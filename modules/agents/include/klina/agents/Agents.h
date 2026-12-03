#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/Agent.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/ToolDefinition.h"

namespace klina::agents
{

class AgentRegistry
{
public:
    common::Result<void> Register(std::shared_ptr<domain::IAgent> agent);

    std::shared_ptr<domain::IAgent> Find(const std::string& agent_id) const;

    std::vector<domain::AgentDescriptor> Descriptors() const;

    std::size_t Size() const;

private:
    mutable std::mutex m_Mutex;
    std::map<std::string, std::shared_ptr<domain::IAgent>> m_Agents;
};

struct AgentSelection
{
    std::string agent_id;
    // Diagnostics only. Higher is more specific.
    int score = 0;
    // Human-readable explanation of the hard filters and scores. Persisted on
    // the task so a selection can be audited.
    std::string explanation;
};

// Deterministic, explainable selection. There is no model call and no
// randomness: the same request, catalog and registry always select the same
// agent.
//
// Hard filters:
//   * the agent is enabled;
//   * every tool the agent declared exists in the supplied catalog.
// Ranking:
//   * agents that match one or more intent keywords are preferred;
//   * otherwise agents with no intents (conversation fallbacks) are used;
//   * priority breaks ties, then agent_id for a stable order.
class AgentScheduler
{
public:
    explicit AgentScheduler(const AgentRegistry& registry);

    common::Result<AgentSelection> Select(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& tools) const;

private:
    const AgentRegistry& m_Registry;
};

} // namespace klina::agents
