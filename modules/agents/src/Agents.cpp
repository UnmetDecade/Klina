#include "klina/agents/Agents.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <string>
#include <utility>

namespace klina::agents
{

namespace
{

std::string ToLower(std::string text)
{
    for (char& c : text)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

bool Matches(const std::string& lowered_request, const std::string& intent)
{
    if (intent.empty())
    {
        return false;
    }
    return lowered_request.find(ToLower(intent)) != std::string::npos;
}

std::set<std::string> CatalogIds(
    const std::vector<domain::ToolDefinition>& tools)
{
    std::set<std::string> ids;
    for (const domain::ToolDefinition& tool : tools)
    {
        ids.insert(tool.tool_id);
    }
    return ids;
}

struct Candidate
{
    domain::AgentDescriptor descriptor;
    int keyword_matches = 0;
    int score = 0;
    bool eligible = true;
};

std::string Explain(const std::vector<Candidate>& candidates,
                    const std::string& selected)
{
    std::ostringstream out;
    out << "selected " << selected;
    for (const Candidate& candidate : candidates)
    {
        out << "; " << candidate.descriptor.agent_id << "=";
        if (!candidate.eligible)
        {
            out << "ineligible";
        }
        else
        {
            out << candidate.score << " (matches "
                << candidate.keyword_matches << ")";
        }
    }
    return out.str();
}

} // namespace

common::Result<void> AgentRegistry::Register(
    std::shared_ptr<domain::IAgent> agent)
{
    if (agent == nullptr)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "agent is null"));
    }
    const domain::AgentDescriptor descriptor = agent->Describe();
    if (descriptor.agent_id.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "agent has no id"));
    }
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_Agents.count(descriptor.agent_id) != 0)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Conflict,
            "agent id is already registered: " + descriptor.agent_id));
    }
    m_Agents.emplace(descriptor.agent_id, std::move(agent));
    return common::Result<void>::Ok();
}

std::shared_ptr<domain::IAgent> AgentRegistry::Find(
    const std::string& agent_id) const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_Agents.find(agent_id);
    return it == m_Agents.end() ? nullptr : it->second;
}

std::vector<domain::AgentDescriptor> AgentRegistry::Descriptors() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    std::vector<domain::AgentDescriptor> descriptors;
    descriptors.reserve(m_Agents.size());
    for (const auto& entry : m_Agents)
    {
        descriptors.push_back(entry.second->Describe());
    }
    return descriptors;
}

std::size_t AgentRegistry::Size() const
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Agents.size();
}

AgentScheduler::AgentScheduler(const AgentRegistry& registry)
    : m_Registry(registry)
{
}

common::Result<AgentSelection> AgentScheduler::Select(
    const domain::AgentTask& task,
    const std::vector<domain::ToolDefinition>& tools) const
{
    const std::set<std::string> catalog = CatalogIds(tools);
    const std::string request = ToLower(task.request_text);

    std::vector<Candidate> candidates;
    for (const domain::AgentDescriptor& descriptor : m_Registry.Descriptors())
    {
        Candidate candidate;
        candidate.descriptor = descriptor;
        if (!descriptor.enabled)
        {
            candidate.eligible = false;
            candidates.push_back(std::move(candidate));
            continue;
        }
        for (const std::string& tool_id : descriptor.tool_ids)
        {
            if (catalog.count(tool_id) == 0)
            {
                candidate.eligible = false;
                break;
            }
        }
        if (candidate.eligible)
        {
            for (const std::string& intent : descriptor.intents)
            {
                if (Matches(request, intent))
                {
                    ++candidate.keyword_matches;
                }
            }
            candidate.score =
                candidate.keyword_matches * 100 + descriptor.priority;
        }
        candidates.push_back(std::move(candidate));
    }

    const auto eligible = [](const Candidate& candidate) {
        return candidate.eligible;
    };
    if (std::none_of(candidates.begin(), candidates.end(), eligible))
    {
        return common::Result<AgentSelection>::Err(common::MakeError(
            common::ErrorCode::NotFound,
            "no registered agent can handle this request"));
    }

    // Best keyword match first.
    const Candidate* best = nullptr;
    for (const Candidate& candidate : candidates)
    {
        if (!candidate.eligible || candidate.keyword_matches == 0)
        {
            continue;
        }
        if (best == nullptr || candidate.score > best->score
            || (candidate.score == best->score
                && candidate.descriptor.agent_id < best->descriptor.agent_id))
        {
            best = &candidate;
        }
    }

    // Otherwise prefer a fallback agent (no intents) over an agent whose
    // intents did not match.
    if (best == nullptr)
    {
        for (const Candidate& candidate : candidates)
        {
            if (!candidate.eligible || !candidate.descriptor.intents.empty())
            {
                continue;
            }
            if (best == nullptr || candidate.score > best->score
                || (candidate.score == best->score
                    && candidate.descriptor.agent_id
                        < best->descriptor.agent_id))
            {
                best = &candidate;
            }
        }
    }

    // Last resort: a tool-compatible agent with unmatched intents, chosen by
    // priority so the system still answers instead of failing silently.
    if (best == nullptr)
    {
        for (const Candidate& candidate : candidates)
        {
            if (!candidate.eligible)
            {
                continue;
            }
            if (best == nullptr || candidate.score > best->score
                || (candidate.score == best->score
                    && candidate.descriptor.agent_id
                        < best->descriptor.agent_id))
            {
                best = &candidate;
            }
        }
    }

    AgentSelection selection;
    selection.agent_id = best->descriptor.agent_id;
    selection.score = best->score;
    selection.explanation = Explain(candidates, selection.agent_id);
    return common::Result<AgentSelection>::Ok(std::move(selection));
}

} // namespace klina::agents
