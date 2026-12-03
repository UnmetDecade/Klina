#include "klina/intelligence/AssistantEngine.h"

#include <cstddef>
#include <string>
#include <utility>

namespace klina::intelligence
{

namespace
{

constexpr std::size_t kMaxEngineSteps = 4;

} // namespace

AssistantEngine::AssistantEngine(std::shared_ptr<IAssistantBrain> brain,
                                 std::shared_ptr<IAgentExecutor> executor)
    : m_Brain(std::move(brain))
    , m_Executor(std::move(executor))
{
}

common::Result<EngineOutcome> AssistantEngine::Run(
    const EngineRequest& request)
{
    if (m_Executor == nullptr)
    {
        return common::Result<EngineOutcome>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "缺少执行器服务：请选择内置执行器或全权限 Agent"));
    }

    BrainRequest brain_request;
    brain_request.task = request.task;
    brain_request.context = request.context;
    brain_request.tools = request.tools;

    EngineOutcome outcome;
    outcome.brain_name = m_Brain == nullptr ? "integrated" : m_Brain->Name();
    outcome.executor_name = m_Executor->Name();

    for (std::size_t step = 0; step < kMaxEngineSteps; ++step)
    {
        BrainDecision decision;
        if (m_Brain != nullptr)
        {
            common::Result<BrainDecision> thought =
                m_Brain->Think(brain_request);
            if (!thought.ok())
            {
                return common::Result<EngineOutcome>::Err(
                    thought.GetError());
            }
            decision = std::move(thought.Value());
        }

        common::Result<ExecutorResult> executed = m_Executor->Execute(
            ExecutorRequest{brain_request, decision});
        if (!executed.ok())
        {
            return common::Result<EngineOutcome>::Err(executed.GetError());
        }
        ExecutorResult result = std::move(executed.Value());
        if (result.performed && !result.pending_actions.empty())
        {
            return common::Result<EngineOutcome>::Err(common::MakeError(
                common::ErrorCode::Internal,
                "executor reported performed actions but also returned "
                "pending calls"));
        }

        outcome.reply =
            result.reply.empty() ? decision.reply : result.reply;
        outcome.rationale = decision.rationale;
        outcome.presentation = result.presentation.empty()
            ? decision.presentation
            : result.presentation;
        outcome.audit = result.audit.empty() ? decision.audit : result.audit;
        outcome.display = result.display.empty() ? decision.display
                                                 : result.display;
        outcome.events = std::move(result.events);
        outcome.pending_actions = std::move(result.pending_actions);
        outcome.performed = result.performed;

        // Only an integrated executor can continue: pending calls have not
        // been executed yet, so feeding observations back would be a lie.
        const bool can_continue = m_Brain != nullptr && result.performed
            && !result.done && !result.observations.empty();
        if (!can_continue)
        {
            return common::Result<EngineOutcome>::Ok(std::move(outcome));
        }
        brain_request.observations = std::move(result.observations);
    }

    return common::Result<EngineOutcome>::Err(common::MakeError(
        common::ErrorCode::Unavailable,
        "agent exceeded the maximum number of steps"));
}

std::string PendingToolsExecutor::Name() const
{
    return "builtin";
}

bool PendingToolsExecutor::FullPermissions() const
{
    return false;
}

common::Result<ExecutorResult> PendingToolsExecutor::Execute(
    const ExecutorRequest& request)
{
    ExecutorResult result;
    result.reply = request.decision.reply;
    result.presentation = request.decision.presentation;
    result.audit = request.decision.audit;
    result.display = request.decision.display;
    result.pending_actions = request.decision.actions;
    result.performed = false;
    result.done = true;
    return common::Result<ExecutorResult>::Ok(std::move(result));
}

} // namespace klina::intelligence
