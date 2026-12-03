#include <exception>
#include <memory>

#include "apps/assistant/DefaultAssistant.h"
#include "klina/common/Log.h"

// The desktop app: one orb, one look. The composition root wires the client,
// voice and appearance; nothing here selects a theme.
int main()
{
    try
    {
        const std::unique_ptr<klina::app::AssistantWindow> window =
            klina::app::CreateDefaultAssistantWindow("Klina Assistant");
        return window->Run();
    }
    catch (const std::exception& error)
    {
        LOG_ERROR("klina_assistant failed: " << error.what());
        return 1;
    }
}
