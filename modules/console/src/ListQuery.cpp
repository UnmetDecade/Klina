#include "klina/console/ListQuery.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>

#include "klina/common/Time.h"

namespace klina::console
{
namespace
{

constexpr std::size_t kMaxCursorLength = 512;
constexpr std::size_t kMaxCursorPayload = 256;

const char kAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int Base64Value(char character)
{
    if (character >= 'A' && character <= 'Z')
    {
        return character - 'A';
    }
    if (character >= 'a' && character <= 'z')
    {
        return character - 'a' + 26;
    }
    if (character >= '0' && character <= '9')
    {
        return character - '0' + 52;
    }
    if (character == '-')
    {
        return 62;
    }
    if (character == '_')
    {
        return 63;
    }
    return -1;
}

std::string Base64UrlEncode(const std::string& bytes)
{
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t index = 0;
    while (index + 2 < bytes.size())
    {
        const std::uint32_t chunk =
            (static_cast<unsigned char>(bytes[index]) << 16)
            | (static_cast<unsigned char>(bytes[index + 1]) << 8)
            | static_cast<unsigned char>(bytes[index + 2]);
        out.push_back(kAlphabet[(chunk >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 6) & 0x3Fu]);
        out.push_back(kAlphabet[chunk & 0x3Fu]);
        index += 3;
    }
    const std::size_t remaining = bytes.size() - index;
    if (remaining == 1)
    {
        const std::uint32_t chunk =
            static_cast<unsigned char>(bytes[index]) << 16;
        out.push_back(kAlphabet[(chunk >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 12) & 0x3Fu]);
    }
    else if (remaining == 2)
    {
        const std::uint32_t chunk =
            (static_cast<unsigned char>(bytes[index]) << 16)
            | (static_cast<unsigned char>(bytes[index + 1]) << 8);
        out.push_back(kAlphabet[(chunk >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 6) & 0x3Fu]);
    }
    return out;
}

bool Base64UrlDecode(const std::string& text, std::string& out)
{
    if (text.empty() || text.size() % 4 == 1)
    {
        return false;
    }
    out.clear();
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const char character : text)
    {
        const int value = Base64Value(character);
        if (value < 0)
        {
            return false;
        }
        buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFFu));
        }
    }
    return true;
}

bool SafeCursorId(const std::string& id)
{
    if (id.empty() || id.size() > 160)
    {
        return false;
    }
    for (const char character : id)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        if (!(std::isalnum(value) || character == '-' || character == '_'
              || character == '.'))
        {
            return false;
        }
    }
    return true;
}

} // namespace

std::size_t EffectiveListLimit(std::size_t requested)
{
    if (requested == 0)
    {
        return 25;
    }
    return std::min<std::size_t>(requested, 200);
}

std::string EncodeListCursor(std::int64_t sort_value, const std::string& id)
{
    const std::string payload =
        std::to_string(sort_value) + ":" + id;
    return Base64UrlEncode(payload);
}

bool DecodeListCursor(const std::string& cursor, std::int64_t& sort_value,
                      std::string& id)
{
    if (cursor.empty() || cursor.size() > kMaxCursorLength)
    {
        return false;
    }
    std::string payload;
    if (!Base64UrlDecode(cursor, payload)
        || payload.empty() || payload.size() > kMaxCursorPayload)
    {
        return false;
    }
    const std::size_t colon = payload.find(':');
    if (colon == std::string::npos || colon == 0
        || colon + 1 >= payload.size())
    {
        return false;
    }
    const std::string number = payload.substr(0, colon);
    for (const char character : number)
    {
        if (!std::isdigit(static_cast<unsigned char>(character)))
        {
            return false;
        }
    }
    try
    {
        sort_value = std::stoll(number);
    }
    catch (...)
    {
        return false;
    }
    id = payload.substr(colon + 1);
    return SafeCursorId(id);
}

void AddListPage(common::JsonValue::Object& root, std::size_t limit,
                 std::size_t returned, bool has_more,
                 const std::string& next_cursor, bool available,
                 const std::string& warning)
{
    using common::JsonValue;
    if (root.count("count") == 0)
    {
        root["count"] =
            JsonValue(static_cast<std::int64_t>(returned));
    }
    root["available"] = JsonValue(available);
    common::JsonValue::Object page;
    page["limit"] = JsonValue(static_cast<std::int64_t>(limit));
    page["next_cursor"] =
        has_more && !next_cursor.empty() ? JsonValue(next_cursor)
                                         : JsonValue();
    page["has_more"] = JsonValue(has_more);
    page["total"] = JsonValue();
    page["total_is_exact"] = JsonValue(false);
    root["page"] = JsonValue(std::move(page));
    root["generated_at_ms"] = JsonValue(
        common::UnixMillis(common::Now()));
    root["partial_history"] = JsonValue(false);
    common::JsonValue::Array warnings;
    if (!warning.empty())
    {
        warnings.emplace_back(JsonValue(warning));
    }
    root["warnings"] = JsonValue(std::move(warnings));
}

std::string LikeContains(const std::string& text)
{
    std::string out = "%";
    for (const char character : text)
    {
        if (character == '%' || character == '_' || character == '\\')
        {
            out.push_back('\\');
        }
        out.push_back(character);
    }
    out.push_back('%');
    return out;
}

bool ParseUnixMillis(const std::string& text, std::int64_t& value)
{
    if (text.empty())
    {
        return false;
    }
    std::int64_t parsed = 0;
    for (const char character : text)
    {
        if (!std::isdigit(static_cast<unsigned char>(character)))
        {
            return false;
        }
        const int digit = character - '0';
        if (parsed > (INT64_MAX - digit) / 10)
        {
            return false;
        }
        parsed = parsed * 10 + digit;
    }
    value = parsed;
    return true;
}

} // namespace klina::console
