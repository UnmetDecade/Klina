#include "apps/assistant/AssistantState.h"

namespace klina::app
{

const char* StateName(AssistantState state)
{
    switch (state)
    {
    case AssistantState::Idle: return "idle";
    case AssistantState::Listening: return "listening";
    case AssistantState::Thinking: return "thinking";
    case AssistantState::Speaking: return "speaking";
    }
    return "unknown";
}

} // namespace klina::app
