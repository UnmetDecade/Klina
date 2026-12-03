#include "klina/artifacts/Sha256.h"

#include <cstdint>
#include <fstream>
#include <sstream>
#include <vector>

namespace klina::artifacts
{

namespace
{

constexpr std::uint32_t kRound[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

std::uint32_t RotateRight(std::uint32_t value, int bits)
{
    return (value >> bits) | (value << (32 - bits));
}

void Transform(std::uint32_t hash[8], const unsigned char block[64])
{
    std::uint32_t w[64] = {};
    for (int i = 0; i < 16; ++i)
    {
        w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24)
             | (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16)
             | (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8)
             | static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i)
    {
        const std::uint32_t s0 = RotateRight(w[i - 15], 7)
                               ^ RotateRight(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = RotateRight(w[i - 2], 17)
                               ^ RotateRight(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = hash[0];
    std::uint32_t b = hash[1];
    std::uint32_t c = hash[2];
    std::uint32_t d = hash[3];
    std::uint32_t e = hash[4];
    std::uint32_t f = hash[5];
    std::uint32_t g = hash[6];
    std::uint32_t h = hash[7];

    for (int i = 0; i < 64; ++i)
    {
        const std::uint32_t s1 =
            RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
        const std::uint32_t choice = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = h + s1 + choice + kRound[i] + w[i];
        const std::uint32_t s0 =
            RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    hash[0] += a;
    hash[1] += b;
    hash[2] += c;
    hash[3] += d;
    hash[4] += e;
    hash[5] += f;
    hash[6] += g;
    hash[7] += h;
}

} // namespace

std::string Sha256Hex(const void* data, std::size_t size)
{
    std::uint32_t hash[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };

    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    std::size_t offset = 0;
    for (; offset + 64 <= size; offset += 64)
    {
        Transform(hash, bytes + offset);
    }

    const std::size_t remaining = size - offset;
    unsigned char tail[128] = {};
    for (std::size_t i = 0; i < remaining; ++i)
    {
        tail[i] = bytes[offset + i];
    }
    tail[remaining] = 0x80u;
    const std::size_t padded =
        remaining < 56 ? 64 : 128;
    const std::uint64_t bitLength = static_cast<std::uint64_t>(size) * 8u;
    for (int i = 0; i < 8; ++i)
    {
        tail[padded - 1 - i] =
            static_cast<unsigned char>((bitLength >> (i * 8)) & 0xffu);
    }
    Transform(hash, tail);
    if (padded == 128)
    {
        Transform(hash, tail + 64);
    }

    static const char kHex[] = "0123456789abcdef";
    std::string output;
    output.reserve(64);
    for (std::uint32_t word : hash)
    {
        for (int shift = 28; shift >= 0; shift -= 4)
        {
            output.push_back(kHex[(word >> shift) & 0xfu]);
        }
    }
    return output;
}

std::string Sha256Hex(const std::string& bytes)
{
    return Sha256Hex(bytes.data(), bytes.size());
}

bool Sha256FileHex(const std::string& path,
                   std::string& out,
                   std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = "cannot open " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (!in.good() && !in.eof())
    {
        error = "cannot read " + path;
        return false;
    }
    const std::string bytes = buffer.str();
    out = Sha256Hex(bytes);
    return true;
}

} // namespace klina::artifacts
