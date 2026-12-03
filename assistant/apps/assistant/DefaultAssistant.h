#pragma once

#include <memory>
#include <string>

#include "apps/assistant/AssistantWindow.h"

namespace klina::app
{

// Desktop composition root. KLINA_BACKEND=daemon attaches to the local daemon
// over AF_UNIX; the default is the in-process client, which keeps simulator
// tools behind the protocol transport. Either way the UI target never sees
// this wiring; only the app entry point does.
std::unique_ptr<AssistantWindow> CreateDefaultAssistantWindow(
    const std::string& title);

} // namespace klina::app
