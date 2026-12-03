#include "klina/common/Json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace klina::common
{

namespace
{

bool IsSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void AppendUtf8(std::string& out, std::uint32_t code_point)
{
    if (code_point <= 0x7F)
    {
        out.push_back(static_cast<char>(code_point));
    }
    else if (code_point <= 0x7FF)
    {
        out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
    else if (code_point <= 0xFFFF)
    {
        out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
    else
    {
        out.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
}

class Parser
{
public:
    Parser(std::string_view text, Error* error)
        : m_Text(text), m_Error(error)
    {
    }

    bool ParseDocument(JsonValue& out)
    {
        SkipSpace();
        if (!ParseValue(out, 0))
        {
            return false;
        }
        SkipSpace();
        if (m_Pos != m_Text.size())
        {
            return Fail("trailing characters after JSON value");
        }
        return true;
    }

private:
    bool Fail(const std::string& message)
    {
        if (m_Error != nullptr)
        {
            *m_Error = MakeError(
                ErrorCode::InvalidArgument,
                message + " at offset " + std::to_string(m_Pos));
        }
        return false;
    }

    void SkipSpace()
    {
        while (m_Pos < m_Text.size() && IsSpace(m_Text[m_Pos]))
        {
            ++m_Pos;
        }
    }

    bool Consume(std::string_view literal)
    {
        if (m_Text.substr(m_Pos, literal.size()) != literal)
        {
            return false;
        }
        m_Pos += literal.size();
        return true;
    }

    bool ParseValue(JsonValue& out, std::size_t depth)
    {
        if (depth > JsonValue::kMaxDepth)
        {
            return Fail("JSON nesting too deep");
        }
        if (m_Pos >= m_Text.size())
        {
            return Fail("unexpected end of JSON");
        }
        const char c = m_Text[m_Pos];
        switch (c)
        {
        case '{':
            return ParseObject(out, depth);
        case '[':
            return ParseArray(out, depth);
        case '"':
        {
            std::string text;
            if (!ParseString(text))
            {
                return false;
            }
            out = JsonValue(std::move(text));
            return true;
        }
        case 't':
            if (Consume("true"))
            {
                out = JsonValue(true);
                return true;
            }
            return Fail("invalid literal");
        case 'f':
            if (Consume("false"))
            {
                out = JsonValue(false);
                return true;
            }
            return Fail("invalid literal");
        case 'n':
            if (Consume("null"))
            {
                out = JsonValue(nullptr);
                return true;
            }
            return Fail("invalid literal");
        default:
            if (c == '-' || (c >= '0' && c <= '9'))
            {
                return ParseNumber(out);
            }
            return Fail("unexpected character");
        }
    }

    bool ParseObject(JsonValue& out, std::size_t depth)
    {
        ++m_Pos; // '{'
        SkipSpace();
        JsonValue::Object members;
        if (m_Pos < m_Text.size() && m_Text[m_Pos] == '}')
        {
            ++m_Pos;
            out = JsonValue(std::move(members));
            return true;
        }
        while (true)
        {
            SkipSpace();
            if (m_Pos >= m_Text.size() || m_Text[m_Pos] != '"')
            {
                return Fail("object key must be a string");
            }
            std::string key;
            if (!ParseString(key))
            {
                return false;
            }
            SkipSpace();
            if (m_Pos >= m_Text.size() || m_Text[m_Pos] != ':')
            {
                return Fail("expected ':' after object key");
            }
            ++m_Pos;
            SkipSpace();
            JsonValue value;
            if (!ParseValue(value, depth + 1))
            {
                return false;
            }
            members.insert_or_assign(std::move(key), std::move(value));
            SkipSpace();
            if (m_Pos >= m_Text.size())
            {
                return Fail("unterminated object");
            }
            if (m_Text[m_Pos] == ',')
            {
                ++m_Pos;
                continue;
            }
            if (m_Text[m_Pos] == '}')
            {
                ++m_Pos;
                out = JsonValue(std::move(members));
                return true;
            }
            return Fail("expected ',' or '}'");
        }
    }

    bool ParseArray(JsonValue& out, std::size_t depth)
    {
        ++m_Pos; // '['
        SkipSpace();
        JsonValue::Array items;
        if (m_Pos < m_Text.size() && m_Text[m_Pos] == ']')
        {
            ++m_Pos;
            out = JsonValue(std::move(items));
            return true;
        }
        while (true)
        {
            SkipSpace();
            JsonValue value;
            if (!ParseValue(value, depth + 1))
            {
                return false;
            }
            items.push_back(std::move(value));
            SkipSpace();
            if (m_Pos >= m_Text.size())
            {
                return Fail("unterminated array");
            }
            if (m_Text[m_Pos] == ',')
            {
                ++m_Pos;
                continue;
            }
            if (m_Text[m_Pos] == ']')
            {
                ++m_Pos;
                out = JsonValue(std::move(items));
                return true;
            }
            return Fail("expected ',' or ']'");
        }
    }

    static int HexDigit(char c)
    {
        if (c >= '0' && c <= '9')
        {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f')
        {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F')
        {
            return c - 'A' + 10;
        }
        return -1;
    }

    bool ParseHex4(std::uint32_t& out)
    {
        if (m_Pos + 4 > m_Text.size())
        {
            return Fail("truncated \\u escape");
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i)
        {
            const int digit = HexDigit(m_Text[m_Pos + static_cast<std::size_t>(i)]);
            if (digit < 0)
            {
                return Fail("invalid \\u escape");
            }
            value = value * 16 + static_cast<std::uint32_t>(digit);
        }
        m_Pos += 4;
        out = value;
        return true;
    }

    bool ParseString(std::string& out)
    {
        ++m_Pos; // '"'
        while (m_Pos < m_Text.size())
        {
            const unsigned char c =
                static_cast<unsigned char>(m_Text[m_Pos]);
            if (c == '"')
            {
                ++m_Pos;
                return true;
            }
            if (c < 0x20)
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
                return Fail("truncated escape");
            }
            const char escape = m_Text[m_Pos++];
            switch (escape)
            {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u':
            {
                std::uint32_t code_point = 0;
                if (!ParseHex4(code_point))
                {
                    return false;
                }
                if (code_point >= 0xD800 && code_point <= 0xDBFF)
                {
                    if (m_Pos + 2 > m_Text.size()
                        || m_Text[m_Pos] != '\\'
                        || m_Text[m_Pos + 1] != 'u')
                    {
                        return Fail("missing low surrogate");
                    }
                    m_Pos += 2;
                    std::uint32_t low = 0;
                    if (!ParseHex4(low))
                    {
                        return false;
                    }
                    if (low < 0xDC00 || low > 0xDFFF)
                    {
                        return Fail("invalid low surrogate");
                    }
                    code_point = 0x10000
                        + ((code_point - 0xD800) << 10)
                        + (low - 0xDC00);
                }
                else if (code_point >= 0xDC00 && code_point <= 0xDFFF)
                {
                    return Fail("unexpected low surrogate");
                }
                AppendUtf8(out, code_point);
                break;
            }
            default:
                return Fail("invalid escape");
            }
        }
        return Fail("unterminated string");
    }

    bool ParseNumber(JsonValue& out)
    {
        const std::size_t start = m_Pos;
        if (m_Text[m_Pos] == '-')
        {
            ++m_Pos;
        }
        if (m_Pos >= m_Text.size())
        {
            return Fail("invalid number");
        }
        if (m_Text[m_Pos] == '0')
        {
            ++m_Pos;
        }
        else if (m_Text[m_Pos] >= '1' && m_Text[m_Pos] <= '9')
        {
            while (m_Pos < m_Text.size() && m_Text[m_Pos] >= '0'
                   && m_Text[m_Pos] <= '9')
            {
                ++m_Pos;
            }
        }
        else
        {
            return Fail("invalid number");
        }

        bool is_integer = true;
        if (m_Pos < m_Text.size() && m_Text[m_Pos] == '.')
        {
            is_integer = false;
            ++m_Pos;
            if (m_Pos >= m_Text.size() || m_Text[m_Pos] < '0'
                || m_Text[m_Pos] > '9')
            {
                return Fail("invalid fraction");
            }
            while (m_Pos < m_Text.size() && m_Text[m_Pos] >= '0'
                   && m_Text[m_Pos] <= '9')
            {
                ++m_Pos;
            }
        }
        if (m_Pos < m_Text.size()
            && (m_Text[m_Pos] == 'e' || m_Text[m_Pos] == 'E'))
        {
            is_integer = false;
            ++m_Pos;
            if (m_Pos < m_Text.size()
                && (m_Text[m_Pos] == '+' || m_Text[m_Pos] == '-'))
            {
                ++m_Pos;
            }
            if (m_Pos >= m_Text.size() || m_Text[m_Pos] < '0'
                || m_Text[m_Pos] > '9')
            {
                return Fail("invalid exponent");
            }
            while (m_Pos < m_Text.size() && m_Text[m_Pos] >= '0'
                   && m_Text[m_Pos] <= '9')
            {
                ++m_Pos;
            }
        }

        const std::string token(m_Text.substr(start, m_Pos - start));
        if (is_integer)
        {
            char* end = nullptr;
            const long long value = std::strtoll(token.c_str(), &end, 10);
            if (end != nullptr && *end == '\0'
                && value != std::numeric_limits<long long>::max()
                && value != std::numeric_limits<long long>::min())
            {
                out = JsonValue(static_cast<std::int64_t>(value));
                return true;
            }
        }
        char* end = nullptr;
        const double value = std::strtod(token.c_str(), &end);
        if (end == nullptr || *end != '\0' || !std::isfinite(value))
        {
            return Fail("number out of range");
        }
        out = JsonValue(value);
        return true;
    }

    std::string_view m_Text;
    Error* m_Error = nullptr;
    std::size_t m_Pos = 0;
};

void DumpString(std::string& out, const std::string& text)
{
    out.push_back('"');
    for (const char raw : text)
    {
        const unsigned char c = static_cast<unsigned char>(raw);
        switch (c)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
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
        default:
            if (c < 0x20)
            {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                              static_cast<unsigned int>(c));
                out += buffer;
            }
            else
            {
                out.push_back(raw);
            }
            break;
        }
    }
    out.push_back('"');
}

} // namespace

JsonValue JsonValue::Parse(std::string_view text, Error* error)
{
    JsonValue value;
    TryParse(text, value, error);
    return value;
}

bool JsonValue::TryParse(std::string_view text, JsonValue& out, Error* error)
{
    if (text.size() > kMaxInput)
    {
        if (error != nullptr)
        {
            *error = MakeError(ErrorCode::InvalidArgument,
                               "JSON input exceeds size limit");
        }
        return false;
    }
    JsonValue value;
    Parser parser(text, error);
    if (!parser.ParseDocument(value))
    {
        return false;
    }
    out = std::move(value);
    return true;
}

bool JsonValue::AsBool(bool fallback) const
{
    return std::holds_alternative<bool>(m_Value)
        ? std::get<bool>(m_Value)
        : fallback;
}

std::int64_t JsonValue::AsInt(std::int64_t fallback) const
{
    if (std::holds_alternative<std::int64_t>(m_Value))
    {
        return std::get<std::int64_t>(m_Value);
    }
    if (std::holds_alternative<double>(m_Value))
    {
        return static_cast<std::int64_t>(std::get<double>(m_Value));
    }
    return fallback;
}

double JsonValue::AsDouble(double fallback) const
{
    if (std::holds_alternative<double>(m_Value))
    {
        return std::get<double>(m_Value);
    }
    if (std::holds_alternative<std::int64_t>(m_Value))
    {
        return static_cast<double>(std::get<std::int64_t>(m_Value));
    }
    return fallback;
}

std::string JsonValue::AsString(std::string fallback) const
{
    if (std::holds_alternative<std::string>(m_Value))
    {
        return std::get<std::string>(m_Value);
    }
    return fallback;
}

const JsonValue::Array& JsonValue::Items() const
{
    static const Array empty;
    return std::holds_alternative<Array>(m_Value) ? std::get<Array>(m_Value)
                                                  : empty;
}

const JsonValue::Object& JsonValue::Members() const
{
    static const Object empty;
    return std::holds_alternative<Object>(m_Value)
        ? std::get<Object>(m_Value)
        : empty;
}

const JsonValue* JsonValue::Find(std::string_view key) const
{
    if (!std::holds_alternative<Object>(m_Value))
    {
        return nullptr;
    }
    const Object& members = std::get<Object>(m_Value);
    const auto it = members.find(std::string(key));
    return it == members.end() ? nullptr : &it->second;
}

std::string JsonValue::StringOr(std::string_view key,
                                const std::string& fallback) const
{
    const JsonValue* value = Find(key);
    return value == nullptr ? fallback : value->AsString(fallback);
}

std::int64_t JsonValue::IntOr(std::string_view key,
                              std::int64_t fallback) const
{
    const JsonValue* value = Find(key);
    return value == nullptr ? fallback : value->AsInt(fallback);
}

bool JsonValue::BoolOr(std::string_view key, bool fallback) const
{
    const JsonValue* value = Find(key);
    return value == nullptr ? fallback : value->AsBool(fallback);
}

std::string JsonValue::Dump() const
{
    std::string out;
    DumpTo(out);
    return out;
}

void JsonValue::DumpTo(std::string& out) const
{
    if (std::holds_alternative<std::nullptr_t>(m_Value))
    {
        out += "null";
    }
    else if (std::holds_alternative<bool>(m_Value))
    {
        out += std::get<bool>(m_Value) ? "true" : "false";
    }
    else if (std::holds_alternative<std::int64_t>(m_Value))
    {
        out += std::to_string(std::get<std::int64_t>(m_Value));
    }
    else if (std::holds_alternative<double>(m_Value))
    {
        const double value = std::get<double>(m_Value);
        if (!std::isfinite(value))
        {
            out += "null";
        }
        else
        {
            // Shortest representation that parses back to the same double.
            // %.17g can inflate a model-authored coordinate (0.35 becomes
            // 0.34999999999999998), which made an otherwise valid 24 KB
            // presentation exceed the transport budget after the daemon
            // re-serialized it.
            char buffer[40];
            for (int precision = 15; precision <= 17; ++precision)
            {
                std::snprintf(buffer, sizeof(buffer), "%.*g", precision,
                              value);
                if (std::strtod(buffer, nullptr) == value)
                {
                    break;
                }
            }
            out += buffer;
        }
    }
    else if (std::holds_alternative<std::string>(m_Value))
    {
        DumpString(out, std::get<std::string>(m_Value));
    }
    else if (std::holds_alternative<Array>(m_Value))
    {
        out.push_back('[');
        bool first = true;
        for (const JsonValue& item : std::get<Array>(m_Value))
        {
            if (!first)
            {
                out.push_back(',');
            }
            first = false;
            item.DumpTo(out);
        }
        out.push_back(']');
    }
    else
    {
        out.push_back('{');
        bool first = true;
        for (const auto& member : std::get<Object>(m_Value))
        {
            if (!first)
            {
                out.push_back(',');
            }
            first = false;
            DumpString(out, member.first);
            out.push_back(':');
            member.second.DumpTo(out);
        }
        out.push_back('}');
    }
}

} // namespace klina::common
