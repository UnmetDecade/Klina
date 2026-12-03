#include "klina/domain/ToolCall.h"

namespace klina::domain
{

namespace
{

void AppendField(std::string& out, const std::string& value)
{
    out += std::to_string(value.size());
    out += ':';
    out += value;
    out += ';';
}

} // namespace

std::string NormalizeArguments(const ToolArguments& arguments)
{
    // std::map already orders keys lexicographically; the explicit loop keeps
    // the canonical form independent of the map implementation.
    std::string normalized;
    for (const auto& entry : arguments)
    {
        AppendField(normalized, entry.first);
        AppendField(normalized, entry.second);
    }
    return normalized;
}

std::string ComputeRequestFingerprint(const Principal& principal,
                                      const ToolCall& call,
                                      std::string_view schema_version)
{
    std::string fingerprint = "fp1;";
    AppendField(fingerprint, principal.id.Value().ToString());
    AppendField(fingerprint, call.tool_id);
    AppendField(fingerprint, std::string(schema_version));
    AppendField(fingerprint, NormalizeArguments(call.arguments));
    return fingerprint;
}

} // namespace klina::domain
