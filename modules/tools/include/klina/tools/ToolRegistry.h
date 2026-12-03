#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "klina/common/Result.h"
#include "klina/domain/ToolDefinition.h"

namespace klina::tools
{

// Registration is a startup operation; lookups are safe to call while other
// tools register. The catalog never exposes handlers, so callers cannot
// execute outside ToolExecutor.
class ToolRegistry final : public domain::IToolCatalog
{
public:
    common::Result<void> Register(domain::RegisteredTool tool)
    {
        if (tool.definition.tool_id.empty() || !tool.handler)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "tool needs an id and handler"));
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Tools.count(tool.definition.tool_id) != 0)
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Conflict,
                "duplicate tool id: " + tool.definition.tool_id));
        }
        const std::string id = tool.definition.tool_id;
        m_Tools.emplace(id, std::move(tool));
        return common::Result<void>::Ok();
    }

    std::optional<domain::ToolDefinition> Find(
        const std::string& tool_id) const override
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tools.find(tool_id);
        if (it == m_Tools.end())
        {
            return std::nullopt;
        }
        return it->second.definition;
    }

    std::shared_ptr<domain::IToolHandler> FindHandler(
        const std::string& tool_id) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        const auto it = m_Tools.find(tool_id);
        if (it == m_Tools.end())
        {
            return nullptr;
        }
        return it->second.handler;
    }

    std::size_t Size() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Tools.size();
    }

private:
    mutable std::mutex m_Mutex;
    std::map<std::string, domain::RegisteredTool> m_Tools;
};

} // namespace klina::tools
