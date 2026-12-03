#include "klina/intelligence/LocalLLM.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Utf8.h"

namespace klina::intelligence
{

namespace
{

bool EndsWith(const std::string& text, const std::string& suffix)
{
    return text.size() >= suffix.size()
        && text.compare(text.size() - suffix.size(), suffix.size(), suffix)
            == 0;
}

std::string TrimTrailingSlashes(std::string url)
{
    while (!url.empty() && url.back() == '/')
    {
        url.pop_back();
    }
    return url;
}

} // namespace

bool LocalLLMConfigured(const LocalLLMConfig& config)
{
    return !config.base_url.empty() && !config.model.empty();
}

std::string ChatCompletionsUrl(const std::string& base_url)
{
    std::string base = TrimTrailingSlashes(base_url);
    if (EndsWith(base, "/chat/completions"))
    {
        return base;
    }
    if (EndsWith(base, "/v1"))
    {
        return base + "/chat/completions";
    }
    return base + "/v1/chat/completions";
}

LocalLLM::LocalLLM(LocalLLMConfig config, HttpPostFn transport)
    : m_Config(std::move(config))
    , m_Transport(transport ? std::move(transport) : CurlHttpPost)
{
}

common::Result<LLMCompletion> LocalLLM::Complete(const LLMRequest& request)
{
    if (!LocalLLMConfigured(m_Config))
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "本地模型地址或模型名称为空"));
    }
    common::JsonValue::Object message{
        {"role", common::JsonValue("user")},
        {"content", common::JsonValue(request.prompt)},
    };
    common::JsonValue::Array messages;
    messages.emplace_back(std::move(message));
    common::JsonValue::Object body{
        {"model", common::JsonValue(m_Config.model)},
        {"messages", common::JsonValue(std::move(messages))},
        {"temperature", common::JsonValue(0.0)},
        {"stream", common::JsonValue(false)},
    };

    HttpRequest http;
    http.url = ChatCompletionsUrl(m_Config.base_url);
    http.body = common::JsonValue(std::move(body)).Dump();
    http.timeout_ms = m_Config.timeout_ms;
    http.headers.emplace_back("content-type", "application/json");
    http.headers.emplace_back("user-agent", "klina/0.1");
    if (!m_Config.api_key.empty())
    {
        http.headers.emplace_back("authorization",
                                  "Bearer " + m_Config.api_key);
    }

    const common::Result<HttpResponse> response = m_Transport(http);
    if (!response.ok())
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            response.GetError().code,
            "本地模型请求失败：" + response.GetError().message));
    }
    common::JsonValue document;
    if (!common::JsonValue::TryParse(response.Value().body, document)
        || !document.IsObject())
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "本地模型返回的不是 JSON 对象（HTTP "
                + std::to_string(response.Value().status) + "）"));
    }
    if (response.Value().status < 200 || response.Value().status >= 300)
    {
        std::string message =
            "本地模型 HTTP " + std::to_string(response.Value().status);
        const common::JsonValue* error = document.Find("error");
        if (error != nullptr)
        {
            std::string detail;
            if (error->IsObject())
            {
                detail = error->StringOr("message", std::string());
            }
            else if (error->IsString())
            {
                detail = error->AsString();
            }
            if (!detail.empty())
            {
                message += "：" + common::Utf8Prefix(detail, 300);
            }
        }
        return common::Result<LLMCompletion>::Err(
            common::MakeError(common::ErrorCode::Unavailable, message));
    }
    const common::JsonValue* choices = document.Find("choices");
    std::string text;
    if (choices != nullptr && choices->IsArray() && !choices->Items().empty())
    {
        const common::JsonValue& choice = choices->Items().front();
        if (choice.IsObject())
        {
            const common::JsonValue* message = choice.Find("message");
            if (message != nullptr && message->IsObject())
            {
                text = message->StringOr("content", std::string());
            }
        }
    }
    if (text.empty())
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "本地模型没有返回文本（确认模型已下载并支持 chat completions）"));
    }
    LLMCompletion completion;
    completion.text = std::move(text);
    const common::JsonValue* usage = document.Find("usage");
    if (usage != nullptr && usage->IsObject())
    {
        completion.tokens_used = static_cast<std::size_t>(
            usage->IntOr("total_tokens", 0));
    }
    if (completion.tokens_used == 0)
    {
        completion.tokens_used =
            request.prompt.size() / 4 + completion.text.size() / 4;
    }
    return common::Result<LLMCompletion>::Ok(std::move(completion));
}

} // namespace klina::intelligence
