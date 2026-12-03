#include "klina/client/ClientEvents.h"
#include "klina/client/ConnectionState.h"
#include "klina/client/TaskSnapshot.h"

namespace klina::client
{

const char* ClientEventKindName(ClientEventKind kind)
{
    switch (kind)
    {
    case ClientEventKind::TurnAccepted:
        return "turn.accepted";
    case ClientEventKind::TurnProgress:
        return "turn.progress";
    case ClientEventKind::TurnReply:
        return "turn.reply";
    case ClientEventKind::TurnCompleted:
        return "turn.completed";
    case ClientEventKind::TurnFailed:
        return "turn.failed";
    case ClientEventKind::TurnCancelled:
        return "turn.cancelled";
    }
    return "turn.unknown";
}

const char* TaskPhaseName(TaskPhase phase)
{
    switch (phase)
    {
    case TaskPhase::Accepted:
        return "accepted";
    case TaskPhase::Running:
        return "running";
    case TaskPhase::Completed:
        return "completed";
    case TaskPhase::Failed:
        return "failed";
    case TaskPhase::Cancelled:
        return "cancelled";
    }
    return "unknown";
}

bool IsTerminal(TaskPhase phase)
{
    return phase == TaskPhase::Completed || phase == TaskPhase::Failed
        || phase == TaskPhase::Cancelled;
}

const char* ConnectionStateName(ConnectionState state)
{
    switch (state)
    {
    case ConnectionState::Disconnected:
        return "disconnected";
    case ConnectionState::Connecting:
        return "connecting";
    case ConnectionState::Connected:
        return "connected";
    case ConnectionState::Failed:
        return "failed";
    }
    return "unknown";
}

} // namespace klina::client
