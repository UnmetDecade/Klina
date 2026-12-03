#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "klina/common/Error.h"

namespace klina::common
{

// Minimal JSON value used by the Home Assistant adapter and the task/event
// protocol. It deliberately exposes only what those consumers need: no
// comments, no JSON5, no implicit conversions. Objects preserve no key order
// (std::map) so serialization is deterministic.
//
// The parser is bounded: nesting and input size are limited and every failure
// returns an Error instead of throwing.
class JsonValue
{
public:
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;

    static constexpr std::size_t kMaxDepth = 64;
    // One IPC envelope may carry a bounded Visual Project file response
    // (base64 of at most 4 MiB); parsing stays bounded but large enough for
    // that authenticated loopback message.
    static constexpr std::size_t kMaxInput = 16 * 1024 * 1024;

    JsonValue() : m_Value(nullptr) {}
    JsonValue(std::nullptr_t) : m_Value(nullptr) {}
    JsonValue(bool value) : m_Value(value) {}
    JsonValue(int value) : m_Value(static_cast<std::int64_t>(value)) {}
    JsonValue(std::int64_t value) : m_Value(value) {}
    JsonValue(double value) : m_Value(value) {}
    JsonValue(std::string value) : m_Value(std::move(value)) {}
    JsonValue(const char* value) : m_Value(std::string(value)) {}
    JsonValue(Array value) : m_Value(std::move(value)) {}
    JsonValue(Object value) : m_Value(std::move(value)) {}

    // Returns a null value when parsing fails. Use TryParse when the
    // distinction between a failed parse and a literal `null` matters.
    static JsonValue Parse(std::string_view text, Error* error = nullptr);
    static bool TryParse(std::string_view text, JsonValue& out,
                         Error* error = nullptr);

    bool IsNull() const { return std::holds_alternative<std::nullptr_t>(m_Value); }
    bool IsBool() const { return std::holds_alternative<bool>(m_Value); }
    bool IsInt() const
    {
        return std::holds_alternative<std::int64_t>(m_Value);
    }
    bool IsDouble() const { return std::holds_alternative<double>(m_Value); }
    bool IsNumber() const { return IsInt() || IsDouble(); }
    bool IsString() const
    {
        return std::holds_alternative<std::string>(m_Value);
    }
    bool IsArray() const { return std::holds_alternative<Array>(m_Value); }
    bool IsObject() const { return std::holds_alternative<Object>(m_Value); }

    bool AsBool(bool fallback = false) const;
    std::int64_t AsInt(std::int64_t fallback = 0) const;
    double AsDouble(double fallback = 0.0) const;
    std::string AsString(std::string fallback = {}) const;

    const Array& Items() const;
    const Object& Members() const;

    // Object lookup. Returns nullptr for a non-object or a missing key.
    const JsonValue* Find(std::string_view key) const;

    // Convenience typed lookup with a default when absent or mistyped.
    std::string StringOr(std::string_view key,
                         const std::string& fallback) const;
    std::int64_t IntOr(std::string_view key, std::int64_t fallback) const;
    bool BoolOr(std::string_view key, bool fallback) const;

    // Deterministic serialization (object keys sorted).
    std::string Dump() const;

private:
    void DumpTo(std::string& out) const;

    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string,
                 Array, Object>
        m_Value;
};

} // namespace klina::common
