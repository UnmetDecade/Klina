#include "klina/tools/PolicyEngine.h"

namespace klina::tools
{

const char* PolicyProfileName(PolicyProfile profile)
{
    switch (profile)
    {
    case PolicyProfile::Demo:
        return "demo";
    case PolicyProfile::Home:
        return "home";
    case PolicyProfile::Strict:
        return "strict";
    }
    return "unknown";
}

PolicyEngine::PolicyEngine(PolicyProfile profile)
    : m_Profile(profile)
{
}

PolicyDecision PolicyEngine::Decide(
    const domain::Principal& principal,
    const domain::ToolDefinition& definition,
    const domain::ToolCall& call) const
{
    if (!principal.IsValid())
    {
        return {false, "unauthenticated principal"};
    }
    if (definition.tool_id.empty() || call.tool_id != definition.tool_id)
    {
        return {false, "tool definition does not match the call"};
    }
    if (call.arguments.count("device_id") != 0
        && call.arguments.at("device_id").empty())
    {
        return {false, "empty device id"};
    }

    switch (definition.risk)
    {
    case domain::RiskLevel::L0:
        return {true, "L0 read-only"};

    case domain::RiskLevel::L1:
        return {true, "L1 low-risk actuation"};

    case domain::RiskLevel::L2:
        if (m_Profile == PolicyProfile::Demo)
        {
            return {true, "L2 bounded actuation allowed by demo profile"};
        }
        if (m_Profile == PolicyProfile::Home)
        {
            // The home profile is the authorized real-device composition
            // (write gate open, audit/journal durable). L2 stays bounded:
            // brightness is clamped by the tool schema, and L3 is still
            // denied below. Strict keeps denying L2.
            return {true, "L2 bounded actuation allowed by home profile"};
        }
        return {false, "L2 requires explicit approval in this profile"};

    case domain::RiskLevel::L3:
        // Approval owns security-critical writes; they are disabled here.
        return {false, "L3 requires approval and is disabled"};
    }

    return {false, "unknown risk level"};
}

} // namespace klina::tools
