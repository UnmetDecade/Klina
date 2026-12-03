#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace klina::scene::json
{

// A deliberately small JSON DOM shared by the v2 scene plan parser and the
// font atlas metrics loader. It stays local for the same reasons the v1 parser
// is local: the schema is flat, the limits are part of the contract, and a
// third-party dependency would have to be vetted for the offline build.
struct Value
{
    enum class Type
    {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object,
    };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<Value> elements;
    std::vector<std::pair<std::string, Value>> members;
};

// The v2 plan parser and the atlas loader need very different bounds (16 KB vs
// a few hundred KB of glyph metrics), so the caller owns them explicitly.
struct ParseLimits
{
    std::size_t maxBytes = 16u * 1024u;
    int maxDepth = 32;
    std::size_t maxArrayElements = 4096;
    std::size_t maxObjectMembers = 4096;
};

// Parses a complete document. Returns false on malformed JSON, excessive
// depth/size, or a non-finite number. Callers validate the root type.
bool Parse(const std::string& text,
           const ParseLimits& limits,
           Value& out,
           std::string& error);

const Value* Find(const Value& object, const char* key);
bool ReadString(const Value& object, const char* key, std::string& out);
bool ReadNumber(const Value& object, const char* key, double& out);
bool ReadBool(const Value& object, const char* key, bool& out);

// Compact, deterministic serialization (no insignificant whitespace, ordered
// as stored). Numbers use the shortest representation that round-trips, and
// UTF-8 passes through unchanged. Used to hand a sub-value of a payload to a
// component that takes JSON text — for example the brain's KHSE document,
// which arrives nested inside the Completed payload and must reach
// khse::Validate byte-for-byte as the model wrote it.
void Serialize(const Value& value, std::string& out);

// --- UTF-8 helpers ---------------------------------------------------------
struct Utf8Decoded
{
    std::vector<unsigned int> codepoints;
    std::size_t invalidSequences = 0;
};

// Decodes UTF-8, substituting U+FFFD for malformed sequences instead of
// throwing or silently dropping bytes.
Utf8Decoded DecodeUtf8(const std::string& text);
void AppendUtf8(std::string& out, unsigned int codePoint);

// Removes C0/C1 control characters except '\n' and '\t', and replaces invalid
// UTF-8 with U+FFFD. Text from a plan is rendered as glyphs, never markup, so
// no escaping is needed beyond making the bytes printable.
std::string SanitizeText(const std::string& text);

// Cuts a UTF-8 string at a byte limit without leaving a truncated sequence.
std::string ClampUtf8(std::string text, std::size_t limit);

// Layer ids participate in emphasis targets, so the character set is fixed:
// [A-Za-z0-9_-]{0,32}.
bool IsValidLayerId(const std::string& id);

} // namespace klina::scene::json
