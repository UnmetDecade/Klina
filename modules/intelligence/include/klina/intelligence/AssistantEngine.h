#pragma once

#include <memory>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/Agent.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/ToolCall.h"
#include "klina/domain/ToolDefinition.h"

namespace klina::intelligence
{

// The brain/executor boundary.
//
// The brain is the API: it decides what should happen and may propose calls.
// It never performs side effects. The executor is the agent: it carries out a
// decision. With full permissions it owns its own loop (model + host tools +
// MCP) and returns a reply; with the built-in executor it returns calls that
// the caller submits through ToolExecutor + Policy + WriteGate.
//
// This split is the extension point for a future AGI: add an IAssistantBrain,
// an IAgentExecutor, or an integrated executor that embeds both, then select
// it in AssistantConfig. The engine itself does not need to change.

struct BrainRequest
{
    domain::AgentTask task;
    // Device list, argument schemas and conversation context. It contains no
    // credential.
    std::string context;
    std::vector<domain::ToolDefinition> tools;
    // Feedback from an earlier executor step. Empty for the built-in
    // single-step path; a future multi-step brain can use it.
    std::vector<std::string> observations;
};

struct BrainDecision
{
    std::string reply;
    std::string rationale;
    // Opaque presentation object. Never interpreted here.
    std::string presentation;
    // Opaque live-readings audit object. Never interpreted here.
    std::string audit;
    // Opaque display manifest. Never interpreted here.
    std::string display;
    std::vector<domain::PlannedToolCall> actions;
    // False means the brain wants another step after observing results.
    bool done = true;
};

class IAssistantBrain
{
public:
    virtual ~IAssistantBrain() = default;
    virtual std::string Name() const = 0;
    virtual common::Result<BrainDecision> Think(
        const BrainRequest& request) = 0;
};

struct ExecutorRequest
{
    BrainRequest brain;
    BrainDecision decision;
};

struct ExecutorResult
{
    std::string reply;
    // Opaque presentation object from the brain/executor; empty if none.
    std::string presentation;
    // Opaque audit object from the brain/executor; empty if none.
    std::string audit;
    // Opaque display manifest from the executor; empty if none.
    std::string display;
    // Lifecycle facts observed by the executor. The caller persists them with
    // its own sequence allocator; they never make the executor a writer.
    std::vector<domain::TaskEventDraft> events;
    // Actions the caller must still execute through its audited path. A full
    // executor that performed its own side effects leaves this empty.
    std::vector<domain::PlannedToolCall> pending_actions;
    // True when the executor performed side effects itself. The caller must
    // not submit pending_actions in that case (they must be empty).
    bool performed = false;
    // Feedback for a multi-step brain. Empty for single-step executors.
    std::vector<std::string> observations;
    bool done = true;
};

class IAgentExecutor
{
public:
    virtual ~IAgentExecutor() = default;
    virtual std::string Name() const = 0;
    // FullPermissions is descriptive and auditable, not a capability: an
    // integrated executor with full permissions is expected to be able to use
    // the host. Device writes still pass through Klina's ToolExecutor.
    virtual bool FullPermissions() const = 0;
    virtual common::Result<ExecutorResult> Execute(
        const ExecutorRequest& request) = 0;
};

struct EngineRequest
{
    domain::AgentTask task;
    std::string context;
    std::vector<domain::ToolDefinition> tools;
};

struct EngineOutcome
{
    std::string reply;
    std::string rationale;
    // Opaque additive payload for the desktop renderer; never executed.
    std::string presentation;
    // Opaque live-readings audit for the desktop; never executed.
    std::string audit;
    // Opaque display manifest for the desktop Display Host; never executed.
    std::string display;
    // Lifecycle drafts for the caller's task-event append path.
    std::vector<domain::TaskEventDraft> events;
    std::vector<domain::PlannedToolCall> pending_actions;
    std::string brain_name;
    std::string executor_name;
    bool performed = false;
};

// Composes one brain and one executor. A null brain is valid for an integrated
// executor that owns its own model loop. The built-in path is one step: the
// brain decides, the executor returns the calls, and AgentRuntime executes
// them. An integrated executor may iterate internally and report performed.
class AssistantEngine
{
public:
    AssistantEngine(std::shared_ptr<IAssistantBrain> brain,
                    std::shared_ptr<IAgentExecutor> executor);

    common::Result<EngineOutcome> Run(const EngineRequest& request);

private:
    std::shared_ptr<IAssistantBrain> m_Brain;
    std::shared_ptr<IAgentExecutor> m_Executor;
};

// The compatibility executor: it does not perform anything. It returns the
// brain's actions as pending calls so AgentRuntime can submit each one through
// ToolExecutor + Policy + WriteGate.
class PendingToolsExecutor final : public IAgentExecutor
{
public:
    std::string Name() const override;
    bool FullPermissions() const override;
    common::Result<ExecutorResult> Execute(
        const ExecutorRequest& request) override;
};

} // namespace klina::intelligence
