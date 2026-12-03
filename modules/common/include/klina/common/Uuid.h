#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace klina::common
{

// RFC 4122 version 4 UUID. Used as the value type of semantic IDs.
class Uuid
{
public:
    using Bytes = std::array<std::uint8_t, 16>;

    Uuid() = default;
    explicit Uuid(Bytes bytes) : bytes_(bytes) {}

    static Uuid Generate();
    static Uuid Nil() { return Uuid(); }
    static bool TryParse(std::string_view text, Uuid& out);

    const Bytes& BytesView() const noexcept { return bytes_; }
    bool IsNil() const noexcept;
    std::string ToString() const;

    friend bool operator==(const Uuid& lhs, const Uuid& rhs) { return lhs.bytes_ == rhs.bytes_; }
    friend bool operator!=(const Uuid& lhs, const Uuid& rhs) { return !(lhs == rhs); }
    friend bool operator<(const Uuid& lhs, const Uuid& rhs) { return lhs.bytes_ < rhs.bytes_; }

private:
    Bytes bytes_{};
};

} // namespace klina::common

namespace std
{
template <>
struct hash<klina::common::Uuid>
{
    size_t operator()(const klina::common::Uuid& value) const noexcept;
};
} // namespace std
