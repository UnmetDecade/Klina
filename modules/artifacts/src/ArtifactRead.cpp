#include "klina/artifacts/ArtifactRead.h"

#include "klina/artifacts/ArtifactStore.h"
#include "klina/artifacts/Sha256.h"

#include <filesystem>
#include <fstream>
#include <system_error>

namespace klina::artifacts
{
namespace fs = std::filesystem;
namespace
{

constexpr std::size_t kMaxManifestBytes = 32u * 1024u;
constexpr std::size_t kMaxFiles = 64u;

void Fail(std::string& code, std::string& error, const char* failure_code,
          std::string message)
{
    code = failure_code;
    error = std::move(message);
}

bool ReadManifest(const std::string& root, const std::string& artifact_id,
                  std::string& manifest, std::string& error_code,
                  std::string& error)
{
    if (!IsSafeArtifactId(artifact_id))
    {
        Fail(error_code, error, kReadErrorUnsafe,
             "artifact_id is missing or unsafe");
        return false;
    }
    std::error_code ec;
    const fs::path root_path(root);
    if (!fs::is_directory(root_path, ec) || ec)
    {
        Fail(error_code, error, kReadErrorUnavailable,
             "display artifact root is not a directory");
        return false;
    }
    const fs::path canonical_root = fs::canonical(root_path, ec);
    if (ec)
    {
        Fail(error_code, error, kReadErrorUnavailable,
             "cannot canonicalize display artifact root");
        return false;
    }
    const fs::path directory = canonical_root / artifact_id;
    const fs::file_status dir_status = fs::symlink_status(directory, ec);
    if (ec || !fs::is_directory(dir_status) || fs::is_symlink(dir_status))
    {
        Fail(error_code, error, kReadErrorNotFound,
             "display artifact directory is missing or not a directory");
        return false;
    }
    const std::string canonical_dir = fs::canonical(directory, ec).string();
    if (ec || canonical_dir != directory.string())
    {
        Fail(error_code, error, kReadErrorUnsafe,
             "display artifact directory escapes the store root");
        return false;
    }
    const fs::path manifest_path = directory / "display.manifest.json";
    const fs::file_status manifest_status =
        fs::symlink_status(manifest_path, ec);
    if (ec || !fs::is_regular_file(manifest_status)
        || fs::is_symlink(manifest_status))
    {
        Fail(error_code, error, kReadErrorNotFound,
             "display manifest is missing or not a regular file");
        return false;
    }
    const std::uintmax_t size = fs::file_size(manifest_path, ec);
    if (ec || size == 0 || size > kMaxManifestBytes)
    {
        Fail(error_code, error, kReadErrorTooLarge,
             "display manifest is empty or over budget");
        return false;
    }
    std::ifstream input(manifest_path, std::ios::binary);
    if (!input)
    {
        Fail(error_code, error, kReadErrorUnavailable,
             "cannot open display manifest");
        return false;
    }
    manifest.assign(static_cast<std::size_t>(size), '\0');
    input.read(manifest.data(), static_cast<std::streamsize>(size));
    if (!input)
    {
        Fail(error_code, error, kReadErrorUnavailable,
             "cannot read display manifest");
        return false;
    }
    return true;
}

bool LooksTextual(const std::string& mime)
{
    return mime.rfind("text/", 0) == 0 || mime == "application/json"
        || mime == "image/svg+xml" || mime == "model/gltf+json";
}

bool IsUtf8(const std::string& bytes)
{
    std::size_t index = 0;
    while (index < bytes.size())
    {
        const unsigned char lead = static_cast<unsigned char>(bytes[index]);
        std::size_t extra = 0;
        if (lead < 0x80u)
        {
            ++index;
            continue;
        }
        if ((lead & 0xE0u) == 0xC0u) extra = 1;
        else if ((lead & 0xF0u) == 0xE0u) extra = 2;
        else if ((lead & 0xF8u) == 0xF0u) extra = 3;
        else return false;
        if (index + extra >= bytes.size())
        {
            return false;
        }
        for (std::size_t offset = 1; offset <= extra; ++offset)
        {
            const unsigned char ch =
                static_cast<unsigned char>(bytes[index + offset]);
            if ((ch & 0xC0u) != 0x80u)
            {
                return false;
            }
        }
        index += extra + 1;
    }
    return true;
}

std::string Base64(const std::string& bytes)
{
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t index = 0;
    while (index + 2 < bytes.size())
    {
        const std::uint32_t chunk =
            (static_cast<unsigned char>(bytes[index]) << 16)
            | (static_cast<unsigned char>(bytes[index + 1]) << 8)
            | static_cast<unsigned char>(bytes[index + 2]);
        out.push_back(kAlphabet[(chunk >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 6) & 0x3Fu]);
        out.push_back(kAlphabet[chunk & 0x3Fu]);
        index += 3;
    }
    const std::size_t remaining = bytes.size() - index;
    if (remaining == 1)
    {
        const std::uint32_t chunk =
            static_cast<unsigned char>(bytes[index]) << 16;
        out.push_back(kAlphabet[(chunk >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 12) & 0x3Fu]);
        out.push_back('=');
        out.push_back('=');
    }
    else if (remaining == 2)
    {
        const std::uint32_t chunk =
            (static_cast<unsigned char>(bytes[index]) << 16)
            | (static_cast<unsigned char>(bytes[index + 1]) << 8);
        out.push_back(kAlphabet[(chunk >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(chunk >> 6) & 0x3Fu]);
        out.push_back('=');
    }
    return out;
}

} // namespace

bool ReadArtifactFile(const std::string& root,
                      const std::string& artifact_id,
                      const std::string& relative,
                      const Limits& limits,
                      std::size_t max_response_bytes,
                      ArtifactReadResult& out,
                      std::string& error_code,
                      std::string& error)
{
    if (!IsSafeRelativePath(relative))
    {
        Fail(error_code, error, kReadErrorUnsafe,
             "path is not a safe relative artifact path");
        return false;
    }
    std::string manifest;
    if (!ReadManifest(root, artifact_id, manifest, error_code, error))
    {
        return false;
    }
    const ParseResult parsed =
        ParseArtifactManifest(manifest, kMaxManifestBytes, kMaxFiles,
                              limits.max_artifact_bytes);
    if (!parsed.ok)
    {
        Fail(error_code, error, kReadErrorInvalid, parsed.error);
        return false;
    }
    if (parsed.artifact.artifact_id != artifact_id)
    {
        Fail(error_code, error, kReadErrorInvalid,
             "display manifest names another artifact");
        return false;
    }
    bool listed = false;
    for (const ArtifactFile& file : parsed.artifact.files)
    {
        if (file.path == relative)
        {
            listed = true;
            break;
        }
    }
    if (!listed)
    {
        Fail(error_code, error, kReadErrorUnsafe,
             "file is not listed in the artifact manifest");
        return false;
    }
    ArtifactStore store(root, limits);
    ResolvedArtifact resolved;
    if (!store.Resolve(parsed.artifact, resolved, error))
    {
        Fail(error_code, error, kReadErrorHash, error);
        return false;
    }
    std::string bytes;
    std::string mime;
    if (!store.ReadFile(resolved, relative, bytes, mime, error))
    {
        Fail(error_code, error, kReadErrorUnavailable, error);
        return false;
    }
    out.artifact_id = artifact_id;
    out.path = relative;
    out.mime = mime;
    out.bytes = bytes.size();
    out.sha256 = Sha256Hex(bytes);
    out.text = LooksTextual(mime) && IsUtf8(bytes);
    out.content = out.text ? bytes : Base64(bytes);
    if (out.content.size() > max_response_bytes)
    {
        Fail(error_code, error, kReadErrorTooLarge,
             "file exceeds the single-response budget");
        return false;
    }
    return true;
}

} // namespace klina::artifacts
