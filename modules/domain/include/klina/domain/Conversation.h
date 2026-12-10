#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "klina/common/Result.h"
#include "klina/common/Time.h"
#include "klina/domain/ids.h"

namespace klina::domain
{

enum class MessageRole
{
    User = 0,
    Assistant,
    System,
};

inline const char* MessageRoleName(MessageRole role)
{
    switch (role)
    {
    case MessageRole::User:
        return "user";
    case MessageRole::Assistant:
        return "assistant";
    case MessageRole::System:
        return "system";
    }
    return "unknown";
}

struct ConversationSession
{
    SessionId session_id;
    std::string title;
    common::Timestamp created_at{};
    common::Timestamp updated_at{};
};

struct ConversationMessage
{
    MessageId message_id;
    SessionId session_id;
    TurnId turn_id;
    MessageRole role = MessageRole::User;
    std::string text;
    common::Timestamp created_at{};
};

// Durable conversation history. Implementations must return messages in
// ascending creation order. `limit` is an upper bound, never a demand: the
// newest `limit` messages are returned in chronological order.
class IConversationStore
{
public:
    virtual ~IConversationStore() = default;

    virtual common::Result<void> CreateSession(
        const ConversationSession& session) = 0;
    virtual common::Result<void> AppendMessage(
        const ConversationMessage& message) = 0;
    virtual std::optional<ConversationSession> FindSession(
        const SessionId& session_id) const = 0;
    // Renames an existing session. Implementations must fail with NotFound
    // for an unknown id and must not alter created_at.
    virtual common::Result<void> UpdateSessionTitle(
        const SessionId& session_id, std::string title) = 0;
    virtual std::vector<ConversationMessage> ListMessages(
        const SessionId& session_id, std::size_t limit) const = 0;
    // True when this turn already has a message in that role. A turn has at
    // most one user utterance and one final assistant reply; the daemon uses
    // this to keep turn recording idempotent across restarts, because its
    // in-memory "already recorded" set does not survive a restart and an
    // idempotent resubmission of a terminal task would otherwise append the
    // same messages again.
    virtual bool HasTurnMessage(const SessionId& session_id,
                                const TurnId& turn_id,
                                MessageRole role) const = 0;
};

} // namespace klina::domain
