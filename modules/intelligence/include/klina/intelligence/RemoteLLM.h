#pragma once

#include <string>

#include "klina/common/Result.h"
#include "klina/intelligence/HttpTransport.h"
#include "klina/intelligence/LLM.h"

namespace klina::intelligence
{

struct RemoteLLMConfig
{
    std::string base_url;
    std::string api_key;
    std::string auth_token;
    std::string model;
    int timeout_ms = 30000;
};

// Reads KLINA_LLM_BASE_URL / KLINA_LLM_MODEL / KLINA_LLM_API_KEY /
// KLINA_LLM_API_KEY_FILE / KLINA_LLM_AUTH_TOKEN, then ANTHROPIC_API_KEY.
// It never reads ANTHROPIC_AUTH_TOKEN implicitly and never logs a secret.
// Defaults: https://api.anthropic.com + claude-opus-5-5, or deepseek-chat when
// the base URL points at DeepSeek.
RemoteLLMConfig RemoteLLMConfigFromEnvironment();

bool RemoteLLMConfigured(const RemoteLLMConfig& config);

// Anthropic-compatible Messages API provider (raw HTTPS via libcurl; C++ has
// no official SDK). It returns the model text unchanged except for stripping a
// markdown code fence, because LLMGateway parses it as a JSON plan.
class RemoteLLM final : public ILLMProvider
{
public:
    // `transport` is injectable so request building and response parsing can
    // be exercised without opening a socket.
    explicit RemoteLLM(RemoteLLMConfig config,
                       HttpPostFn transport = CurlHttpPost);

    common::Result<LLMCompletion> Complete(
        const LLMRequest& request) override;

private:
    RemoteLLMConfig m_Config;
    HttpPostFn m_Transport;
};

} // namespace klina::intelligence
