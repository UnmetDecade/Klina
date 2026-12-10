#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/Agent.h"
#include "klina/domain/Usage.h"
#include "klina/domain/ids.h"

namespace klina::intelligence
{

struct LLMRequest
{
    std::string prompt;
    std::size_t max_output_tokens = 512;
};

// Usage types live in the domain because they travel on AgentPlan and turn
// statistics, not only inside a provider implementation.
using domain::TokenUsage;
using domain::UsageSource;
using domain::UsageSourceName;

struct LLMCompletion
{
    std::string text;
    // Provider-reported usage when the response carried it, otherwise an
    // explicitly marked local estimate, otherwise Unknown.
    TokenUsage usage;
};

// A model provider is an external, untrusted dependency. It receives text
// only: never credentials, tool handlers or a way to execute anything.
class ILLMProvider
{
public:
    virtual ~ILLMProvider() = default;

    virtual common::Result<LLMCompletion> Complete(
        const LLMRequest& request) = 0;
};

struct LLMConfig
{
    // The shared presentation contract is embedded verbatim for the planner
    // and the executor bridge and is now ~16 KB, so the old 8 KB, 16 KB and
    // 24 KB caps rejected every planner prompt before the provider was called.
    // 32 KB leaves room for the tool list, local context and the request.
    std::size_t max_prompt_chars = 32u * 1024u;
    // Must stay above max_presentation_chars plus the reply/rationale budgets,
    // otherwise a 64 KB document would be rejected as oversized output before
    // the isolated presentation check could drop it. 72 KB leaves room for the
    // `reply`/`rationale`/`calls` wrapper around a maximal document.
    std::size_t max_output_chars = 72u * 1024u;
    // A full document needs far more than 512 tokens. 8192 is the ceiling of
    // common OpenAI-compatible endpoints; larger documents belong on the
    // claude bridge, which raises its own limit.
    std::size_t max_output_tokens = 8192;
    // 64 KB of compact JSON is roughly 16k tokens. The budget still catches
    // runaway completions.
    std::size_t max_tokens_per_turn = 32768;
    std::size_t max_calls = 4;
    // The optional presentation object is validated
    // locally by the renderer; an oversized one is dropped, never executed.
    // Keep this equal to the client payload budget: the desktop applies the
    // final reply+scene check.
    std::size_t max_presentation_chars = 64u * 1024u;
};

// A validated, untrusted proposal. It is not an AgentPlan yet: the planner
// still checks it against the tool catalog and the runtime assigns ids.
struct PlanProposal
{
    std::string reply;
    std::string rationale;
    // Usage reported (or explicitly estimated) for the call that produced
    // this proposal. It travels onto AgentPlan for task/turn statistics.
    TokenUsage usage;
    // Serialized JSON object for the additive `payload.presentation` key. The
    // producer only checks shape and size; the renderer validates the schema
    // and falls back to the local compiler on any problem.
    std::string presentation;
    std::vector<domain::PlannedToolCall> calls;
};

// Parses model output as bounded JSON and enforces prompt/output/turn budgets.
// It never gives the model a tool, a credential or a write path.
class LLMGateway
{
public:
    explicit LLMGateway(ILLMProvider& provider, LLMConfig config = {});

    common::Result<PlanProposal> Propose(const std::string& prompt);

    const LLMConfig& Config() const { return m_Config; }

private:
    common::Result<PlanProposal> Parse(const std::string& text) const;

    ILLMProvider& m_Provider;
    LLMConfig m_Config;
};

} // namespace klina::intelligence
