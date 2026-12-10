#include "klina/intelligence/AssistantEngine.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>

namespace klina::intelligence
{

namespace
{

bool LimitReached(std::size_t limit, std::size_t used)
{
    return limit != 0 && used >= limit;
}

} // namespace

AssistantEngine::AssistantEngine(std::shared_ptr<IAssistantBrain> brain,
                                 std::shared_ptr<IAgentExecutor> executor,
                                 EngineLimits limits)
    : m_Brain(std::move(brain))
    , m_Executor(std::move(executor))
    , m_Limits(limits)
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

    const auto started = std::chrono::steady_clock::now();
    std::size_t tool_calls = 0;

    EngineOutcome outcome;
    outcome.brain_name = m_Brain == nullptr ? "integrated" : m_Brain->Name();
    outcome.executor_name = m_Executor->Name();
    outcome.stop_reason = EngineStopReason::Completed;

    for (std::size_t step = 0;; ++step)
    {
        // Bounds stop a runaway loop between rounds. They never change the
        // result of a round that already finished normally: the completion
        // check below runs first for that round.
        // A zero iteration bound still has an absolute safety ceiling so a
        // misconfigured brain cannot spin forever.
        const std::size_t iteration_limit = m_Limits.max_model_iterations == 0
            ? 64
            : m_Limits.max_model_iterations;
        if (LimitReached(iteration_limit, step))
        {
            outcome.stop_reason = EngineStopReason::ModelIterationLimit;
            break;
        }
        if (m_Limits.wall_clock_budget.count() > 0
            && std::chrono::steady_clock::now() - started
                >= m_Limits.wall_clock_budget)
        {
            outcome.stop_reason = EngineStopReason::WallClockLimit;
            break;
        }
        if (LimitReached(m_Limits.max_tool_calls, tool_calls))
        {
            outcome.stop_reason = EngineStopReason::ToolCallLimit;
            break;
        }
        if (m_Limits.max_total_tokens != 0 && outcome.usage.Known()
            && outcome.usage.KnownTotal() >= m_Limits.max_total_tokens)
        {
            outcome.stop_reason = EngineStopReason::TokenLimit;
            break;
        }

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
        outcome.usage.Accumulate(decision.usage);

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
        outcome.usage.Accumulate(result.usage);
        // The built-in executor mirrors decision.actions into
        // pending_actions; count each proposal once. An integrated executor
        // that already performed its own calls reports them here instead.
        tool_calls += std::max(decision.actions.size(),
                               result.pending_actions.size());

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
            outcome.stop_reason = EngineStopReason::Completed;
            break;
        }
        brain_request.observations = std::move(result.observations);
    }

    // A bound reached between rounds still returns the last successful round
    // with a structured reason; it is not an error and no side effect is
    // rolled back.
    return common::Result<EngineOutcome>::Ok(std::move(outcome));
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
