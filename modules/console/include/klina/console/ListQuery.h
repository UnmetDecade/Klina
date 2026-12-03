#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "klina/common/Json.h"

namespace klina::console
{

// Shared request shape for the read-only history lists. The HTTP layer fills
// only the fields the route actually accepts; query code treats an empty
// string / zero time as "not filtered".
struct ListOptions
{
    std::size_t limit = 0;
    std::string cursor;
    std::string q;
    std::string status;
    // Visual project lifecycle filter: active, archived or trashed. Empty
    // means no filter (the UI defaults to active). Older indexes without the
    // lifecycle column are treated as all-active.
    std::string lifecycle;
    std::string kind;
    std::string phase;
    std::string agent_id;
    std::string executor_id;
    std::string session_id;
    std::string artifact_id;
    std::string task_id;
    std::string tool_id;
    std::string command_record_id;
    std::string tool_call_id;
    std::string attempt_id;
    std::string role;
    std::string owner_id;
    std::string project_id;
    std::string turn_id;
    std::int64_t from = 0;
    std::int64_t until = 0;
};

// Default 25, hard maximum 200. A requested value outside the bound is a
// caller error; this helper only supplies the safe fallback.
std::size_t EffectiveListLimit(std::size_t requested);

// Opaque cursor: base64url("<sort_value>:<tie_breaker_id>") without padding.
std::string EncodeListCursor(std::int64_t sort_value, const std::string& id);
bool DecodeListCursor(const std::string& cursor, std::int64_t& sort_value,
                      std::string& id);

// Adds the common envelope fields to an already-populated root object.
// `returned` is the number of items actually appended, `has_more` must come
// from a limit+1 probe. `next_cursor` may be empty when has_more is false.
void AddListPage(common::JsonValue::Object& root, std::size_t limit,
                 std::size_t returned, bool has_more,
                 const std::string& next_cursor, bool available,
                 const std::string& warning = std::string());

// Escapes LIKE metacharacters; callers bind the result and use
// "LIKE ? ESCAPE '\'".
std::string LikeContains(const std::string& text);

// Parses a decimal int64 from a query string. Returns false on empty or
// malformed input. Values must be non-negative.
bool ParseUnixMillis(const std::string& text, std::int64_t& value);

} // namespace klina::console
