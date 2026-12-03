#pragma once

#include <functional>
#include <string>
#include <vector>

#include "klina/agents/ExternalAgent.h"
#include "klina/common/Result.h"
#include "klina/domain/Agent.h"
#include "klina/intelligence/AssistantConfig.h"
#include "klina/intelligence/AssistantEngine.h"
#include "klina/intelligence/HttpTransport.h"
#include "klina/intelligence/LLM.h"

namespace klina::daemon
{

// HTTP backend for an external agent (Claude Code/Codex-style service). The
// wire contract is deliberately small:
//   POST <endpoint>
//   {"request": ..., "context": ..., "tools": [{"tool_id", "schema_version"}]}
//   -> {"reply": ..., "rationale": ..., "calls": [{"tool_id", "arguments"}]}
// The response is untrusted: ExternalAgentAdapter still checks it against the
// local catalog, and the runtime still executes through ToolExecutor + Policy.
struct HttpExternalAgentConfig
{
    std::string endpoint;
    std::string bearer_token;
    // Full-agent mode. When `executor_kind` is "claude_code", the bridge runs
    // the CLI with host permissions and the Klina MCP device tools. The brain
    // fields configure the API that executor uses; the token is sent only in a
    // loopback header and is never logged.
    std::string executor_kind;
    std::string permission = "full";
    std::string brain_base_url;
    std::string brain_model;
    std::string brain_token;
    int timeout_ms = 45000;
};

class HttpExternalAgentBackend final : public agents::IExternalAgentBackend
{
public:
    explicit HttpExternalAgentBackend(
        HttpExternalAgentConfig config,
        intelligence::HttpPostFn transport = intelligence::CurlHttpPost,
        intelligence::HttpStreamFn stream_transport =
            intelligence::CurlHttpPostStream);

    common::Result<agents::ExternalAgentProposal> Propose(
        const agents::ExternalAgentRequest& request) override;

private:
    HttpExternalAgentConfig m_Config;
    intelligence::HttpPostFn m_Transport;
    intelligence::HttpStreamFn m_StreamTransport;
};

// A full-permission executor. It is the agent half of the brain/executor
// split: the bridge owns the CLI's model loop and host tools, and its device
// actions return through the daemon's device-only IPC socket. If the bridge
// chooses not to act and returns calls instead, they become pending actions
// and AgentRuntime still executes them through ToolExecutor + Policy.
class FullAgentExecutor final : public intelligence::IAgentExecutor
{
public:
    using ContextProvider = std::function<std::string(const domain::AgentTask&)>;

    FullAgentExecutor(HttpExternalAgentConfig config,
                      ContextProvider context,
                      intelligence::HttpPostFn transport =
                          intelligence::CurlHttpPost,
                      agents::ExternalAgentStreamProvider stream = {});

    std::string Name() const override;
    bool FullPermissions() const override;
    common::Result<intelligence::ExecutorResult> Execute(
        const intelligence::ExecutorRequest& request) override;

private:
    HttpExternalAgentConfig m_Config;
    ContextProvider m_Context;
    intelligence::HttpPostFn m_Transport;
    agents::ExternalAgentStreamProvider m_Stream;
};

// The single production assistant. It reads runtime_dir/assistant.json on
// every turn and composes a brain with an executor:
//   brain:    local model, remote model or external agent
//   executor: built-in (audited ToolExecutor) or Claude Code (full agent)
// There is no deterministic rule planner. When nothing is configured the plan
// fails with an explicit "缺少助手服务" message; the runtime never fabricates a
// reply. New brains/executors plug into AssistantEngine without changing this
// class's caller.
class SettingsAssistantAgent final : public domain::IAgent
{
public:
    using ContextProvider = std::function<std::string(const domain::AgentTask&)>;

    SettingsAssistantAgent(
        std::string runtime_dir, ContextProvider context,
        intelligence::HttpPostFn transport = intelligence::CurlHttpPost,
        agents::ExternalAgentStreamProvider stream = {});

    domain::AgentDescriptor Describe() const override;
    common::Result<domain::AgentPlan> Plan(
        const domain::AgentTask& task,
        const std::vector<domain::ToolDefinition>& available_tools) override;
    std::string Compose(const domain::AgentTask& task,
                        const domain::AgentPlan& plan,
                        const std::vector<domain::ToolResult>& results) override;
    // Best-effort per-turn cancel for the configured executor. It is a no-op
    // (returns true) for built-in execution, which stops cooperatively. For
    // Claude Code it POSTs /v1/cancel to the bridge with a 3 s bound and
    // treats 200 (cancelled/remembered) and 404 (no such turn) as
    // acknowledged. The daemon task state has already been cancelled locally,
    // so false only means the process could not be confirmed stopped.
    bool CancelTurn(const domain::AgentTask& task, const std::string& reason);

    // Forwards the fixed Visual Project reindex operation to the bridge
    // (`POST /v1/visual/reindex`). The daemon never rebuilds the index itself:
    // visual_library.py remains the only writer. Fails with Unavailable when
    // the configured executor is not the claude bridge or it cannot be
    // reached, so the console can show an honest status.
    common::Result<std::string> ReindexVisualProjects();

    // Forwards one metadata-only lifecycle transition to the bridge
    // (`POST /v1/visual/lifecycle`). The payload has already been validated
    // by the protocol decoder; the library still revalidates the action,
    // ids and expected state. Artifact files are never touched.
    common::Result<std::string> VisualProjectLifecycle(
        const std::string& payload_json);

private:
    common::Result<domain::AgentPlan> PlanWithModel(
        intelligence::ILLMProvider& provider, const std::string& backend_note,
        const domain::AgentTask& task, const std::string& context,
        const std::vector<domain::ToolDefinition>& available_tools);
    common::Result<intelligence::BrainDecision> Decide(
        const intelligence::AssistantConfig& settings,
        const intelligence::BrainRequest& request);
    common::Result<std::string> ResolveCredential(
        const std::string& credential) const;

    std::string m_RuntimeDir;
    ContextProvider m_Context;
    intelligence::HttpPostFn m_Transport;
    agents::ExternalAgentStreamProvider m_Stream;
};

} // namespace klina::daemon
