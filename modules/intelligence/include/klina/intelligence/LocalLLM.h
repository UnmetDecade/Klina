#pragma once

#include <string>

#include "klina/common/Result.h"
#include "klina/intelligence/HttpTransport.h"
#include "klina/intelligence/LLM.h"

namespace klina::intelligence
{

struct LocalLLMConfig
{
    // OpenAI-compatible base URL, e.g. http://127.0.0.1:11434/v1 for Ollama or
    // http://127.0.0.1:8080 for llama.cpp. A bare host is completed to
    // /v1/chat/completions.
    std::string base_url;
    // Optional: Ollama and llama.cpp usually run without a key.
    std::string api_key;
    std::string model;
    int timeout_ms = 60000;
    // The OpenAI-compatible schema accepts `max_tokens`. Turn this off only
    // for a server that rejects the field; the post-response length check
    // still bounds the accepted output either way.
    bool send_max_tokens = true;
};

bool LocalLLMConfigured(const LocalLLMConfig& config);

// Resolves the chat-completions URL for a configured base URL.
std::string ChatCompletionsUrl(const std::string& base_url);

// OpenAI-compatible /chat/completions provider for an offline local model
// (Qwen via Ollama or llama.cpp). The model only sees the planner prompt; it
// receives no credentials, tool handlers or write path of its own.
class LocalLLM final : public ILLMProvider
{
public:
    explicit LocalLLM(LocalLLMConfig config,
                      HttpPostFn transport = CurlHttpPost);

    common::Result<LLMCompletion> Complete(
        const LLMRequest& request) override;

private:
    LocalLLMConfig m_Config;
    HttpPostFn m_Transport;
};

} // namespace klina::intelligence
