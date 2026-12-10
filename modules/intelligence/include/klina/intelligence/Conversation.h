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
    // Renames an existing session. Empty titles are rejected; longer titles
    // are truncated to kMaxTitle exactly like EnsureSession.
    common::Result<void> RenameSession(const domain::SessionId& session_id,
                                       const std::string& title);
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

// Byte safety cap shared with the planner's <local_context> wrapper. Token
// budgets below are the primary limit; bytes only prevent pathological
// multi-byte expansion, so the two are never treated as equivalent.
inline constexpr std::size_t kContextByteCap = 3000;

struct ContextConfig
{
    // Whole-prompt byte safety cap. Optional sections that would push the
    // assembled context past it are dropped whole (with a marker) instead of
    // being cut mid-block. The current-task block is bounded by its own
    // budget, so it always fits.
    std::size_t max_chars = kContextByteCap;
    std::size_t max_messages = 10;
    std::size_t max_memories = 5;
    // Byte budget for the memory section; recall enforces it too, so a
    // single huge record cannot crowd out the conversation.
    std::size_t memory_max_bytes = 2048;

    // Estimated-token budgets (UTF-8 aware approximation, not bytes). Each
    // section is assembled independently, so a long environment or memory
    // block cannot starve the current task or the latest conversation turns.
    // 0 disables that section-specific bound; the global caps still apply.
    std::size_t max_tokens = 900;
    std::size_t task_max_tokens = 160;
    std::size_t environment_max_tokens = 128;
    std::size_t conversation_max_tokens = 320;
    std::size_t memory_max_tokens = 160;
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
