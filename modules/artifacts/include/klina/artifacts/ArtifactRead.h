#pragma once

#include "klina/artifacts/ArtifactTypes.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace klina::artifacts
{

// One file read from a published artifact, restricted to a path the artifact's
// own manifest lists. The caller receives bytes, MIME, size and digest; it
// never learns or supplies a filesystem path.
struct ArtifactReadResult
{
    std::string artifact_id;
    std::string path;
    std::string mime;
    std::uint64_t bytes = 0;
    std::string sha256;
    bool text = true;
    std::string content;  // UTF-8 text when text, otherwise base64
};

// Error codes handed back over IPC. They are stable strings, not prose.
inline constexpr const char* kReadErrorInvalid = "invalid_argument";
inline constexpr const char* kReadErrorNotFound = "not_found";
inline constexpr const char* kReadErrorUnsafe = "unsafe_path";
inline constexpr const char* kReadErrorTooLarge = "too_large";
inline constexpr const char* kReadErrorHash = "hash_mismatch";
inline constexpr const char* kReadErrorUnavailable = "unavailable";

// Reads one manifest-listed file from `root/<artifact_id>`. The manifest is
// re-parsed and the whole artifact re-verified (regular files, no symlinks,
// source directory and every listed file matched by size and SHA-256) before a
// byte is returned. `max_response_bytes` bounds the encoded content; binary
// content is base64-encoded, so the caller must leave room for JSON framing.
bool ReadArtifactFile(const std::string& root,
                      const std::string& artifact_id,
                      const std::string& relative,
                      const Limits& limits,
                      std::size_t max_response_bytes,
                      ArtifactReadResult& out,
                      std::string& error_code,
                      std::string& error);

} // namespace klina::artifacts
