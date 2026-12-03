#include "klina/common/Uuid.h"

#include <array>
#include <cstdio>
#include <random>

namespace klina::common
{
namespace
{

constexpr char kHexDigits[] = "0123456789abcdef";

int HexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

} // namespace

Uuid Uuid::Generate()
{
    std::random_device device;
    std::mt19937_64 engine((static_cast<std::uint64_t>(device()) << 32) ^ device());

    Bytes bytes{};
    for (std::size_t i = 0; i < bytes.size(); i += 8)
    {
        const std::uint64_t chunk = engine();
        for (std::size_t j = 0; j < 8 && i + j < bytes.size(); ++j)
            bytes[i + j] = static_cast<std::uint8_t>((chunk >> (j * 8)) & 0xFFu);
    }

    // RFC 4122 version 4 and variant bits.
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0Fu) | 0x40u);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3Fu) | 0x80u);
    return Uuid(bytes);
}

bool Uuid::TryParse(std::string_view text, Uuid& out)
{
    if (text.size() != 36)
        return false;
    if (text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-')
        return false;

    Bytes bytes{};
    std::size_t byte_index = 0;
    for (std::size_t i = 0; i < text.size();)
    {
        if (text[i] == '-')
        {
            ++i;
            continue;
        }
        if (i + 1 >= text.size())
            return false;
        const int high = HexValue(text[i]);
        const int low = HexValue(text[i + 1]);
        if (high < 0 || low < 0)
            return false;
        bytes[byte_index++] = static_cast<std::uint8_t>((high << 4) | low);
        i += 2;
    }

    if (byte_index != bytes.size())
        return false;
    out = Uuid(bytes);
    return true;
}

bool Uuid::IsNil() const noexcept
{
    for (const std::uint8_t byte : bytes_)
    {
        if (byte != 0)
            return false;
    }
    return true;
}

std::string Uuid::ToString() const
{
    std::string text;
    text.reserve(36);
    for (std::size_t i = 0; i < bytes_.size(); ++i)
    {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            text.push_back('-');
        text.push_back(kHexDigits[bytes_[i] >> 4]);
        text.push_back(kHexDigits[bytes_[i] & 0x0Fu]);
    }
    return text;
}

} // namespace klina::common

namespace std
{

size_t hash<klina::common::Uuid>::operator()(const klina::common::Uuid& value) const noexcept
{
    // FNV-1a over the 16 bytes; stable across runs and platforms.
    size_t result = 1469598103934665603ull;
    for (const std::uint8_t byte : value.BytesView())
    {
        result ^= byte;
        result *= 1099511628211ull;
    }
    return result;
}

} // namespace std
