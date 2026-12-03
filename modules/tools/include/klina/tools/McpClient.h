#pragma once

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/ToolDefinition.h"

namespace klina::tools
{

struct McpToolDescriptor
{
    std::string name;
    std::string description;
    // Opaque, bounded schema text. It is never parsed into an execution plan
    // and never trusted as a policy decision.
    std::string input_schema_json;
};

struct McpCallResult
{
    // False means the transport cannot prove whether the remote ran the call.
    // Such a call is reported as UnknownOutcome and is never retried.
    bool delivered = false;
    bool success = false;
    std::string text;
    std::string error;
};

// Remote MCP server connection. Authentication is the transport's separate
// concern; the tool handler only sees a tool name and bounded JSON text.
class IMcpTransport
{
public:
    virtual ~IMcpTransport() = default;

    virtual common::Result<std::vector<McpToolDescriptor>> ListTools() = 0;

    virtual common::Result<McpCallResult> CallTool(
        const std::string& name, const std::string& arguments_json) = 0;
};

// A grant is explicit opt-in. A remote tool not listed here is never exposed,
// even if the server advertises it.
struct McpToolGrant
{
    std::string name;
    domain::RiskLevel risk = domain::RiskLevel::L1;
};

struct McpClientConfig
{
    std::string tool_prefix = "mcp.";
    // Empty grants expose nothing. MCP is disabled by default.
    std::vector<McpToolGrant> grants;
    std::size_t max_tools = 32;
    std::size_t max_name_chars = 64;
    std::size_t max_schema_chars = 8192;
    std::size_t max_output_chars = 8192;
    std::size_t max_argument_chars = 2048;
    std::size_t max_total_argument_chars = 8192;
    std::chrono::milliseconds timeout{5000};
};

// Converts granted MCP tools into domain::RegisteredTool entries. Registration
// is still an explicit step; ToolExecutor + PolicyEngine remain the only
// execution path, so MCP gains no bypass.
class McpToolProvider
{
public:
    McpToolProvider(IMcpTransport& transport, McpClientConfig config);

    common::Result<std::vector<domain::RegisteredTool>> Discover();

private:
    IMcpTransport& m_Transport;
    McpClientConfig m_Config;
};

} // namespace klina::tools
