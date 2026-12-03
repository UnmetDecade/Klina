#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/Conversation.h"
#include "klina/domain/Principal.h"
#include "klina/memory/MemoryManager.h"

namespace klina::intelligence
{

class ConversationManager
{
public:
    explicit ConversationManager(domain::IConversationStore& store);

    common::Result<void> EnsureSession(const domain::SessionId& session_id,
                                       std::string title);
    common::Result<void> RecordUser(const domain::SessionId& session_id,
                                    const domain::TurnId& turn_id,
                                    std::string_view text);
    common::Result<void> RecordAssistant(const domain::SessionId& session_id,
                                         const domain::TurnId& turn_id,
                                         std::string_view text);

    std::vector<domain::ConversationMessage> Recent(
        const domain::SessionId& session_id, std::size_t limit) const;
    // Plain transcript, oldest first, bounded by kMaxTranscript.
    std::string Transcript(const domain::SessionId& session_id,
                           std::size_t limit) const;

private:
    common::Result<void> Record(const domain::SessionId& session_id,
                                const domain::TurnId& turn_id,
                                domain::MessageRole role,
                                std::string_view text);

    domain::IConversationStore& m_Store;
};

struct ContextConfig
{
    std::size_t max_chars = 4096;
    std::size_t max_messages = 10;
    std::size_t max_memories = 5;
    // Byte budget for the memory section before the overall character limit
    // applies. Recall also enforces it, so a single huge record cannot crowd
    // out the conversation.
    std::size_t memory_max_bytes = 2048;
};

// Builds a bounded prompt section. Conversation text is untrusted; local
// environment text is trusted only in the sense that the process produced it,
// and is still escaped before it reaches the model.
class ContextBuilder
{
public:
    using EnvironmentProvider = std::function<std::string()>;

    ContextBuilder(domain::IConversationStore& store,
                   memory::MemoryManager* memory = nullptr,
                   EnvironmentProvider environment = {},
                   ContextConfig config = {});

    std::string Build(const domain::Principal& principal,
                      const domain::SessionId& session_id,
                      std::string_view query) const;

private:
    domain::IConversationStore& m_Store;
    memory::MemoryManager* m_Memory;
    EnvironmentProvider m_Environment;
    ContextConfig m_Config;
};

} // namespace klina::intelligence
