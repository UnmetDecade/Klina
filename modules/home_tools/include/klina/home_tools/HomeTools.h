#pragma once

#include <memory>
#include <vector>

#include "klina/domain/ToolDefinition.h"
#include "klina/home/Home.h"

namespace klina::home_tools
{

// Home tool set. It depends only on the generic tool contracts and the
// home gateway interface, so the composition root decides which catalog and
// policy they are registered into.
std::vector<domain::RegisteredTool> CreateHomeTools(
    std::shared_ptr<home::IHomeGateway> gateway);

} // namespace klina::home_tools
