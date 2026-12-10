#include "doctest.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "klina/intelligence/AssistantEngine.h"
#include "klina/intelligence/LocalLLM.h"
#include "klina/intelligence/RemoteLLM.h"

using klina::intelligence::AssistantEngine;
using klina::intelligence::BrainDecision;
using klina::intelligence::BrainRequest;
using klina::intelligence::EngineLimits;
using klina::intelligence::EngineOutcome;
using klina::intelligence::EngineRequest;
using klina::intelligence::EngineStopReason;
using klina::intelligence::ExecutorRequest;
using klina::intelligence::ExecutorResult;
using klina::intelligence::HttpRequest;
using klina::intelligence::HttpResponse;
using klina::intelligence::IAgentExecutor;
using klina::intelligence::IAssistantBrain;
using klina::intelligence::LLMCompletion;
using klina::intelligence::LLMRequest;
using klina::intelligence::LocalLLM;
using klina::intelligence::LocalLLMConfig;
using klina::intelligence::RemoteLLM;
using klina::intelligence::RemoteLLMConfig;
using klina::intelligence::TokenUsage;
using klina::intelligence::UsageSource;

namespace
{

HttpResponse JsonResponse(int status, std::string body)
{
    HttpResponse response;
    response.status = status;
    response.body = std::move(body);
    return response;
}

class StaticBrain final : public IAssistantBrain
{
public:
    explicit StaticBrain(TokenUsage usage) : m_Usage(std::move(usage)) {}

    std::string Name() const override { return "static"; }

    klina::common::Result<BrainDecision> Think(
        const BrainRequest&) override
    {
        BrainDecision decision;
        decision.reply = "reply-" + std::to_string(m_Count);
        decision.done = false;
        klina::domain::PlannedToolCall call;
        call.tool_id = "home.turn_on";
        decision.actions.push_back(std::move(call));
        decision.usage = m_Usage;
        ++m_Count;
        return klina::common::Result<BrainDecision>::Ok(std::move(decision));
    }

    int Count() const { return m_Count; }

private:
    TokenUsage m_Usage;
    int m_Count = 0;
};

class PerformingExecutor final : public IAgentExecutor
{
public:
    std::string Name() const override { return "performing"; }
    bool FullPermissions() const override { return true; }

    klina::common::Result<ExecutorResult> Execute(
        const ExecutorRequest& request) override
    {
        ExecutorResult result;
        result.reply = request.decision.reply;
        result.performed = true;
        result.done = false;
        result.observations = {"step done"};
        return klina::common::Result<ExecutorResult>::Ok(std::move(result));
    }
};

TokenUsage ProviderUsage(std::size_t input, std::size_t output)
{
    TokenUsage usage;
    usage.source = UsageSource::Provider;
    usage.input_known = true;
    usage.input_tokens = input;
    usage.output_known = true;
    usage.output_tokens = output;
    return usage;
}

} // namespace

TEST_CASE("Local LLM maps max_output_tokens and keeps provider usage")
{
    std::string captured_body;
    int captured_timeout = 0;
    LocalLLMConfig config;
    config.base_url = "http://127.0.0.1:11434/v1";
    config.model = "qwen";
    LocalLLM provider(
        config,
        [&](const HttpRequest& request) {
            captured_body = request.body;
            captured_timeout = request.timeout_ms;
            return klina::common::Result<HttpResponse>::Ok(JsonResponse(
                200,
                R"({"choices":[{"message":{"content":"hi"}}],)"
                R"("usage":{"prompt_tokens":7,"completion_tokens":3,)"
                R"("total_tokens":10}})"));
        });

    LLMRequest request;
    request.prompt = "hello";
    request.max_output_tokens = 512;
    const auto completion = provider.Complete(request);
    REQUIRE(completion.ok());
    CHECK(completion.Value().text == "hi");
    CHECK(captured_timeout == config.timeout_ms);
    // The compatible endpoint accepts max_tokens; the native Ollama
    // options.num_predict field must not be mixed in.
    CHECK(captured_body.find("\"max_tokens\":512") != std::string::npos);
    CHECK(captured_body.find("num_predict") == std::string::npos);

    const TokenUsage& usage = completion.Value().usage;
    CHECK(usage.source == UsageSource::Provider);
    CHECK(usage.input_known);
    CHECK(usage.input_tokens == 7);
    CHECK(usage.output_known);
    CHECK(usage.output_tokens == 3);
    CHECK(usage.total_known);
    CHECK(usage.total_tokens == 10);
    CHECK_FALSE(usage.cache_read_known);
    CHECK(usage.model == "qwen");
    CHECK(usage.provider == "local");
}

TEST_CASE("Local LLM without usage reports an estimate, never zero")
{
    LocalLLMConfig config;
    config.base_url = "http://127.0.0.1:8080";
    config.model = "local";
    LocalLLM provider(
        config,
        [](const HttpRequest&) {
            return klina::common::Result<HttpResponse>::Ok(JsonResponse(
                200, R"({"choices":[{"message":{"content":"abcdefgh"}}]})"));
        });

    LLMRequest request;
    request.prompt = "0123456789";
    const auto completion = provider.Complete(request);
    REQUIRE(completion.ok());
    const TokenUsage& usage = completion.Value().usage;
    CHECK(usage.source == UsageSource::Estimated);
    CHECK(usage.Known());
    CHECK(usage.input_known);
    CHECK(usage.output_known);
    CHECK(usage.input_tokens == request.prompt.size() / 4);
    CHECK(usage.total_known == false);
}

TEST_CASE("Remote LLM records cache counters when the provider sends them")
{
    RemoteLLMConfig config;
    config.base_url = "https://api.anthropic.com";
    config.model = "claude-opus-5-5";
    // Only the injected transport sees this; no request leaves the process.
    config.api_key = "test-key";
    RemoteLLM provider(
        config,
        [](const HttpRequest&) {
            return klina::common::Result<HttpResponse>::Ok(JsonResponse(
                200,
                R"({"content":[{"type":"text","text":"ok"}],)"
                R"("usage":{"input_tokens":11,"output_tokens":4,)"
                R"("cache_read_input_tokens":2}})"));
        });

    const auto completion = provider.Complete(LLMRequest{"p", 64});
    REQUIRE(completion.ok());
    const TokenUsage& usage = completion.Value().usage;
    CHECK(usage.source == UsageSource::Provider);
    CHECK(usage.input_tokens == 11);
    CHECK(usage.output_tokens == 4);
    CHECK(usage.cache_read_known);
    CHECK(usage.cache_read_tokens == 2);
    CHECK_FALSE(usage.cache_write_known);
    CHECK(usage.provider == "anthropic");
}

TEST_CASE("Assistant engine stops on the iteration bound with a structured reason")
{
    EngineLimits limits;
    limits.max_model_iterations = 3;
    limits.max_tool_calls = 0;
    limits.max_total_tokens = 0;
    limits.wall_clock_budget = std::chrono::milliseconds(0);

    auto brain = std::make_shared<StaticBrain>(ProviderUsage(10, 5));
    auto executor = std::make_shared<PerformingExecutor>();
    AssistantEngine engine(brain, executor, limits);

    EngineRequest request;
    const auto outcome = engine.Run(request);
    REQUIRE(outcome.ok());
    CHECK(outcome.Value().stop_reason
          == EngineStopReason::ModelIterationLimit);
    CHECK(brain->Count() == 3);
    // The last successful round is returned, not discarded.
    CHECK(outcome.Value().reply == "reply-2");
    CHECK(outcome.Value().performed);
    CHECK(outcome.Value().usage.source == UsageSource::Provider);
    CHECK(outcome.Value().usage.input_tokens == 30);
    CHECK(outcome.Value().usage.output_tokens == 15);
}

TEST_CASE("Assistant engine stops on the token and tool-call bounds")
{
    {
        EngineLimits limits;
        limits.max_model_iterations = 10;
        limits.max_tool_calls = 0;
        limits.max_total_tokens = 16;
        limits.wall_clock_budget = std::chrono::milliseconds(0);
        auto brain = std::make_shared<StaticBrain>(ProviderUsage(10, 5));
        AssistantEngine engine(brain,
                               std::make_shared<PerformingExecutor>(), limits);
        const auto outcome = engine.Run(EngineRequest{});
        REQUIRE(outcome.ok());
        CHECK(outcome.Value().stop_reason == EngineStopReason::TokenLimit);
        CHECK(brain->Count() == 2);
    }
    {
        EngineLimits limits;
        limits.max_model_iterations = 10;
        limits.max_tool_calls = 2;
        limits.max_total_tokens = 0;
        limits.wall_clock_budget = std::chrono::milliseconds(0);
        auto brain = std::make_shared<StaticBrain>(ProviderUsage(1, 1));
        AssistantEngine engine(brain,
                               std::make_shared<PerformingExecutor>(), limits);
        const auto outcome = engine.Run(EngineRequest{});
        REQUIRE(outcome.ok());
        CHECK(outcome.Value().stop_reason == EngineStopReason::ToolCallLimit);
        CHECK(brain->Count() == 2);
    }
}
