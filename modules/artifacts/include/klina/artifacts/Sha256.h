#pragma once

#include <cstddef>
#include <string>

namespace klina::artifacts
{

// Minimal SHA-256 used by artifact manifests. Artifacts are bounded to a few
// MiB, so the whole file is hashed in one pass and no streaming state is
// exposed. The desktop ArtifactStore and the daemon's read service share this
// implementation; there is no second copy.
std::string Sha256Hex(const void* data, std::size_t size);
std::string Sha256Hex(const std::string& bytes);

bool Sha256FileHex(const std::string& path,
                   std::string& out,
                   std::string& error);

} // namespace klina::artifacts
