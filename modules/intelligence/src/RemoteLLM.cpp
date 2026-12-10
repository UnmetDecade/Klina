#include "klina/intelligence/RemoteLLM.h"

#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Utf8.h"
#include "klina/intelligence/HttpTransport.h"

namespace klina::intelligence
{

namespace
{

std::string Environment(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

std::string ReadSecretFile(const std::string& path)
{
    if (path.empty())
    {
        return {};
    }
    struct stat info
    {
    };
    if (::stat(path.c_str(), &info) != 0 || (info.st_mode & 077) != 0)
    {
        return {};
    }
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        return {};
    }
    std::string secret;
    std::getline(input, secret);
    return secret;
}

std::string Trim(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::string StripFence(const std::string& text)
{
    std::string value = Trim(text);
    if (value.rfind("```", 0) == 0)
    {
        const std::size_t newline = value.find('\n');
        if (newline != std::string::npos)
        {
            value = value.substr(newline + 1);
        }
        const std::size_t fence = value.rfind("```");
        if (fence != std::string::npos)
        {
            value = value.substr(0, fence);
        }
        value = Trim(value);
    }
    // Models sometimes wrap JSON in a sentence; keep the outermost object.
    if (!value.empty() && value.front() != '{')
    {
        const std::size_t open = value.find('{');
        const std::size_t close = value.rfind('}');
        if (open != std::string::npos && close != std::string::npos
            && close > open)
        {
            value = value.substr(open, close - open + 1);
        }
    }
    return value;
}

} // namespace

RemoteLLMConfig RemoteLLMConfigFromEnvironment()
{
    RemoteLLMConfig config;
    config.base_url = Environment("KLINA_LLM_BASE_URL");
    if (config.base_url.empty())
    {
        config.base_url = "https://api.anthropic.com";
    }
    while (!config.base_url.empty() && config.base_url.back() == '/')
    {
        config.base_url.pop_back();
    }
    config.model = Environment("KLINA_LLM_MODEL");
    if (config.model.empty())
    {
        config.model = config.base_url.find("deepseek") != std::string::npos
            ? "deepseek-chat"
            : "claude-opus-5-5";
    }
    config.api_key = Environment("KLINA_LLM_API_KEY");
    if (config.api_key.empty())
    {
        config.api_key = ReadSecretFile(Environment("KLINA_LLM_API_KEY_FILE"));
    }
    if (config.api_key.empty())
    {
        config.api_key = Environment("ANTHROPIC_API_KEY");
    }
    config.auth_token = Environment("KLINA_LLM_AUTH_TOKEN");
    return config;
}

bool RemoteLLMConfigured(const RemoteLLMConfig& config)
{
    return !config.api_key.empty() || !config.auth_token.empty();
}

RemoteLLM::RemoteLLM(RemoteLLMConfig config, HttpPostFn transport)
    : m_Config(std::move(config))
    , m_Transport(transport ? std::move(transport) : CurlHttpPost)
{
}

common::Result<LLMCompletion> RemoteLLM::Complete(
    const LLMRequest& request)
{
    if (!RemoteLLMConfigured(m_Config))
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "no LLM API key is configured"));
    }
    common::JsonValue::Object message{
        {"role", common::JsonValue("user")},
        {"content", common::JsonValue(request.prompt)},
    };
    common::JsonValue::Array messages;
    messages.emplace_back(std::move(message));
    const std::size_t max_tokens =
        request.max_output_tokens < 256 ? 256 : request.max_output_tokens;
    common::JsonValue::Object body{
        {"model", common::JsonValue(m_Config.model)},
        {"max_tokens", common::JsonValue(static_cast<std::int64_t>(max_tokens))},
        {"messages", common::JsonValue(std::move(messages))},
    };

    HttpRequest http;
    http.url = m_Config.base_url + "/v1/messages";
    http.body = common::JsonValue(std::move(body)).Dump();
    http.timeout_ms = m_Config.timeout_ms;
    http.headers.emplace_back("content-type", "application/json");
    http.headers.emplace_back("anthropic-version", "2023-06-01");
    http.headers.emplace_back("user-agent", "klina/0.1");
    if (!m_Config.api_key.empty())
    {
        http.headers.emplace_back("x-api-key", m_Config.api_key);
    }
    else if (!m_Config.auth_token.empty())
    {
        http.headers.emplace_back("authorization",
                                  "Bearer " + m_Config.auth_token);
    }

    const common::Result<HttpResponse> response = m_Transport(http);
    if (!response.ok())
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            response.GetError().code,
            "LLM transport failed: " + response.GetError().message));
    }
    common::JsonValue document;
    if (!common::JsonValue::TryParse(response.Value().body, document)
        || !document.IsObject())
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            common::ErrorCode::Unavailable,
            "LLM response is not a JSON object (HTTP "
                + std::to_string(response.Value().status) + ")"));
    }
    const common::JsonValue* error = document.Find("error");
    if (response.Value().status < 200 || response.Value().status >= 300
        || error != nullptr)
    {
        std::string message =
            "LLM HTTP " + std::to_string(response.Value().status);
        if (error != nullptr && error->IsObject())
        {
            const std::string detail =
                error->StringOr("message", std::string());
            if (!detail.empty())
            {
                message += ": " + common::Utf8Prefix(detail, 300);
            }
        }
        return common::Result<LLMCompletion>::Err(
            common::MakeError(common::ErrorCode::Unavailable, message));
    }
    const std::string stop_reason =
        document.StringOr("stop_reason", std::string());
    if (stop_reason == "refusal")
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "the model declined this request"));
    }
    const common::JsonValue* content = document.Find("content");
    std::string text;
    if (content != nullptr && content->IsArray())
    {
        for (const common::JsonValue& block : content->Items())
        {
            if (block.IsObject()
                && block.StringOr("type", std::string()) == "text")
            {
                text += block.StringOr("text", std::string());
            }
        }
    }
    text = StripFence(text);
    if (text.empty())
    {
        return common::Result<LLMCompletion>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "LLM returned no text"));
    }
    LLMCompletion completion;
    completion.text = std::move(text);
    completion.usage.model = m_Config.model;
    completion.usage.provider = "anthropic";
    const common::JsonValue* usage = document.Find("usage");
    if (usage != nullptr && usage->IsObject())
    {
        const common::JsonValue* input = usage->Find("input_tokens");
        if (input != nullptr && input->IsNumber())
        {
            completion.usage.input_known = true;
            completion.usage.input_tokens =
                static_cast<std::size_t>(input->AsInt(0));
        }
        const common::JsonValue* output = usage->Find("output_tokens");
        if (output != nullptr && output->IsNumber())
        {
            completion.usage.output_known = true;
            completion.usage.output_tokens =
                static_cast<std::size_t>(output->AsInt(0));
        }
        // Cache counters are optional and provider-specific; absence is
        // Unknown, never 0.
        const common::JsonValue* cache_read =
            usage->Find("cache_read_input_tokens");
        if (cache_read != nullptr && cache_read->IsNumber())
        {
            completion.usage.cache_read_known = true;
            completion.usage.cache_read_tokens =
                static_cast<std::size_t>(cache_read->AsInt(0));
        }
        const common::JsonValue* cache_write =
            usage->Find("cache_creation_input_tokens");
        if (cache_write != nullptr && cache_write->IsNumber())
        {
            completion.usage.cache_write_known = true;
            completion.usage.cache_write_tokens =
                static_cast<std::size_t>(cache_write->AsInt(0));
        }
        if (completion.usage.input_known || completion.usage.output_known)
        {
            completion.usage.source = UsageSource::Provider;
        }
    }
    return common::Result<LLMCompletion>::Ok(std::move(completion));
}

} // namespace klina::intelligence
