#pragma once

#include <memory>
#include <string>

#include "apps/assistant/skills/SkillRouter.h"
#include "klina/domain/Principal.h"
#include "klina/domain/ToolInvoker.h"

namespace klina::app
{

// Headless turn execution: utterance in, routed intent + reply out. It owns
// the skill router so both the legacy state machine and the in-process client
// execute the same pipeline.
//
// With a tool runtime, skill-proposed tool calls are submitted through
// IToolInvoker with the turn's Principal and TaskContext. Skills never execute
// tools themselves.
class TurnService
{
public:
    explicit TurnService(skills::SkillRouter router);

    TurnService(skills::SkillRouter router,
                std::shared_ptr<domain::IToolInvoker> tools,
                domain::Principal principal);

    TurnService(TurnService&&) noexcept = default;
    TurnService& operator=(TurnService&&) noexcept = default;
    TurnService(const TurnService&) = delete;
    TurnService& operator=(const TurnService&) = delete;

    // Legacy path used by the old state machine. It never executes proposed
    // tool calls because there is no TaskContext to attribute them to.
    skills::SkillResult RunTurn(const std::string& utterance);

    // Executes proposed tool calls under the supplied task identity.
    skills::SkillResult RunTurn(const std::string& utterance,
                                const domain::TaskContext& context);

    bool HasToolRuntime() const { return m_Tools != nullptr; }

private:
    skills::SkillResult ExecuteToolCalls(
        skills::SkillResult result, const domain::TaskContext& context);

    skills::SkillRouter m_Router;
    std::shared_ptr<domain::IToolInvoker> m_Tools;
    domain::Principal m_Principal;
};

} // namespace klina::app
