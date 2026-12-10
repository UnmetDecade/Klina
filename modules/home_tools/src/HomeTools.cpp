#include "klina/home_tools/HomeTools.h"

#include <charconv>
#include <memory>
#include <optional>
#include <string>
#include <system_error>

namespace klina::home_tools
{

namespace
{

constexpr const char* kTurnOn = "home.turn_on";
constexpr const char* kTurnOff = "home.turn_off";
constexpr const char* kSetBrightness = "home.set_brightness";
constexpr const char* kSetTemperature = "home.set_temperature";

std::optional<std::string> DeviceIdArgument(const domain::ToolCall& call)
{
    const auto it = call.arguments.find("device_id");
    if (it == call.arguments.end() || it->second.empty())
    {
        return std::nullopt;
    }
    return it->second;
}

std::optional<int> ParseBrightness(const std::string& text)
{
    int value = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end)
    {
        return std::nullopt;
    }
    if (value < 0 || value > 100)
    {
        return std::nullopt;
    }
    return value;
}

std::optional<int> ParseTemperature(const std::string& text)
{
    int value = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end)
    {
        return std::nullopt;
    }
    // The simulator's climate devices accept 16..30 C; a set point outside
    // that band is a schema error, not something to clamp silently.
    if (value < 16 || value > 30)
    {
        return std::nullopt;
    }
    return value;
}

domain::ToolExecution Failure(const domain::ToolCall& call,
                              const std::string& message,
                              domain::FailureClass failure)
{
    domain::ToolExecution execution;
    execution.result.tool_call_id = call.tool_call_id;
    execution.result.status = domain::ToolStatus::Failed;
    execution.result.message = message;
    execution.result.detail = domain::FailureClassName(failure);
    execution.result.verified = false;
    execution.failure = failure;
    execution.bytes_written = false;
    // The simulator rejects before mutating state, so the attempt is provably
    // unsent. A real adapter must only make this claim with equivalent proof.
    execution.provably_unsent = true;
    execution.evidence_kind = "simulator_gateway_rejected_before_write";
    return execution;
}

domain::ToolExecution Success(const domain::ToolCall& call,
                              const home::DeviceState& state,
                              const std::string& message)
{
    domain::ToolExecution execution;
    execution.result.tool_call_id = call.tool_call_id;
    execution.result.status = domain::ToolStatus::Confirmed;
    execution.result.message = message;
    execution.result.detail =
        "power=" + std::string(state.power ? "on" : "off")
        + " brightness=" + std::to_string(state.brightness);
    if (state.target_temperature > 0)
    {
        execution.result.detail +=
            " target_temperature=" + std::to_string(state.target_temperature);
    }
    execution.result.verified = true;
    execution.bytes_written = true;
    execution.provably_unsent = false;
    execution.evidence_kind = "simulator_state_applied";
    return execution;
}

// Uses the evidence reported by the gateway. A real gateway can therefore
// produce UnknownOutcome; the simulator keeps its proven-unsent failure.
domain::ToolExecution FromOutcome(const domain::ToolCall& call,
                                  const home::HomeWriteOutcome& outcome,
                                  const std::string& message)
{
    if (outcome.ok())
    {
        domain::ToolExecution execution =
            Success(call, outcome.Value(), message);
        execution.evidence_kind = outcome.evidence_kind.empty()
            ? "gateway_state_applied"
            : outcome.evidence_kind;
        return execution;
    }

    domain::ToolExecution execution;
    execution.result.tool_call_id = call.tool_call_id;
    execution.result.status = outcome.bytes_written
        ? domain::ToolStatus::UnknownOutcome
        : domain::ToolStatus::Failed;
    execution.result.message = message;
    execution.result.detail = outcome.error.message;
    execution.result.verified = false;
    execution.failure = outcome.failure;
    execution.bytes_written = outcome.bytes_written;
    execution.provably_unsent =
        outcome.provably_unsent && !outcome.bytes_written;
    execution.evidence_kind = outcome.evidence_kind.empty()
        ? "gateway_failure_without_evidence"
        : outcome.evidence_kind;
    return execution;
}

class PowerTool final : public domain::IToolHandler
{
public:
    PowerTool(std::shared_ptr<home::IHomeGateway> gateway, bool on)
        : m_Gateway(std::move(gateway))
        , m_On(on)
    {
    }

    std::optional<std::string> Validate(
        const domain::ToolCall& call) const override
    {
        if (!DeviceIdArgument(call).has_value())
        {
            return "device_id is required";
        }
        return std::nullopt;
    }

    domain::ToolExecution Execute(const domain::ToolCall& call,
                                  const domain::Principal&,
                                  const domain::TaskContext& context) override
    {
        const std::optional<std::string> device_id =
            DeviceIdArgument(call);
        if (!device_id.has_value())
        {
            return Failure(call, "设备参数无效。",
                           domain::FailureClass::SchemaInvalid);
        }

        const home::HomeWriteOutcome result = m_Gateway->SetPower(
            domain::DeviceId(*device_id), m_On,
            context.cancellation.get());
        if (!result.ok())
        {
            return FromOutcome(call, result, "抱歉，设备没有响应。");
        }

        const std::string message =
            m_On ? result.Value().name + "已打开。"
                 : result.Value().name + "已关闭。";
        return FromOutcome(call, result, message);
    }

private:
    std::shared_ptr<home::IHomeGateway> m_Gateway;
    bool m_On;
};

class BrightnessTool final : public domain::IToolHandler
{
public:
    explicit BrightnessTool(std::shared_ptr<home::IHomeGateway> gateway)
        : m_Gateway(std::move(gateway))
    {
    }

    std::optional<std::string> Validate(
        const domain::ToolCall& call) const override
    {
        if (!DeviceIdArgument(call).has_value())
        {
            return "device_id is required";
        }
        const auto it = call.arguments.find("brightness");
        if (it == call.arguments.end() || !ParseBrightness(it->second))
        {
            return "brightness must be an integer within 0..100";
        }
        return std::nullopt;
    }

    domain::ToolExecution Execute(const domain::ToolCall& call,
                                  const domain::Principal&,
                                  const domain::TaskContext& context) override
    {
        const std::optional<std::string> device_id =
            DeviceIdArgument(call);
        const auto brightness_it = call.arguments.find("brightness");
        const std::optional<int> brightness =
            brightness_it == call.arguments.end()
                ? std::nullopt
                : ParseBrightness(brightness_it->second);
        if (!device_id.has_value() || !brightness.has_value())
        {
            return Failure(call, "亮度参数无效。",
                           domain::FailureClass::SchemaInvalid);
        }

        const home::HomeWriteOutcome result = m_Gateway->SetBrightness(
            domain::DeviceId(*device_id), *brightness,
            context.cancellation.get());
        if (!result.ok())
        {
            return FromOutcome(call, result, "抱歉，设备没有响应。");
        }

        return FromOutcome(call, result,
                           result.Value().name + "已调到 "
                               + std::to_string(result.Value().brightness)
                               + "%。");
    }

private:
    std::shared_ptr<home::IHomeGateway> m_Gateway;
};

class TemperatureTool final : public domain::IToolHandler
{
public:
    explicit TemperatureTool(std::shared_ptr<home::IHomeGateway> gateway)
        : m_Gateway(std::move(gateway))
    {
    }

    std::optional<std::string> Validate(
        const domain::ToolCall& call) const override
    {
        if (!DeviceIdArgument(call).has_value())
        {
            return "device_id is required";
        }
        const auto it = call.arguments.find("temperature");
        if (it == call.arguments.end() || !ParseTemperature(it->second))
        {
            return "temperature must be an integer within 16..30";
        }
        return std::nullopt;
    }

    domain::ToolExecution Execute(const domain::ToolCall& call,
                                  const domain::Principal&,
                                  const domain::TaskContext&) override
    {
        const std::optional<std::string> device_id =
            DeviceIdArgument(call);
        const auto temperature_it = call.arguments.find("temperature");
        const std::optional<int> temperature =
            temperature_it == call.arguments.end()
                ? std::nullopt
                : ParseTemperature(temperature_it->second);
        if (!device_id.has_value() || !temperature.has_value())
        {
            return Failure(call, "温度参数无效。",
                           domain::FailureClass::SchemaInvalid);
        }

        const home::HomeWriteOutcome result =
            m_Gateway->SetTargetTemperature(domain::DeviceId(*device_id),
                                            *temperature);
        if (!result.ok())
        {
            return FromOutcome(call, result, "抱歉，设备没有响应。");
        }

        return FromOutcome(call, result,
                           result.Value().name + "已设为 "
                               + std::to_string(
                                     result.Value().target_temperature)
                               + "°C。");
    }

private:
    std::shared_ptr<home::IHomeGateway> m_Gateway;
};

domain::ToolDefinition Definition(const char* tool_id,
                                  domain::RiskLevel risk)
{
    domain::ToolDefinition definition;
    definition.tool_id = tool_id;
    definition.schema_version = "home.v1";
    definition.risk = risk;
    definition.retryable = true;
    definition.retryable_failures = {
        domain::FailureClass::ConnectionFailed,
        domain::FailureClass::SendBeforeWrite,
    };
    definition.timeout = std::chrono::milliseconds(2000);
    return definition;
}

} // namespace

std::vector<domain::RegisteredTool> CreateHomeTools(
    std::shared_ptr<home::IHomeGateway> gateway)
{
    std::vector<domain::RegisteredTool> tools;
    tools.push_back({Definition(kTurnOn, domain::RiskLevel::L1),
                     std::make_shared<PowerTool>(gateway, true)});
    tools.push_back({Definition(kTurnOff, domain::RiskLevel::L1),
                     std::make_shared<PowerTool>(gateway, false)});
    tools.push_back({Definition(kSetBrightness, domain::RiskLevel::L2),
                     std::make_shared<BrightnessTool>(gateway)});
    tools.push_back({Definition(kSetTemperature, domain::RiskLevel::L2),
                     std::make_shared<TemperatureTool>(gateway)});
    return tools;
}

} // namespace klina::home_tools
