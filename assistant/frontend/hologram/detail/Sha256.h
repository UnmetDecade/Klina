#pragma once

#include <cstddef>
#include <string>

#include "klina/artifacts/Sha256.h"

namespace klina::hologram::detail
{

// Compatibility facade over the single SHA-256 implementation in
// klina_artifacts. The asset registry and the artifact validator must agree on
// the same digest, so this header owns no algorithm of its own.
inline std::string Sha256Hex(const void* data, std::size_t size)
{
    return ::klina::artifacts::Sha256Hex(data, size);
}

inline std::string Sha256Hex(const std::string& bytes)
{
    return ::klina::artifacts::Sha256Hex(bytes);
}

inline bool Sha256FileHex(const std::string& path,
                          std::string& out,
                          std::string& error)
{
    return ::klina::artifacts::Sha256FileHex(path, out, error);
}

} // namespace klina::hologram::detail
