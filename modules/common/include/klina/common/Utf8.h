#pragma once

#include <cstddef>
#include <string>

namespace klina::common
{

// A prefix of at most `limit` bytes that ends on a UTF-8 character boundary.
// Cutting a byte budget mid-character produces invalid UTF-8, which JSON
// parsers, HTTP clients and models reject; every bounded copy of user-visible
// text should go through this instead of std::string::substr.
inline std::string Utf8Prefix(const std::string& text, std::size_t limit)
{
    if (text.size() <= limit)
    {
        return text;
    }
    std::size_t cut = limit;
    // 10xxxxxx is a continuation byte: step back to the lead byte, which the
    // prefix then excludes along with the rest of its character.
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
    {
        --cut;
    }
    return text.substr(0, cut);
}

} // namespace klina::common
