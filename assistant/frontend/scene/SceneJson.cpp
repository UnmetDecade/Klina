#include "frontend/scene/SceneJson.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace klina::scene::json
{

namespace
{

class Parser
{
public:
    Parser(const std::string& text, const ParseLimits& limits)
        : m_Text(text)
        , m_Limits(limits)
    {
    }

    bool Parse(Value& value, std::string& error)
    {
        if (m_Text.size() > m_Limits.maxBytes)
        {
            error = "document is too large";
            return false;
        }

        SkipSpace();
        if (!ParseValue(value, 0))
        {
            error = m_Error;
            return false;
        }
        SkipSpace();
        if (m_Pos != m_Text.size())
        {
            error = "trailing characters at offset " + std::to_string(m_Pos);
            return false;
        }
        return true;
    }

private:
    bool Fail(const char* message)
    {
        if (m_Error.empty())
        {
            m_Error = std::string(message) + " at offset "
                    + std::to_string(m_Pos);
        }
        return false;
    }

    void SkipSpace()
    {
        while (m_Pos < m_Text.size())
        {
            const char c = m_Text[m_Pos];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
            {
                break;
            }
            ++m_Pos;
        }
    }

    bool Consume(char expected)
    {
        if (m_Pos < m_Text.size() && m_Text[m_Pos] == expected)
        {
            ++m_Pos;
            return true;
        }
        return false;
    }

    bool ParseValue(Value& value, int depth)
    {
        if (depth > m_Limits.maxDepth)
        {
            return Fail("nesting too deep");
        }
        SkipSpace();
        if (m_Pos >= m_Text.size())
        {
            return Fail("unexpected end of input");
        }

        switch (m_Text[m_Pos])
        {
        case '{':
            return ParseObject(value, depth);
        case '[':
            return ParseArray(value, depth);
        case '"':
            value.type = Value::Type::String;
            return ParseString(value.text);
        case 't':
            if (m_Text.compare(m_Pos, 4, "true") != 0)
            {
                return Fail("invalid literal");
            }
            m_Pos += 4;
            value.type = Value::Type::Bool;
            value.boolean = true;
            return true;
        case 'f':
            if (m_Text.compare(m_Pos, 5, "false") != 0)
            {
                return Fail("invalid literal");
            }
            m_Pos += 5;
            value.type = Value::Type::Bool;
            value.boolean = false;
            return true;
        case 'n':
            if (m_Text.compare(m_Pos, 4, "null") != 0)
            {
                return Fail("invalid literal");
            }
            m_Pos += 4;
            value.type = Value::Type::Null;
            return true;
        default:
            if (m_Text[m_Pos] == '-'
                || (m_Text[m_Pos] >= '0' && m_Text[m_Pos] <= '9'))
            {
                return ParseNumber(value);
            }
            return Fail("unexpected character");
        }
    }

    bool ParseObject(Value& value, int depth)
    {
        ++m_Pos; // '{'
        value.type = Value::Type::Object;
        SkipSpace();
        if (Consume('}'))
        {
            return true;
        }

        while (true)
        {
            SkipSpace();
            if (m_Pos >= m_Text.size() || m_Text[m_Pos] != '"')
            {
                return Fail("expected a member name");
            }

            std::string key;
            if (!ParseString(key))
            {
                return false;
            }

            SkipSpace();
            if (!Consume(':'))
            {
                return Fail("expected ':'");
            }

            Value member;
            if (!ParseValue(member, depth + 1))
            {
                return false;
            }
            value.members.emplace_back(std::move(key), std::move(member));
            if (value.members.size() > m_Limits.maxObjectMembers)
            {
                return Fail("too many object members");
            }

            SkipSpace();
            if (Consume('}'))
            {
                return true;
            }
            if (!Consume(','))
            {
                return Fail("expected ',' or '}'");
            }
        }
    }

    bool ParseArray(Value& value, int depth)
    {
        ++m_Pos; // '['
        value.type = Value::Type::Array;
        SkipSpace();
        if (Consume(']'))
        {
            return true;
        }

        while (true)
        {
            Value element;
            if (!ParseValue(element, depth + 1))
            {
                return false;
            }
            value.elements.push_back(std::move(element));
            if (value.elements.size() > m_Limits.maxArrayElements)
            {
                return Fail("too many array elements");
            }

            SkipSpace();
            if (Consume(']'))
            {
                return true;
            }
            if (!Consume(','))
            {
                return Fail("expected ',' or ']'");
            }
        }
    }

    bool ParseNumber(Value& value)
    {
        const char* begin = m_Text.c_str() + m_Pos;
        char* end = nullptr;
        errno = 0;
        const double parsed = std::strtod(begin, &end);
        if (end == begin)
        {
            return Fail("invalid number");
        }
        if (errno == ERANGE || !std::isfinite(parsed))
        {
            return Fail("number out of range");
        }

        value.type = Value::Type::Number;
        value.number = parsed;
        m_Pos += static_cast<std::size_t>(end - begin);
        return true;
    }

    bool ParseHex4(unsigned int& value)
    {
        if (m_Pos + 4 > m_Text.size())
        {
            return Fail("truncated \\u escape");
        }

        value = 0;
        for (int i = 0; i < 4; ++i)
        {
            const char c = m_Text[m_Pos++];
            value <<= 4;
            if (c >= '0' && c <= '9')
            {
                value |= static_cast<unsigned int>(c - '0');
            }
            else if (c >= 'a' && c <= 'f')
            {
                value |= static_cast<unsigned int>(c - 'a' + 10);
            }
            else if (c >= 'A' && c <= 'F')
            {
                value |= static_cast<unsigned int>(c - 'A' + 10);
            }
            else
            {
                return Fail("invalid \\u escape");
            }
        }
        return true;
    }

    bool ParseString(std::string& out)
    {
        out.clear();
        if (m_Pos >= m_Text.size() || m_Text[m_Pos] != '"')
        {
            return Fail("expected a string");
        }
        ++m_Pos;

        while (m_Pos < m_Text.size())
        {
            const unsigned char c =
                static_cast<unsigned char>(m_Text[m_Pos]);
            if (c == '"')
            {
                ++m_Pos;
                return true;
            }
            if (c < 0x20u)
            {
                return Fail("control character in string");
            }
            if (c != '\\')
            {
                out.push_back(static_cast<char>(c));
                ++m_Pos;
                continue;
            }

            ++m_Pos;
            if (m_Pos >= m_Text.size())
            {
                return Fail("unterminated escape");
            }
            const char escape = m_Text[m_Pos++];
            switch (escape)
            {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u':
            {
                unsigned int codePoint = 0;
                if (!ParseHex4(codePoint))
                {
                    return false;
                }
                if (codePoint >= 0xD800u && codePoint <= 0xDBFFu)
                {
                    if (m_Pos + 1 >= m_Text.size() || m_Text[m_Pos] != '\\'
                        || m_Text[m_Pos + 1] != 'u')
                    {
                        return Fail("unpaired surrogate");
                    }
                    m_Pos += 2;
                    unsigned int low = 0;
                    if (!ParseHex4(low))
                    {
                        return false;
                    }
                    if (low < 0xDC00u || low > 0xDFFFu)
                    {
                        return Fail("invalid surrogate pair");
                    }
                    codePoint = 0x10000u + ((codePoint - 0xD800u) << 10)
                              + (low - 0xDC00u);
                }
                else if (codePoint >= 0xDC00u && codePoint <= 0xDFFFu)
                {
                    return Fail("unpaired surrogate");
                }
                AppendUtf8(out, codePoint);
                break;
            }
            default:
                return Fail("invalid escape");
            }
        }
        return Fail("unterminated string");
    }

    const std::string& m_Text;
    ParseLimits m_Limits;
    std::size_t m_Pos = 0;
    std::string m_Error;
};

bool IsContinuation(unsigned char c)
{
    return (c & 0xC0u) == 0x80u;
}

} // namespace

bool Parse(const std::string& text,
           const ParseLimits& limits,
           Value& out,
           std::string& error)
{
    error.clear();
    Value parsed;
    Parser parser(text, limits);
    if (!parser.Parse(parsed, error))
    {
        return false;
    }
    out = std::move(parsed);
    return true;
}

const Value* Find(const Value& object, const char* key)
{
    if (object.type != Value::Type::Object)
    {
        return nullptr;
    }
    for (const auto& member : object.members)
    {
        if (member.first == key)
        {
            return &member.second;
        }
    }
    return nullptr;
}

bool ReadString(const Value& object, const char* key, std::string& out)
{
    const Value* value = Find(object, key);
    if (value == nullptr || value->type != Value::Type::String)
    {
        return false;
    }
    out = value->text;
    return true;
}

bool ReadNumber(const Value& object, const char* key, double& out)
{
    const Value* value = Find(object, key);
    if (value == nullptr || value->type != Value::Type::Number
        || !std::isfinite(value->number))
    {
        return false;
    }
    out = value->number;
    return true;
}

bool ReadBool(const Value& object, const char* key, bool& out)
{
    const Value* value = Find(object, key);
    if (value == nullptr || value->type != Value::Type::Bool)
    {
        return false;
    }
    out = value->boolean;
    return true;
}

void AppendUtf8(std::string& out, unsigned int codePoint)
{
    if (codePoint <= 0x7Fu)
    {
        out.push_back(static_cast<char>(codePoint));
    }
    else if (codePoint <= 0x7FFu)
    {
        out.push_back(static_cast<char>(0xC0u | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    }
    else if (codePoint <= 0xFFFFu)
    {
        out.push_back(static_cast<char>(0xE0u | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    }
    else
    {
        out.push_back(static_cast<char>(0xF0u | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    }
}

Utf8Decoded DecodeUtf8(const std::string& text)
{
    Utf8Decoded decoded;
    decoded.codepoints.reserve(text.size());

    std::size_t i = 0;
    while (i < text.size())
    {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80u)
        {
            decoded.codepoints.push_back(c);
            ++i;
            continue;
        }

        unsigned int codePoint = 0;
        std::size_t length = 0;
        if (c >= 0xC2u && c <= 0xDFu)
        {
            length = 2;
            codePoint = c & 0x1Fu;
        }
        else if (c >= 0xE0u && c <= 0xEFu)
        {
            length = 3;
            codePoint = c & 0x0Fu;
        }
        else if (c >= 0xF0u && c <= 0xF4u)
        {
            length = 4;
            codePoint = c & 0x07u;
        }

        bool valid = length != 0 && i + length <= text.size();
        if (valid)
        {
            for (std::size_t k = 1; k < length; ++k)
            {
                const unsigned char next =
                    static_cast<unsigned char>(text[i + k]);
                if (!IsContinuation(next))
                {
                    valid = false;
                    break;
                }
                codePoint = (codePoint << 6) | (next & 0x3Fu);
            }
        }

        if (valid)
        {
            // Reject overlong encodings, surrogates and values past U+10FFFF.
            const bool overlong =
                (length == 2 && codePoint < 0x80u)
                || (length == 3 && codePoint < 0x800u)
                || (length == 4 && codePoint < 0x10000u);
            const bool surrogate =
                codePoint >= 0xD800u && codePoint <= 0xDFFFu;
            valid = !overlong && !surrogate && codePoint <= 0x10FFFFu;
        }

        if (!valid)
        {
            decoded.codepoints.push_back(0xFFFDu);
            ++decoded.invalidSequences;
            ++i;
            continue;
        }

        decoded.codepoints.push_back(codePoint);
        i += length;
    }

    return decoded;
}

std::string SanitizeText(const std::string& text)
{
    const Utf8Decoded decoded = DecodeUtf8(text);
    std::string out;
    out.reserve(text.size());
    for (unsigned int codePoint : decoded.codepoints)
    {
        const bool keepWhitespace = codePoint == '\n' || codePoint == '\t';
        const bool control = (codePoint < 0x20u)
                          || codePoint == 0x7Fu
                          || (codePoint >= 0x80u && codePoint <= 0x9Fu);
        if (control && !keepWhitespace)
        {
            continue;
        }
        AppendUtf8(out, codePoint);
    }
    return out;
}

std::string ClampUtf8(std::string text, std::size_t limit)
{
    if (text.size() <= limit)
    {
        return text;
    }
    // Copy whole codepoints only. Cutting by bytes and trimming continuation
    // bytes can leave a dangling leading byte, so the result would not be
    // valid UTF-8.
    std::string out;
    out.reserve(limit);
    for (unsigned int codepoint : DecodeUtf8(text).codepoints)
    {
        std::string encoded;
        AppendUtf8(encoded, codepoint);
        if (out.size() + encoded.size() > limit)
        {
            break;
        }
        out += encoded;
    }
    return out;
}

namespace
{

void AppendQuoted(const std::string& text, std::string& out)
{
    out.push_back('"');
    for (const unsigned char byte : text)
    {
        switch (byte)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        default:
            if (byte < 0x20)
            {
                char escaped[8];
                snprintf(escaped, sizeof(escaped), "\\u%04x", byte);
                out += escaped;
            }
            else
            {
                out.push_back(static_cast<char>(byte));
            }
            break;
        }
    }
    out.push_back('"');
}

} // namespace

void Serialize(const Value& value, std::string& out)
{
    switch (value.type)
    {
    case Value::Type::Null:
        out += "null";
        return;
    case Value::Type::Bool:
        out += value.boolean ? "true" : "false";
        return;
    case Value::Type::Number:
    {
        // Shortest representation that parses back to the same double: 0.1
        // stays "0.1" instead of "0.10000000000000001", and coordinates the
        // model wrote reach the display bundle as the numbers it wrote.
        char buffer[40];
        for (int precision = 15; precision <= 17; ++precision)
        {
            snprintf(buffer, sizeof(buffer), "%.*g", precision,
                     value.number);
            if (std::strtod(buffer, nullptr) == value.number)
            {
                break;
            }
        }
        out += buffer;
        return;
    }
    case Value::Type::String:
        AppendQuoted(value.text, out);
        return;
    case Value::Type::Array:
        out.push_back('[');
        for (std::size_t i = 0; i < value.elements.size(); ++i)
        {
            if (i != 0)
            {
                out.push_back(',');
            }
            Serialize(value.elements[i], out);
        }
        out.push_back(']');
        return;
    case Value::Type::Object:
        out.push_back('{');
        for (std::size_t i = 0; i < value.members.size(); ++i)
        {
            if (i != 0)
            {
                out.push_back(',');
            }
            AppendQuoted(value.members[i].first, out);
            out.push_back(':');
            Serialize(value.members[i].second, out);
        }
        out.push_back('}');
        return;
    }
}

bool IsValidLayerId(const std::string& id)
{
    if (id.size() > 32)
    {
        return false;
    }
    for (char c : id)
    {
        const bool valid = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                        || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!valid)
        {
            return false;
        }
    }
    return true;
}

} // namespace klina::scene::json
