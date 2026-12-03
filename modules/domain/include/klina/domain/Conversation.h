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
    virtual std::vector<ConversationMessage> ListMessages(
        const SessionId& session_id, std::size_t limit) const = 0;
};

} // namespace klina::domain
