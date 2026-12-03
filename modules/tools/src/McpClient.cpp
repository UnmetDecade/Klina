#include "klina/tools/McpClient.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Utf8.h"

namespace klina::tools
{

namespace
{

using common::ErrorCode;
using common::MakeError;

bool IsValidRemoteName(const std::string& name, std::size_t max_chars)
{
    if (name.empty() || name.size() > max_chars)
    {
        return false;
    }
    for (unsigned char c : name)
    {
        if (!std::isalnum(c) && c != '_' && c != '-' && c != '.')
        {
            return false;
        }
    }
    return true;
}

std::string Bound(std::string text, std::size_t limit)
{
    if (text.size() > limit)
    {
        text = common::Utf8Prefix(text, limit);
        text += "…";
    }
    return text;
}

// One MCP tool exposed to the executor. It can only call its own remote tool;
// the transport holds the connection and any credentials.
class McpToolHandler final : public domain::IToolHandler
{
public:
    McpToolHandler(IMcpTransport& transport, std::string remote_name,
                   McpClientConfig config)
        : m_Transport(transport)
        , m_RemoteName(std::move(remote_name))
        , m_Config(std::move(config))
    {
    }

    std::optional<std::string> Validate(
        const domain::ToolCall& call) const override
    {
        if (call.arguments.size() > 64)
        {
            return "MCP call has too many arguments";
        }
        std::size_t total = 0;
        for (const auto& argument : call.arguments)
        {
            if (argument.first.empty()
                || argument.first.size() > m_Config.max_argument_chars
                || argument.second.size() > m_Config.max_argument_chars)
            {
                return "MCP argument is missing or too large";
            }
            total += argument.first.size() + argument.second.size();
        }
        if (total > m_Config.max_total_argument_chars)
        {
            return "MCP arguments exceed the call budget";
        }
        return std::nullopt;
    }

    domain::ToolExecution Execute(const domain::ToolCall& call,
                                  const domain::Principal&,
                                  const domain::TaskContext&) override
    {
        common::JsonValue::Object object;
        for (const auto& argument : call.arguments)
        {
            object.emplace(argument.first, common::JsonValue(argument.second));
        }
        const std::string arguments = common::JsonValue(std::move(object)).Dump();

        domain::ToolExecution execution;
        const common::Result<McpCallResult> result =
            m_Transport.CallTool(m_RemoteName, arguments);
        if (!result.ok())
        {
            // The transport could not prove the remote outcome. Never retry.
            execution.result.status = domain::ToolStatus::UnknownOutcome;
            execution.result.message = "MCP 调用结果未知，未自动重试。";
            execution.result.detail =
                Bound(result.GetError().message, m_Config.max_output_chars);
            execution.failure = domain::FailureClass::TransportUnknown;
            execution.bytes_written = false;
            execution.provably_unsent = false;
            return execution;
        }

        const McpCallResult& value = result.Value();
        if (!value.delivered)
        {
            execution.result.status = domain::ToolStatus::UnknownOutcome;
            execution.result.message = "MCP 调用结果未知，未自动重试。";
            execution.result.detail =
                Bound(value.error, m_Config.max_output_chars);
            execution.failure = domain::FailureClass::TransportUnknown;
            return execution;
        }
        if (!value.success)
        {
            execution.result.status = domain::ToolStatus::Failed;
            const std::string detail = value.error.empty() ? value.text
                                                           : value.error;
            execution.result.message = "MCP 工具拒绝了该调用。";
            execution.result.detail =
                Bound(detail, m_Config.max_output_chars);
            execution.failure = domain::FailureClass::DeviceRejected;
            execution.bytes_written = true;
            return execution;
        }

        execution.result.status = domain::ToolStatus::Confirmed;
        execution.result.message =
            Bound(value.text, m_Config.max_output_chars);
        execution.failure = domain::FailureClass::None;
        execution.bytes_written = true;
        return execution;
    }

private:
    IMcpTransport& m_Transport;
    std::string m_RemoteName;
    McpClientConfig m_Config;
};

} // namespace

McpToolProvider::McpToolProvider(IMcpTransport& transport,
                                 McpClientConfig config)
    : m_Transport(transport)
    , m_Config(std::move(config))
{
}

common::Result<std::vector<domain::RegisteredTool>> McpToolProvider::Discover()
{
    if (m_Config.tool_prefix.empty())
    {
        return common::Result<std::vector<domain::RegisteredTool>>::Err(
            MakeError(ErrorCode::InvalidArgument,
                      "MCP tool prefix is required"));
    }
    if (m_Config.grants.empty())
    {
        // Default: MCP exposes nothing. The daemon must opt in explicitly.
        return common::Result<std::vector<domain::RegisteredTool>>::Ok({});
    }

    const common::Result<std::vector<McpToolDescriptor>> listed =
        m_Transport.ListTools();
    if (!listed.ok())
    {
        return common::Result<std::vector<domain::RegisteredTool>>::Err(
            listed.GetError());
    }
    if (listed.Value().size() > m_Config.max_tools)
    {
        return common::Result<std::vector<domain::RegisteredTool>>::Err(
            MakeError(ErrorCode::InvalidArgument,
                      "MCP server advertises too many tools"));
    }

    std::map<std::string, McpToolDescriptor> offered;
    for (const McpToolDescriptor& descriptor : listed.Value())
    {
        if (!IsValidRemoteName(descriptor.name, m_Config.max_name_chars))
        {
            return common::Result<std::vector<domain::RegisteredTool>>::Err(
                MakeError(ErrorCode::SchemaViolation,
                          "MCP server offered an invalid tool name"));
        }
        if (descriptor.input_schema_json.size() > m_Config.max_schema_chars)
        {
            return common::Result<std::vector<domain::RegisteredTool>>::Err(
                MakeError(ErrorCode::SchemaViolation,
                          "MCP tool schema is too large"));
        }
        if (!offered.emplace(descriptor.name, descriptor).second)
        {
            return common::Result<std::vector<domain::RegisteredTool>>::Err(
                MakeError(ErrorCode::Conflict,
                          "MCP server offered a duplicate tool"));
        }
    }

    std::vector<domain::RegisteredTool> tools;
    std::set<std::string> granted;
    tools.reserve(m_Config.grants.size());
    for (const McpToolGrant& grant : m_Config.grants)
    {
        if (!IsValidRemoteName(grant.name, m_Config.max_name_chars))
        {
            return common::Result<std::vector<domain::RegisteredTool>>::Err(
                MakeError(ErrorCode::InvalidArgument,
                          "MCP grant has an invalid tool name"));
        }
        if (!granted.insert(grant.name).second)
        {
            return common::Result<std::vector<domain::RegisteredTool>>::Err(
                MakeError(ErrorCode::Conflict,
                          "MCP grant is duplicated"));
        }
        if (offered.count(grant.name) == 0)
        {
            return common::Result<std::vector<domain::RegisteredTool>>::Err(
                MakeError(ErrorCode::NotFound,
                          "granted MCP tool is not offered by the server"));
        }

        domain::RegisteredTool tool;
        tool.definition.tool_id = m_Config.tool_prefix + grant.name;
        tool.definition.schema_version = "mcp-v1";
        tool.definition.risk = grant.risk;
        // Remote semantics are unknown; never retry automatically.
        tool.definition.retryable = false;
        tool.definition.timeout = m_Config.timeout;
        tool.handler = std::make_shared<McpToolHandler>(
            m_Transport, grant.name, m_Config);
        tools.push_back(std::move(tool));
    }
    return common::Result<std::vector<domain::RegisteredTool>>::Ok(
        std::move(tools));
}

} // namespace klina::tools
