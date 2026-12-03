#include "klina/daemon/AssistantBackends.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Log.h"
#include "klina/common/Utf8.h"
#include "klina/credentials/FileCredentialStore.h"
#include "klina/intelligence/AssistantConfig.h"
#include "klina/intelligence/LocalLLM.h"
#include "klina/intelligence/Planning.h"
#include "klina/intelligence/RemoteLLM.h"

namespace klina::daemon
{

namespace
{

using common::JsonValue;
using common::MakeError;
using common::ErrorCode;

const char* kMissingService =
    "缺少助手服务：请在控制台“设置”中配置大脑（本地模型/远程模型/外部 "
    "Agent）和执行器（内置/Claude Code）";
const char* kMissingKey =
    "缺少助手服务：远程模型需要 API Key，请在控制台“设置”中保存";

std::string Truncate(const std::string& text, std::size_t limit)
{
    return common::Utf8Prefix(text, limit);
}

bool StartsWith(const std::string& text, const char* prefix)
{
    return text.rfind(prefix, 0) == 0;
}

// The executor endpoint is .../v1/agent (or the legacy .../agent). Cancel
// lives beside it at .../v1/cancel, so only the path is replaced.
std::string CancelEndpoint(const std::string& endpoint)
{
    const std::size_t scheme = endpoint.find("://");
    const std::size_t path = endpoint.find(
        '/', scheme == std::string::npos ? 0 : scheme + 3);
    if (path == std::string::npos)
    {
        return endpoint + "/v1/cancel";
    }
    return endpoint.substr(0, path) + "/v1/cancel";
}

// The executor endpoint is .../v1/agent. The bridge's fixed visual reindex
// operation lives beside cancel at .../v1/visual/reindex.
std::string VisualReindexEndpoint(const std::string& endpoint)
{
    const std::size_t scheme = endpoint.find("://");
    const std::size_t path = endpoint.find(
        '/', scheme == std::string::npos ? 0 : scheme + 3);
    if (path == std::string::npos)
    {
        return endpoint + "/v1/visual/reindex";
    }
    return endpoint.substr(0, path) + "/v1/visual/reindex";
}

std::string VisualLifecycleEndpoint(const std::string& endpoint)
{
    const std::size_t scheme = endpoint.find("://");
    const std::size_t path = endpoint.find(
        '/', scheme == std::string::npos ? 0 : scheme + 3);
    if (path == std::string::npos)
    {
        return endpoint + "/v1/visual/lifecycle";
    }
    return endpoint.substr(0, path) + "/v1/visual/lifecycle";
}

common::Result<intelligence::BrainDecision> PrefixBrainFailure(
    common::Result<intelligence::BrainDecision> result, const char* prefix)
{
    if (result.ok())
    {
        return result;
    }
    const std::string message = result.GetError().message;
    if (StartsWith(message, prefix))
    {
        return result;
    }
    return common::Result<intelligence::BrainDecision>::Err(
        MakeError(result.GetError().code, std::string(prefix) + message));
}

common::Result<intelligence::ExecutorResult> PrefixExecutorFailure(
    common::Result<intelligence::ExecutorResult> result, const char* prefix)
{
    if (result.ok())
    {
        return result;
    }
    const std::string message = result.GetError().message;
    if (StartsWith(message, prefix))
    {
        return result;
    }
    return common::Result<intelligence::ExecutorResult>::Err(
        MakeError(result.GetError().code, std::string(prefix) + message));
}

intelligence::BrainDecision ToDecision(domain::AgentPlan plan)
{
    intelligence::BrainDecision decision;
    decision.reply = std::move(plan.reply);
    decision.rationale = std::move(plan.rationale);
    decision.presentation = std::move(plan.presentation);
    decision.audit = std::move(plan.audit);
    decision.display = std::move(plan.display);
    decision.actions = std::move(plan.calls);
    decision.done = true;
    return decision;
}

common::Result<intelligence::BrainDecision> AsDecision(
    common::Result<domain::AgentPlan> planned)
{
    if (!planned.ok())
    {
        return common::Result<intelligence::BrainDecision>::Err(
            planned.GetError());
    }
    return common::Result<intelligence::BrainDecision>::Ok(
        ToDecision(std::move(planned.Value())));
}

common::Result<domain::AgentPlan> AsPlan(intelligence::EngineOutcome outcome)
{
    domain::AgentPlan plan;
    plan.agent_id = "assistant";
    plan.reply = std::move(outcome.reply);
    plan.rationale = std::move(outcome.rationale);
    plan.presentation = std::move(outcome.presentation);
    plan.audit = std::move(outcome.audit);
    plan.display = std::move(outcome.display);
    plan.events = std::move(outcome.events);
    plan.calls = std::move(outcome.pending_actions);
    return common::Result<domain::AgentPlan>::Ok(std::move(plan));
}

bool SafeHeaderValue(const std::string& value)
{
    for (const char character : value)
    {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte == 0x7f)
        {
            return false;
        }
    }
    return true;
}

// A brain assembled from a lambda. The production settings brain and the
// environment fallback are both this shape; a future AGI can implement
// IAssistantBrain directly instead.
class LambdaBrain final : public intelligence::IAssistantBrain
{
public:
    using ThinkFn = std::function<common::Result<intelligence::BrainDecision>(
        const intelligence::BrainRequest&)>;

    LambdaBrain(std::string name, ThinkFn think)
        : m_Name(std::move(name))
        , m_Think(std::move(think))
    {
    }

    std::string Name() const override
    {
        return m_Name;
    }

    common::Result<intelligence::BrainDecision> Think(
        const intelligence::BrainRequest& request) override
    {
        return m_Think(request);
    }

private:
    std::string m_Name;
    ThinkFn m_Think;
};

} // namespace

// Shared proposal decoder for both the buffered JSON response and the
// turn_complete event of a streamed response. The two paths must validate
// identically or a streaming turn could bypass a bound the buffered turn
// enforces.
common::Result<agents::ExternalAgentProposal> ParseProposal(
    const JsonValue& document)
{
    agents::ExternalAgentProposal proposal;
    proposal.reply = document.StringOr("reply", std::string());
    proposal.rationale = document.StringOr("rationale", std::string());
    // Additive presentation object. Invalid or oversized values
    // are dropped; they never fail the reply or reach an executor.
    const JsonValue* presentation = document.Find("presentation");
    if (presentation != nullptr && presentation->IsObject())
    {
        std::string serialized = presentation->Dump();
        // Same 64 KB budget as the client Completed payload and the khse
        // validator; an oversized document is dropped, never truncated.
        if (serialized.size() <= 64u * 1024u)
        {
            proposal.presentation = std::move(serialized);
        }
    }
    // Additive audit object: the bridge's live tool readings. Same rule as
    // presentation - malformed or oversized values are dropped, never fatal.
    const JsonValue* audit = document.Find("audit");
    if (audit != nullptr && audit->IsObject())
    {
        std::string serialized = audit->Dump();
        if (serialized.size() <= 8u * 1024u)
        {
            proposal.audit = std::move(serialized);
        }
    }
    // Additive display manifest: the bridge forwards only a manifest whose
    // artifact was published by this turn's MCP audit channel. Malformed or
    // oversized values are dropped; the desktop re-verifies every file.
    const JsonValue* display = document.Find("display");
    if (display != nullptr && display->IsObject())
    {
        std::string serialized = display->Dump();
        if (serialized.size() <= 32u * 1024u)
        {
            proposal.display = std::move(serialized);
        }
    }
    // Optional durable lifecycle evidence (`events[]`). Each entry is
    // validated independently: an oversized, unknown or malformed entry is
    // dropped, never written partially and never fails the turn. Terminal
    // kinds are forbidden here; only the executor's own lifecycle is accepted.
    const JsonValue* events = document.Find("events");
    if (events != nullptr && events->IsArray())
    {
        std::size_t dropped = 0;
        for (const JsonValue& item : events->Items())
        {
            if (proposal.events.size() >= 256)
            {
                ++dropped;
                continue;
            }
            if (!item.IsObject())
            {
                ++dropped;
                continue;
            }
            domain::TaskEventDraft draft;
            if (!domain::TryParseTaskEventKind(
                    item.StringOr("kind", std::string()), draft.kind))
            {
                ++dropped;
                continue;
            }
            if (draft.kind != domain::TaskEventKind::ToolCallStarted
                && draft.kind != domain::TaskEventKind::ToolCallProgress
                && draft.kind != domain::TaskEventKind::ToolCallFinished
                && draft.kind != domain::TaskEventKind::AgentProcessStarted
                && draft.kind != domain::TaskEventKind::AgentProcessExited
                && draft.kind != domain::TaskEventKind::AgentProcessCrashed)
            {
                ++dropped;
                continue;
            }
            const JsonValue* payload = item.Find("payload");
            if (payload == nullptr || !payload->IsObject())
            {
                ++dropped;
                continue;
            }
            std::string serialized = payload->Dump();
            if (serialized.size() > 8u * 1024u)
            {
                ++dropped;
                continue;
            }
            draft.payload_json = std::move(serialized);
            proposal.events.push_back(std::move(draft));
        }
        if (dropped != 0)
        {
            // Bad lifecycle entries never fail the turn; they must still be
            // visible to operators instead of disappearing silently.
            LOG_WARN("daemon: dropped " << dropped
                                        << " invalid executor lifecycle "
                                           "event(s); kept "
                                        << proposal.events.size());
        }
    }
    const JsonValue* calls = document.Find("calls");
    if (calls != nullptr)
    {
        if (!calls->IsArray())
        {
            return common::Result<agents::ExternalAgentProposal>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "外部 Agent 的 calls 必须是数组"));
        }
        for (const JsonValue& item : calls->Items())
        {
            if (!item.IsObject())
            {
                return common::Result<agents::ExternalAgentProposal>::Err(
                    MakeError(ErrorCode::InvalidArgument,
                              "外部 Agent 的工具调用格式无效"));
            }
            domain::PlannedToolCall call;
            call.tool_id = item.StringOr("tool_id", std::string());
            const JsonValue* arguments = item.Find("arguments");
            if (arguments != nullptr)
            {
                if (!arguments->IsObject())
                {
                    return common::Result<agents::ExternalAgentProposal>::Err(
                        MakeError(ErrorCode::InvalidArgument,
                                  "外部 Agent 的 arguments 必须是对象"));
                }
                for (const auto& argument : arguments->Members())
                {
                    if (argument.second.IsString())
                    {
                        call.arguments[argument.first] =
                            argument.second.AsString();
                    }
                    else if (argument.second.IsInt())
                    {
                        call.arguments[argument.first] = std::to_string(
                            argument.second.AsInt());
                    }
                    else
                    {
                        return common::Result<
                            agents::ExternalAgentProposal>::Err(MakeError(
                            ErrorCode::InvalidArgument,
                            "外部 Agent 的参数值必须是字符串或整数"));
                    }
                }
            }
            proposal.calls.push_back(std::move(call));
        }
    }
    return common::Result<agents::ExternalAgentProposal>::Ok(
        std::move(proposal));
}

HttpExternalAgentBackend::HttpExternalAgentBackend(
    HttpExternalAgentConfig config, intelligence::HttpPostFn transport,
    intelligence::HttpStreamFn stream_transport)
    : m_Config(std::move(config))
    , m_Transport(transport ? std::move(transport) : intelligence::CurlHttpPost)
    , m_StreamTransport(
          stream_transport ? std::move(stream_transport)
                           : intelligence::CurlHttpPostStream)
{
}

common::Result<agents::ExternalAgentProposal>
HttpExternalAgentBackend::Propose(const agents::ExternalAgentRequest& request)
{
    if (m_Config.endpoint.empty())
    {
        return common::Result<agents::ExternalAgentProposal>::Err(MakeError(
            ErrorCode::Unavailable, "外部 Agent 地址为空"));
    }

    JsonValue::Array tools;
    for (const domain::ToolDefinition& tool : request.tools)
    {
        JsonValue::Object definition{
            {"tool_id", JsonValue(tool.tool_id)},
            {"schema_version", JsonValue(tool.schema_version)},
        };
        tools.emplace_back(std::move(definition));
    }
    JsonValue::Object body{
        {"request", JsonValue(request.request_text)},
        {"context", JsonValue(request.context)},
        {"tools", JsonValue(std::move(tools))},
    };

    intelligence::HttpRequest http;
    http.url = m_Config.endpoint;
    http.body = JsonValue(std::move(body)).Dump();
    http.timeout_ms = m_Config.timeout_ms;
    http.headers.emplace_back("content-type", "application/json");
    http.headers.emplace_back("user-agent", "klina/0.1");
    if (!m_Config.bearer_token.empty())
    {
        http.headers.emplace_back(
            "authorization", "Bearer " + m_Config.bearer_token);
    }
    // Full-agent configuration. These are loopback-only headers; the bridge
    // uses them to select the executor, its autonomy level and the API that
    // acts as its brain. They are never logged. Header values are checked for
    // CR/LF so a malformed config cannot inject headers.
    const auto add_header = [&http](const char* name, const std::string& value) {
        if (value.empty())
        {
            return true;
        }
        if (!SafeHeaderValue(value))
        {
            return false;
        }
        http.headers.emplace_back(name, value);
        return true;
    };
    // Turn identity lets the bridge order one conversation and keep different
    // conversations concurrent. It binds scene handles to this turn, so a
    // document compiled for one request can never resolve in another.
    if (!add_header("x-klina-executor", m_Config.executor_kind)
        || !add_header("x-klina-permission", m_Config.permission)
        || !add_header("x-klina-brain-base-url", m_Config.brain_base_url)
        || !add_header("x-klina-brain-model", m_Config.brain_model)
        || !add_header("x-klina-brain-token", m_Config.brain_token)
        || !add_header("x-klina-session-id", request.session_id)
        || !add_header("x-klina-turn-id", request.turn_id)
        || !add_header("x-klina-task-id", request.task_id))
    {
        return common::Result<agents::ExternalAgentProposal>::Err(MakeError(
            ErrorCode::InvalidArgument,
            "执行器配置包含非法字符"));
    }

    const bool streaming = static_cast<bool>(request.on_stream);
    if (streaming)
    {
        // The request explicitly asks for the NDJSON contract. The bridge
        // answers with incremental events and still ends with turn_complete
        // carrying the authoritative proposal.
        http.headers.emplace_back("accept", "application/x-ndjson");
        http.headers.emplace_back("x-klina-stream", "1");
    }

    std::string streamed_proposal;
    std::string stream_error;
    bool saw_stream_event = false;
    bool saw_terminal_stream_event = false;
    const auto on_line = [&](const std::string& line) {
        if (line.empty())
        {
            return;
        }
        JsonValue event;
        if (!JsonValue::TryParse(line, event) || !event.IsObject())
        {
            return; // untrusted line; ignore rather than break the turn
        }
        if (event.StringOr("schema", std::string())
            != "klina.turn_event.v1")
        {
            return;
        }
        const std::string name = event.StringOr("event", std::string());
        if (name != "text_delta" && name != "tool_start"
            && name != "tool_complete" && name != "artifact_published"
            && name != "turn_complete" && name != "turn_error")
        {
            return;
        }
        // Identity is mandatory: a late event from another turn must never be
        // attributed to this one.
        if (event.StringOr("session_id", std::string()) != request.session_id
            || event.StringOr("turn_id", std::string()) != request.turn_id)
        {
            return;
        }
        const JsonValue* data = event.Find("data");
        if (data != nullptr && !data->IsObject())
        {
            return;
        }
        if (data != nullptr && data->Dump().size() > 64u * 1024u)
        {
            return;
        }
        saw_stream_event = true;
        if (name == "turn_complete")
        {
            saw_terminal_stream_event = true;
            const JsonValue* proposal = data == nullptr
                ? nullptr : data->Find("proposal");
            if (proposal != nullptr && proposal->IsObject())
            {
                streamed_proposal = proposal->Dump();
            }
        }
        else if (name == "turn_error")
        {
            saw_terminal_stream_event = true;
            const std::string code = data == nullptr
                ? std::string() : data->StringOr("code", std::string());
            const std::string message = data == nullptr
                ? std::string() : data->StringOr("message", std::string());
            stream_error = (code.empty() ? std::string("turn_error")
                                         : code)
                + (message.empty() ? std::string() : "：" + message);
        }
        request.on_stream(line);
    };

    const common::Result<intelligence::HttpResponse> response = streaming
        ? m_StreamTransport(http, on_line)
        : m_Transport(http);
    if (!response.ok())
    {
        return common::Result<agents::ExternalAgentProposal>::Err(MakeError(
            ErrorCode::Unavailable,
            "外部 Agent 请求失败：" + response.GetError().message));
    }
    JsonValue document;
    const bool parsed =
        JsonValue::TryParse(response.Value().body, document)
        && document.IsObject();
    if (response.Value().status < 200 || response.Value().status >= 300)
    {
        std::string message = "外部 Agent HTTP "
            + std::to_string(response.Value().status);
        if (parsed)
        {
            const JsonValue* error = document.Find("error");
            std::string detail;
            if (error != nullptr && error->IsObject())
            {
                detail = error->StringOr("message", std::string());
            }
            else if (error != nullptr && error->IsString())
            {
                detail = error->AsString();
            }
            if (!detail.empty())
            {
                message += "：" + Truncate(detail, 300);
            }
        }
        return common::Result<agents::ExternalAgentProposal>::Err(
            MakeError(ErrorCode::Unavailable, message));
    }
    if (streaming && saw_stream_event)
    {
        // A streamed response body is NDJSON, not one JSON object. The
        // authoritative proposal is the turn_complete event; a turn_error is
        // an explicit failure even though the HTTP status was already 200.
        if (!stream_error.empty())
        {
            return common::Result<agents::ExternalAgentProposal>::Err(
                MakeError(ErrorCode::Unavailable,
                          "外部 Agent 流式失败：" + Truncate(stream_error, 300)));
        }
        if (streamed_proposal.empty())
        {
            return common::Result<agents::ExternalAgentProposal>::Err(
                MakeError(ErrorCode::Unavailable,
                          saw_terminal_stream_event
                              ? "外部 Agent 的完整回复为空"
                              : "外部 Agent 流式响应缺少 turn_complete"));
        }
        JsonValue proposal;
        if (!JsonValue::TryParse(streamed_proposal, proposal)
            || !proposal.IsObject())
        {
            return common::Result<agents::ExternalAgentProposal>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "外部 Agent 的流式回复不是 JSON 对象"));
        }
        return ParseProposal(proposal);
    }
    if (!parsed)
    {
        return common::Result<agents::ExternalAgentProposal>::Err(MakeError(
            ErrorCode::InvalidArgument, "外部 Agent 返回的不是 JSON 对象"));
    }

    return ParseProposal(document);
}

FullAgentExecutor::FullAgentExecutor(
    HttpExternalAgentConfig config, ContextProvider context,
    intelligence::HttpPostFn transport,
    agents::ExternalAgentStreamProvider stream)
    : m_Config(std::move(config))
    , m_Context(std::move(context))
    , m_Transport(transport ? std::move(transport) : intelligence::CurlHttpPost)
    , m_Stream(std::move(stream))
{
}

std::string FullAgentExecutor::Name() const
{
    return m_Config.executor_kind.empty() ? "full_agent" : m_Config.executor_kind;
}

bool FullAgentExecutor::FullPermissions() const
{
    // The bridge runs the CLI with its autonomy ladder. The permission level
    // is carried in the request; full means no approvals and no sandbox.
    return m_Config.permission == "full";
}

common::Result<intelligence::ExecutorResult> FullAgentExecutor::Execute(
    const intelligence::ExecutorRequest& request)
{
    HttpExternalAgentBackend backend(m_Config, m_Transport);
    domain::AgentDescriptor descriptor;
    descriptor.agent_id = "assistant";
    descriptor.name = "Klina";
    descriptor.description =
        "Full-permission agent executor (the brain is the configured API).";
    for (const domain::ToolDefinition& tool : request.brain.tools)
    {
        descriptor.tool_ids.insert(tool.tool_id);
    }
    descriptor.priority = 100;

    const std::string context = request.brain.context;
    agents::ExternalAgentAdapter adapter(
        backend, descriptor, {},
        [context](const domain::AgentTask&) { return context; }, m_Stream);
    common::Result<domain::AgentPlan> planned =
        adapter.Plan(request.brain.task, request.brain.tools);
    if (!planned.ok())
    {
        return PrefixExecutorFailure(
            common::Result<intelligence::ExecutorResult>::Err(
                planned.GetError()),
            "全权限 Agent 调用失败：");
    }

    intelligence::ExecutorResult result;
    result.reply = std::move(planned.Value().reply);
    result.presentation = std::move(planned.Value().presentation);
    result.audit = std::move(planned.Value().audit);
    result.display = std::move(planned.Value().display);
    result.events = std::move(planned.Value().events);
    // A full agent normally acts itself and returns no calls. If it returns
    // calls (for example a bridge that declined to use host tools), they stay
    // pending and AgentRuntime submits them through ToolExecutor + Policy.
    result.pending_actions = std::move(planned.Value().calls);
    result.performed = result.pending_actions.empty();
    result.done = true;
    return common::Result<intelligence::ExecutorResult>::Ok(
        std::move(result));
}

SettingsAssistantAgent::SettingsAssistantAgent(
    std::string runtime_dir, ContextProvider context,
    intelligence::HttpPostFn transport,
    agents::ExternalAgentStreamProvider stream)
    : m_RuntimeDir(std::move(runtime_dir))
    , m_Context(std::move(context))
    , m_Transport(transport ? std::move(transport) : intelligence::CurlHttpPost)
    , m_Stream(std::move(stream))
{
}

domain::AgentDescriptor SettingsAssistantAgent::Describe() const
{
    domain::AgentDescriptor descriptor;
    descriptor.agent_id = "assistant";
    descriptor.name = "Klina";
    descriptor.description =
        "Intelligent assistant: local model, remote model or external agent.";
    // No intent keywords: the scheduler selects it for every request because
    // there is no deterministic home agent to compete with it.
    descriptor.tool_ids = {"home.turn_on", "home.turn_off",
                           "home.set_brightness"};
    descriptor.priority = 100;
    return descriptor;
}

common::Result<std::string> SettingsAssistantAgent::ResolveCredential(
    const std::string& credential) const
{
    if (credential.empty())
    {
        return common::Result<std::string>::Ok(std::string());
    }
    credentials::FileCredentialStore store(m_RuntimeDir);
    return store.Resolve(security::CredentialRef{credential});
}

bool SettingsAssistantAgent::CancelTurn(const domain::AgentTask& task,
                                        const std::string& reason)
{
    if (task.turn_id.IsNil())
    {
        return false;
    }
    const common::Result<intelligence::AssistantConfig> loaded =
        intelligence::LoadAssistantConfig(m_RuntimeDir);
    if (!loaded.ok())
    {
        // No settings means no Claude Code executor is running this turn.
        return true;
    }
    const intelligence::AssistantConfig& settings = loaded.Value();
    if (settings.executor
        != intelligence::AssistantConfig::Executor::ClaudeCode)
    {
        // A built-in turn holds no child process; AgentRuntime::Cancel stops
        // it cooperatively before the next tool call.
        return true;
    }
    const std::string endpoint = settings.executor_endpoint.empty()
        ? std::string(intelligence::AssistantDefaultExecutorEndpoint())
        : settings.executor_endpoint;
    std::string endpoint_error;
    if (!intelligence::ValidateAssistantBaseUrl(endpoint, &endpoint_error))
    {
        return false;
    }
    std::string token;
    if (!settings.executor_credential.empty())
    {
        const common::Result<std::string> resolved =
            ResolveCredential(settings.executor_credential);
        if (!resolved.ok())
        {
            return false;
        }
        token = resolved.Value();
    }

    intelligence::HttpRequest http;
    http.url = CancelEndpoint(endpoint);
    http.body = JsonValue(JsonValue::Object{
        {"reason", JsonValue(reason)},
        {"task_id", JsonValue(task.task_id.Value().ToString())},
        {"turn_id", JsonValue(task.turn_id.Value().ToString())},
    }).Dump();
    // The daemon waits at most 3 s for the bridge; the bridge itself spends
    // at most 2.2 s stopping the process group before answering.
    http.timeout_ms = 3000;
    http.connect_timeout_ms = 1000;
    http.headers.emplace_back("content-type", "application/json");
    http.headers.emplace_back("user-agent", "klina/0.1");
    if (!token.empty())
    {
        http.headers.emplace_back("authorization", "Bearer " + token);
    }
    const common::Result<intelligence::HttpResponse> response =
        m_Transport(http);
    if (!response.ok())
    {
        return false;
    }
    // 404 means the bridge has no such turn (it finished or never started):
    // either way no CLI process remains for this task.
    return response.Value().status == 200 || response.Value().status == 404;
}

common::Result<std::string> SettingsAssistantAgent::ReindexVisualProjects()
{
    const common::Result<intelligence::AssistantConfig> loaded =
        intelligence::LoadAssistantConfig(m_RuntimeDir);
    if (!loaded.ok())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "no assistant configuration: visual reindex needs the claude "
            "bridge"));
    }
    const intelligence::AssistantConfig& settings = loaded.Value();
    if (settings.executor
        != intelligence::AssistantConfig::Executor::ClaudeCode)
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "the configured executor is not Claude Code; the claude bridge "
            "is not running, so the visual index cannot be rebuilt"));
    }
    const std::string endpoint = settings.executor_endpoint.empty()
        ? std::string(intelligence::AssistantDefaultExecutorEndpoint())
        : settings.executor_endpoint;
    std::string endpoint_error;
    if (!intelligence::ValidateAssistantBaseUrl(endpoint, &endpoint_error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "executor endpoint is invalid: " + endpoint_error));
    }
    std::string token;
    if (!settings.executor_credential.empty())
    {
        const common::Result<std::string> resolved =
            ResolveCredential(settings.executor_credential);
        if (!resolved.ok())
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "the executor credential cannot be resolved"));
        }
        token = resolved.Value();
    }

    intelligence::HttpRequest http;
    http.url = VisualReindexEndpoint(endpoint);
    http.body = "{}";
    // A rebuild reads every manifest; allow more than a cancel but still
    // bound the daemon's wait.
    http.timeout_ms = 30000;
    http.connect_timeout_ms = 1500;
    http.headers.emplace_back("content-type", "application/json");
    http.headers.emplace_back("user-agent", "klina/0.1");
    if (!token.empty())
    {
        http.headers.emplace_back("authorization", "Bearer " + token);
    }
    const common::Result<intelligence::HttpResponse> response =
        m_Transport(http);
    if (!response.ok())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "cannot reach the claude bridge: "
                + response.GetError().message));
    }
    if (response.Value().status != 200)
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "the claude bridge refused the visual reindex (http "
                + std::to_string(response.Value().status) + ")"));
    }
    return common::Result<std::string>::Ok(response.Value().body);
}

common::Result<std::string> SettingsAssistantAgent::VisualProjectLifecycle(
    const std::string& payload_json)
{
    const common::Result<intelligence::AssistantConfig> loaded =
        intelligence::LoadAssistantConfig(m_RuntimeDir);
    if (!loaded.ok())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "no assistant configuration: visual lifecycle needs the claude "
            "bridge"));
    }
    const intelligence::AssistantConfig& settings = loaded.Value();
    if (settings.executor
        != intelligence::AssistantConfig::Executor::ClaudeCode)
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "the configured executor is not Claude Code; the claude bridge "
            "is not running, so lifecycle changes cannot be applied"));
    }
    const std::string endpoint = settings.executor_endpoint.empty()
        ? std::string(intelligence::AssistantDefaultExecutorEndpoint())
        : settings.executor_endpoint;
    std::string endpoint_error;
    if (!intelligence::ValidateAssistantBaseUrl(endpoint, &endpoint_error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "executor endpoint is invalid: " + endpoint_error));
    }
    std::string token;
    if (!settings.executor_credential.empty())
    {
        const common::Result<std::string> resolved =
            ResolveCredential(settings.executor_credential);
        if (!resolved.ok())
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::Unavailable,
                "the executor credential cannot be resolved"));
        }
        token = resolved.Value();
    }

    intelligence::HttpRequest http;
    http.url = VisualLifecycleEndpoint(endpoint);
    http.body = payload_json;
    http.timeout_ms = 10000;
    http.connect_timeout_ms = 1500;
    http.headers.emplace_back("content-type", "application/json");
    http.headers.emplace_back("user-agent", "klina/0.1");
    if (!token.empty())
    {
        http.headers.emplace_back("authorization", "Bearer " + token);
    }
    const common::Result<intelligence::HttpResponse> response =
        m_Transport(http);
    if (!response.ok())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "cannot reach the claude bridge: "
                + response.GetError().message));
    }
    if (response.Value().status != 200)
    {
        // Lifecycle conflicts (409), missing projects (404) and invalid
        // arguments (400) are typed bridge results. Forward the body so the
        // console can map the error code instead of flattening every refusal
        // into a generic transport failure.
        const std::string& body = response.Value().body;
        if (!body.empty() && body.find_first_not_of(" \t\r\n") != std::string::npos
            && body[body.find_first_not_of(" \t\r\n")] == '{')
        {
            return common::Result<std::string>::Ok(body);
        }
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "the claude bridge refused the lifecycle change (http "
                + std::to_string(response.Value().status) + ")"));
    }
    return common::Result<std::string>::Ok(response.Value().body);
}

common::Result<domain::AgentPlan> SettingsAssistantAgent::PlanWithModel(
    intelligence::ILLMProvider& provider, const std::string& backend_note,
    const domain::AgentTask& task, const std::string& context,
    const std::vector<domain::ToolDefinition>& available_tools)
{
    intelligence::LLMGateway gateway(provider);
    intelligence::TaskPlanner planner(
        gateway, [context, backend_note](const domain::AgentTask&) {
            std::string text = context;
            if (!text.empty() && text.back() != '\n')
            {
                text += '\n';
            }
            text += "Assistant backend: " + backend_note + '\n';
            return text;
        });
    intelligence::ReasoningCoordinator coordinator(planner, 1);
    const common::Result<domain::AgentPlan> planned =
        coordinator.Plan(task, available_tools);
    if (!planned.ok())
    {
        return planned;
    }
    domain::AgentPlan plan = planned.Value();
    plan.agent_id = Describe().agent_id;
    return common::Result<domain::AgentPlan>::Ok(std::move(plan));
}

common::Result<intelligence::BrainDecision> SettingsAssistantAgent::Decide(
    const intelligence::AssistantConfig& settings,
    const intelligence::BrainRequest& request)
{
    switch (settings.mode)
    {
    case intelligence::AssistantConfig::Mode::LocalModel:
    {
        if (!intelligence::AssistantConfigured(settings))
        {
            return common::Result<intelligence::BrainDecision>::Err(
                MakeError(ErrorCode::Unavailable,
                          "缺少助手服务：请在控制台“设置”中填写本地模型地址和"
                          "模型名称"));
        }
        const common::Result<std::string> key =
            ResolveCredential(settings.credential);
        if (!key.ok())
        {
            return common::Result<intelligence::BrainDecision>::Err(
                MakeError(ErrorCode::Unavailable,
                          "缺少助手服务：本地模型密钥不可用，请在控制台重新"
                          "保存"));
        }
        intelligence::LocalLLMConfig config;
        config.base_url = settings.base_url;
        config.api_key = key.Value();
        config.model = settings.model;
        intelligence::LocalLLM local(std::move(config), m_Transport);
        return PrefixBrainFailure(
            AsDecision(PlanWithModel(local, "本地模型 " + settings.model,
                                     request.task, request.context,
                                     request.tools)),
            "本地模型调用失败：");
    }
    case intelligence::AssistantConfig::Mode::ExternalAgent:
    {
        if (!intelligence::AssistantConfigured(settings))
        {
            return common::Result<intelligence::BrainDecision>::Err(
                MakeError(ErrorCode::Unavailable,
                          "缺少助手服务：请在控制台“设置”中填写外部 Agent "
                          "地址"));
        }
        const common::Result<std::string> token =
            ResolveCredential(settings.credential);
        if (!token.ok())
        {
            return common::Result<intelligence::BrainDecision>::Err(
                MakeError(ErrorCode::Unavailable,
                          "缺少助手服务：外部 Agent 密钥不可用，请在控制台"
                          "重新保存"));
        }
        HttpExternalAgentConfig config;
        config.endpoint = settings.base_url;
        config.bearer_token = token.Value();
        HttpExternalAgentBackend backend(std::move(config), m_Transport);
        const std::string context = request.context;
        agents::ExternalAgentAdapter adapter(
            backend, Describe(), {},
            [context](const domain::AgentTask&) { return context; });
        return PrefixBrainFailure(
            AsDecision(adapter.Plan(request.task, request.tools)),
            "外部 Agent 调用失败：");
    }
    case intelligence::AssistantConfig::Mode::RemoteModel:
    default:
    {
        if (settings.credential.empty())
        {
            return common::Result<intelligence::BrainDecision>::Err(
                MakeError(ErrorCode::Unavailable, kMissingKey));
        }
        if (!intelligence::AssistantConfigured(settings))
        {
            return common::Result<intelligence::BrainDecision>::Err(
                MakeError(ErrorCode::Unavailable,
                          "缺少助手服务：请在控制台“设置”中填写远程模型地址和"
                          "模型名称"));
        }
        const common::Result<std::string> key =
            ResolveCredential(settings.credential);
        if (!key.ok())
        {
            return common::Result<intelligence::BrainDecision>::Err(
                MakeError(ErrorCode::Unavailable,
                          "缺少助手服务：远程模型密钥不可用，请在控制台重新"
                          "保存"));
        }
        intelligence::RemoteLLMConfig config;
        config.base_url = settings.base_url;
        config.model = settings.model;
        config.api_key = key.Value();
        config.timeout_ms = 45000;
        intelligence::RemoteLLM remote(std::move(config), m_Transport);
        return PrefixBrainFailure(
            AsDecision(PlanWithModel(remote, "远程模型 " + settings.model,
                                     request.task, request.context,
                                     request.tools)),
            "远程模型调用失败：");
    }
    }
}

common::Result<domain::AgentPlan> SettingsAssistantAgent::Plan(
    const domain::AgentTask& task,
    const std::vector<domain::ToolDefinition>& available_tools)
{
    intelligence::EngineRequest request;
    request.task = task;
    request.context = m_Context ? m_Context(task) : std::string();
    request.tools = available_tools;

    const common::Result<intelligence::AssistantConfig> loaded =
        intelligence::LoadAssistantConfig(m_RuntimeDir);
    if (!loaded.ok())
    {
        if (loaded.GetError().code != common::ErrorCode::NotFound)
        {
            return common::Result<domain::AgentPlan>::Err(MakeError(
                ErrorCode::Unavailable,
                "读取助手设置失败：" + loaded.GetError().message));
        }
        // No web settings: keep the documented headless environment fallback.
        // It is the same brain/executor composition, just configured from the
        // environment instead of assistant.json.
        intelligence::RemoteLLMConfig environment =
            intelligence::RemoteLLMConfigFromEnvironment();
        if (!intelligence::RemoteLLMConfigured(environment))
        {
            return common::Result<domain::AgentPlan>::Err(
                MakeError(ErrorCode::Unavailable, kMissingService));
        }
        auto remote = std::make_shared<intelligence::RemoteLLM>(
            std::move(environment), m_Transport);
        auto brain = std::make_shared<LambdaBrain>(
            "remote-env",
            [this, remote](const intelligence::BrainRequest& brain_request) {
                return PrefixBrainFailure(
                    AsDecision(PlanWithModel(
                        *remote, "远程模型（环境变量）", brain_request.task,
                        brain_request.context, brain_request.tools)),
                    "远程模型调用失败：");
            });
        intelligence::AssistantEngine engine(
            brain, std::make_shared<intelligence::PendingToolsExecutor>());
        common::Result<intelligence::EngineOutcome> outcome =
            engine.Run(request);
        if (!outcome.ok())
        {
            return common::Result<domain::AgentPlan>::Err(
                outcome.GetError());
        }
        return AsPlan(std::move(outcome.Value()));
    }

    const intelligence::AssistantConfig settings = loaded.Value();
    std::string combination_error;
    if (!intelligence::ValidateAssistantCombination(settings,
                                                    &combination_error))
    {
        return common::Result<domain::AgentPlan>::Err(
            MakeError(ErrorCode::Unavailable, combination_error));
    }

    if (settings.executor == intelligence::AssistantConfig::Executor::ClaudeCode)
    {
        if (!intelligence::AssistantConfigured(settings))
        {
            return common::Result<domain::AgentPlan>::Err(MakeError(
                ErrorCode::Unavailable,
                "缺少助手服务：全权限 Agent 需要远程模型地址、模型名称和 "
                "API Key"));
        }
        const common::Result<std::string> key =
            ResolveCredential(settings.credential);
        if (!key.ok())
        {
            return common::Result<domain::AgentPlan>::Err(MakeError(
                ErrorCode::Unavailable,
                "缺少助手服务：远程模型密钥不可用，请在控制台重新保存"));
        }
        std::string executor_token;
        if (!settings.executor_credential.empty())
        {
            const common::Result<std::string> token =
                ResolveCredential(settings.executor_credential);
            if (!token.ok())
            {
                return common::Result<domain::AgentPlan>::Err(MakeError(
                    ErrorCode::Unavailable,
                    "缺少助手服务：执行器密钥不可用，请在控制台重新保存"));
            }
            executor_token = token.Value();
        }
        HttpExternalAgentConfig config;
        config.endpoint = settings.executor_endpoint.empty()
            ? intelligence::AssistantDefaultExecutorEndpoint()
            : settings.executor_endpoint;
        std::string endpoint_error;
        if (!intelligence::ValidateAssistantBaseUrl(config.endpoint,
                                                    &endpoint_error))
        {
            return common::Result<domain::AgentPlan>::Err(MakeError(
                ErrorCode::InvalidArgument,
                "执行器地址无效：" + endpoint_error));
        }
        if (!intelligence::ValidateAssistantBaseUrl(settings.base_url,
                                                    &endpoint_error))
        {
            return common::Result<domain::AgentPlan>::Err(MakeError(
                ErrorCode::InvalidArgument,
                "远程模型地址无效：" + endpoint_error));
        }
        config.bearer_token = executor_token;
        config.executor_kind = "claude_code";
        config.permission =
            intelligence::AssistantPermissionName(settings.permission);
        config.brain_base_url = settings.base_url;
        config.brain_model = settings.model;
        config.brain_token = key.Value();
        // 0 tells libcurl to apply no overall transfer timeout. A full-agent
        // turn may legitimately render for an arbitrary length of time, so
        // the transport must not fail it on a wall clock. A genuinely stuck
        // turn is ended by restarting the bridge, which this daemon supervises.
        config.timeout_ms = 0;
        auto executor = std::make_shared<FullAgentExecutor>(
            std::move(config), m_Context, m_Transport, m_Stream);
        intelligence::AssistantEngine engine(nullptr, executor);
        common::Result<intelligence::EngineOutcome> outcome =
            engine.Run(request);
        if (!outcome.ok())
        {
            return common::Result<domain::AgentPlan>::Err(
                outcome.GetError());
        }
        return AsPlan(std::move(outcome.Value()));
    }

    auto brain = std::make_shared<LambdaBrain>(
        "settings",
        [this, settings](const intelligence::BrainRequest& brain_request) {
            return Decide(settings, brain_request);
        });
    intelligence::AssistantEngine engine(
        brain, std::make_shared<intelligence::PendingToolsExecutor>());
    common::Result<intelligence::EngineOutcome> outcome = engine.Run(request);
    if (!outcome.ok())
    {
        return common::Result<domain::AgentPlan>::Err(outcome.GetError());
    }
    return AsPlan(std::move(outcome.Value()));
}

std::string SettingsAssistantAgent::Compose(
    const domain::AgentTask&, const domain::AgentPlan& plan,
    const std::vector<domain::ToolResult>& results)
{
    if (!results.empty())
    {
        // A compound plan reports success only when every call confirmed.
        std::string confirmed_message;
        bool saw_failure = false;
        for (const domain::ToolResult& result : results)
        {
            switch (result.status)
            {
            case domain::ToolStatus::Confirmed:
                if (!result.message.empty())
                {
                    confirmed_message = result.message;
                }
                break;
            case domain::ToolStatus::UnknownOutcome:
            case domain::ToolStatus::RecoveryRequired:
                return "操作结果不确定，请确认设备状态。";
            default:
                if (!saw_failure)
                {
                    saw_failure = true;
                    confirmed_message = result.message;
                }
                break;
            }
        }
        if (saw_failure)
        {
            return confirmed_message.empty() ? "操作失败。" : confirmed_message;
        }
        return confirmed_message.empty() ? "已执行。" : confirmed_message;
    }
    return plan.reply.empty() ? "已处理。" : plan.reply;
}

} // namespace klina::daemon
