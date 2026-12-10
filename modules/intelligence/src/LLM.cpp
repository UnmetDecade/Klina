#include "klina/intelligence/LLM.h"

#include <utility>

#include "klina/common/Json.h"

namespace klina::intelligence
{

namespace
{

constexpr std::size_t kMaxReply = 4096;
constexpr std::size_t kMaxRationale = 1024;
constexpr std::size_t kMaxToolId = 128;
constexpr std::size_t kMaxArguments = 16;
constexpr std::size_t kMaxArgumentKey = 128;
constexpr std::size_t kMaxArgumentValue = 2048;

} // namespace

LLMGateway::LLMGateway(ILLMProvider& provider, LLMConfig config)
    : m_Provider(provider)
    , m_Config(config)
{
}

common::Result<PlanProposal> LLMGateway::Parse(const std::string& text) const
{
    if (text.size() > m_Config.max_output_chars)
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "model output exceeds the size limit"));
    }
    common::JsonValue value;
    if (!common::JsonValue::TryParse(text, value) || !value.IsObject())
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "model output is not a JSON object"));
    }

    PlanProposal proposal;
    proposal.reply = value.StringOr("reply", "");
    proposal.rationale = value.StringOr("rationale", "");
    if (proposal.reply.size() > kMaxReply
        || proposal.rationale.size() > kMaxRationale)
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "model reply exceeds the size limit"));
    }

    // presentation is an optional additive key. A malformed or
    // oversized value is dropped instead of failing the whole proposal, so a
    // bad scene plan can never cost the user the reply.
    const common::JsonValue* presentation = value.Find("presentation");
    if (presentation != nullptr && presentation->IsObject())
    {
        std::string serialized = presentation->Dump();
        if (serialized.size() <= m_Config.max_presentation_chars)
        {
            proposal.presentation = std::move(serialized);
        }
    }

    const common::JsonValue* calls = value.Find("calls");
    if (calls == nullptr)
    {
        return common::Result<PlanProposal>::Ok(std::move(proposal));
    }
    if (!calls->IsArray())
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "model calls must be an array"));
    }
    if (calls->Items().size() > m_Config.max_calls)
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "model proposed too many tool calls"));
    }
    for (const common::JsonValue& item : calls->Items())
    {
        if (!item.IsObject())
        {
            return common::Result<PlanProposal>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "each model call must be an object"));
        }
        const std::string tool_id = item.StringOr("tool_id", "");
        if (tool_id.empty() || tool_id.size() > kMaxToolId)
        {
            return common::Result<PlanProposal>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "model call has an invalid tool id"));
        }
        const common::JsonValue* arguments = item.Find("arguments");
        if (arguments == nullptr || !arguments->IsObject())
        {
            return common::Result<PlanProposal>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "model call arguments must be an object"));
        }
        if (arguments->Members().size() > kMaxArguments)
        {
            return common::Result<PlanProposal>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "model call has too many arguments"));
        }
        domain::PlannedToolCall call;
        call.tool_id = tool_id;
        for (const auto& entry : arguments->Members())
        {
            if (entry.first.empty() || entry.first.size() > kMaxArgumentKey
                || !entry.second.IsString()
                || entry.second.AsString().size() > kMaxArgumentValue)
            {
                return common::Result<PlanProposal>::Err(common::MakeError(
                    common::ErrorCode::InvalidArgument,
                    "model call arguments must be bounded strings"));
            }
            call.arguments.emplace(entry.first, entry.second.AsString());
        }
        proposal.calls.push_back(std::move(call));
    }
    return common::Result<PlanProposal>::Ok(std::move(proposal));
}

common::Result<PlanProposal> LLMGateway::Propose(const std::string& prompt)
{
    if (prompt.empty())
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "prompt is empty"));
    }
    if (prompt.size() > m_Config.max_prompt_chars)
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "prompt exceeds the size limit"));
    }
    LLMRequest request;
    request.prompt = prompt;
    request.max_output_tokens = m_Config.max_output_tokens;
    const common::Result<LLMCompletion> completion =
        m_Provider.Complete(request);
    if (!completion.ok())
    {
        return common::Result<PlanProposal>::Err(completion.GetError());
    }
    // Unknown usage is not zero usage: when the provider reported nothing
    // (and no estimate exists) the budget check cannot fire. The byte-length
    // check below still bounds the response.
    const TokenUsage& usage = completion.Value().usage;
    if (usage.Known() && usage.KnownTotal() > m_Config.max_tokens_per_turn)
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "model token budget exceeded"));
    }
    if (completion.Value().text.empty())
    {
        return common::Result<PlanProposal>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "model returned no text"));
    }
    common::Result<PlanProposal> parsed =
        Parse(completion.Value().text);
    if (parsed.ok())
    {
        // Usage describes the call, even when its output was later rejected
        // by the parser; only a successful proposal carries it forward.
        parsed.Value().usage = completion.Value().usage;
    }
    return parsed;
}

} // namespace klina::intelligence
