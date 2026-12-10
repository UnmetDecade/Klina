#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/Agent.h"

namespace klina::agents
{

// One NDJSON turn-event line. It is already validated and bounded by the
// backend before it reaches this callback; the callback must never throw and
// never blocks the network thread on UI work.
using ExternalAgentStreamSink = std::function<void(const std::string& line)>;

// Optional per-turn stream provider. It returns a sink for the request's
// session/turn or an empty function when streaming is disabled. Separating the
// provider from the request keeps the persisted AgentTask free of callbacks.
using ExternalAgentStreamProvider =
    std::function<ExternalAgentStreamSink(const std::string& session_id,
                                          const std::string& turn_id)>;

struct ExternalAgentRequest
{
    std::string request_text;
    // Local context: discovered devices and argument schemas. It contains no
    // credential and no handler.
    std::string context;
    // Definitions only: the backend never receives handlers, principals,
    // credentials or a way to execute anything.
    std::vector<domain::ToolDefinition> tools;
    // Turn identity. It carries no authority; a backend uses it to keep one
    // conversation ordered, allow different conversations to run at once and
    // bind short-lived scene references to the turn that created them.
    std::string session_id;
    std::string turn_id;
    // The durable task that owns this turn. It is sent to the backend only so
    // a cancel request can name both identities; it carries no authority.
    std::string task_id;
    // Optional ephemeral event sink. Empty means the backend returns only the
    // final proposal (the buffered contract). The sink receives validated
    // NDJSON event lines, never tool arguments or results.
    ExternalAgentStreamSink on_stream;
};

struct ExternalAgentProposal
{
    std::string reply;
    std::vector<domain::PlannedToolCall> calls;
    std::string rationale;
    // Opaque, bounded presentation object proposed for the additive
    // `payload.presentation` key. Untrusted.
    std::string presentation;
    // Opaque, bounded audit object (live tool readings) proposed for the
    // additive `payload.audit` key. Untrusted; the desktop only reads it for
    // honesty checks and fixed-scene inputs.
    std::string audit;
    // Opaque, bounded display manifest published through the turn's MCP audit
    // channel. It names a backend and an artifact id; the desktop Display Host
    // re-verifies the files. Untrusted.
    std::string display;
    // Optional lifecycle evidence reported by the backend (`events[]` in the
    // response). Untrusted and bounded; the runtime allocates the sequence.
    std::vector<domain::TaskEventDraft> events;
};

// Separate trust boundary for an external agent (Claude/Codex/custom). The
// backend owns its own authentication and network client; this contract
// carries text and tool definitions only. Every proposal is untrusted and is
// validated against the local catalog before the runtime sees it.
class IExternalAgentBackend
{
public:
    virtual ~IExternalAgentBackend() = default;

    virtual common::Result<ExternalAgentProposal> Propose(
        const ExternalAgentRequest& request) = 0;
};

struct ExternalAgentLimits
{
    std::size_t max_calls = 4;
    // Same tool id may appear more than once (different devices/arguments),
    // but never without a per-tool cap: a plan loop must not amplify one
    // side effect or bypass max_calls.
    std::size_t max_calls_per_tool = 2;
    std::size_t max_reply_chars = 4096;
    std::size_t max_rationale_chars = 1024;
    std::size_t max_argument_chars = 2048;
    std::size_t max_total_argument_chars = 8192;
    // A full brain-authored scene document may use the whole
    // 64 KB client payload. An oversized value is ignored, not a plan failure.
    std::size_t max_presentation_chars = 64u * 1024u;
    // Live readings are small: a few devices, one weather block. Oversized
    // audit is ignored, not a plan failure.
    std::size_t max_audit_chars = 8u * 1024u;
    // Display manifests are small: a backend id, an artifact id and a file
    // list. The artifact itself lives on disk and is verified by the store.
    std::size_t max_display_chars = 32u * 1024u;
};

// IAgent adapter for an external agent. It never executes a tool: it returns
// an AgentPlan and the runtime still submits each call through IToolInvoker,
// where Policy runs. External agents are opt-in; constructing this class is
// the only way to enable one.
class ExternalAgentAdapter final : public domain::IAgent
{
public:
    // The optional context provider supplies the local device list and
    // argument schemas so the external agent can name real device ids.
    using ContextProvider =
        std::function<std::string(const domain::AgentTask&)>;

    ExternalAgentAdapter(IExternalAgentBackend& backend,
                         domain::AgentDescriptor descriptor,
                         ExternalAgentLimits limits = {},
                         ContextProvider context = {},
                         ExternalAgentStreamProvider stream = {});

    domain::AgentDescriptor Describe() const override;
    common::Result<domain::AgentPlan> Plan(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available_tools) override;
    std::string Compose(const domain::AgentTask& task,
                        const domain::AgentPlan& plan,
                        const std::vector<domain::ToolResult>& results) override;

private:
    IExternalAgentBackend& m_Backend;
    domain::AgentDescriptor m_Descriptor;
    ExternalAgentLimits m_Limits;
    ContextProvider m_Context;
    ExternalAgentStreamProvider m_Stream;
};

} // namespace klina::agents
