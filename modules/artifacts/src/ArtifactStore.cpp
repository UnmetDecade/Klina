#include "klina/artifacts/ArtifactStore.h"

#include "klina/artifacts/Sha256.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <system_error>

namespace klina::artifacts
{
namespace fs = std::filesystem;
namespace
{

bool IsRegularFileNoSymlink(const fs::path& path, std::uint64_t& size,
                            std::string& error)
{
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec)
    {
        error = "cannot stat " + path.filename().string() + ": "
            + ec.message();
        return false;
    }
    if (fs::is_symlink(status))
    {
        error = "symbolic links are not allowed in display artifacts";
        return false;
    }
    if (!fs::is_regular_file(status))
    {
        error = "display artifact entry is not a regular file";
        return false;
    }
    const std::uintmax_t raw_size = fs::file_size(path, ec);
    if (ec)
    {
        error = "cannot size display artifact entry";
        return false;
    }
    size = static_cast<std::uint64_t>(raw_size);
    return true;
}

std::string Lowercase(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) {
                       return static_cast<char>(std::tolower(ch));
                   });
    return value;
}

} // namespace

bool ResolvedArtifact::Has(const std::string& relative) const
{
    return files.find(relative) != files.end();
}

std::string ResolvedArtifact::PathOf(const std::string& relative) const
{
    const auto found = files.find(relative);
    return found == files.end() ? std::string() : found->second;
}

ArtifactStore::ArtifactStore(std::string root, Limits limits)
    : m_Root(std::move(root))
    , m_Limits(limits)
{
}

bool ArtifactStore::CheckRoot(std::string& canonical_root,
                              std::string& error) const
{
    std::error_code ec;
    const fs::path root(m_Root);
    if (!fs::is_directory(root, ec) || ec)
    {
        error = "display artifact root is not a directory";
        return false;
    }
    canonical_root = fs::canonical(root, ec).string();
    if (ec)
    {
        error = "cannot canonicalize display artifact root";
        return false;
    }
    return true;
}

bool ArtifactStore::Resolve(const Artifact& artifact,
                            ResolvedArtifact& out,
                            std::string& error) const
{
    if (!IsSafeArtifactId(artifact.artifact_id))
    {
        error = "unsafe artifact id";
        return false;
    }
    std::string canonical_root;
    if (!CheckRoot(canonical_root, error))
    {
        return false;
    }
    const fs::path artifact_dir = fs::path(canonical_root) / artifact.artifact_id;
    std::error_code ec;
    const fs::file_status dir_status = fs::symlink_status(artifact_dir, ec);
    if (ec || !fs::is_directory(dir_status) || fs::is_symlink(dir_status))
    {
        error = "display artifact directory is missing or not a directory";
        return false;
    }
    const std::string canonical_dir = fs::canonical(artifact_dir, ec).string();
    if (ec || canonical_dir != artifact_dir.string())
    {
        error = "display artifact directory escapes the store root";
        return false;
    }
    ResolvedArtifact resolved;
    resolved.artifact = artifact;
    resolved.root = canonical_dir;
    std::uint64_t total = 0;
    for (const ArtifactFile& file : artifact.files)
    {
        if (!IsSafeRelativePath(file.path))
        {
            error = "unsafe display file path";
            return false;
        }
        const fs::path absolute = fs::path(canonical_dir) / file.path;
        // Every parent component must be a real directory, not a symlink.
        fs::path cursor = fs::path(canonical_dir);
        for (const fs::path& part : fs::path(file.path).parent_path())
        {
            cursor /= part;
            const fs::file_status parent_status = fs::symlink_status(cursor, ec);
            if (ec || !fs::is_directory(parent_status)
                || fs::is_symlink(parent_status))
            {
                error = "display artifact contains a non-directory parent";
                return false;
            }
        }
        const std::string canonical_file = fs::canonical(absolute, ec).string();
        if (ec)
        {
            // A file the manifest lists but the directory does not contain is
            // a missing resource, not a containment violation. Keep the two
            // readable as different failures for the user-facing note.
            error = (ec == std::errc::no_such_file_or_directory)
                ? "display file is missing: " + file.path
                : "cannot resolve display file " + file.path + ": "
                    + ec.message();
            return false;
        }
        if (canonical_file != absolute.string())
        {
            error = "display file escapes the artifact directory";
            return false;
        }
        std::uint64_t size = 0;
        if (!IsRegularFileNoSymlink(absolute, size, error))
        {
            return false;
        }
        if (size != file.bytes || size > m_Limits.max_file_bytes)
        {
            error = "display file size does not match the manifest: "
                + file.path;
            return false;
        }
        if (resolved.files.find(file.path) != resolved.files.end())
        {
            error = "display manifest lists a file twice: " + file.path;
            return false;
        }
        std::string digest;
        if (!Sha256FileHex(absolute.string(), digest, error))
        {
            return false;
        }
        if (Lowercase(digest) != Lowercase(file.sha256))
        {
            error = "display file hash does not match the manifest: "
                + file.path;
            return false;
        }
        total += size;
        if (total > m_Limits.max_artifact_bytes)
        {
            error = "display artifact exceeds the total byte budget";
            return false;
        }
        resolved.files.emplace(file.path, absolute.string());
    }
    if (!resolved.Has(artifact.entry))
    {
        error = "display entry is not a verified artifact file";
        return false;
    }
    out = std::move(resolved);
    return true;
}

bool ArtifactStore::ReadFile(const ResolvedArtifact& resolved,
                             const std::string& relative, std::string& bytes,
                             std::string& mime, std::string& error) const
{
    const auto found = resolved.files.find(relative);
    if (found == resolved.files.end())
    {
        error = "display asset is not listed in the manifest: " + relative;
        return false;
    }
    const ArtifactFile* manifest_file = nullptr;
    for (const ArtifactFile& file : resolved.artifact.files)
    {
        if (file.path == relative)
        {
            manifest_file = &file;
            break;
        }
    }
    if (manifest_file == nullptr)
    {
        error = "display asset is not described by the manifest: " + relative;
        return false;
    }
    if (manifest_file->bytes > m_Limits.max_file_bytes)
    {
        error = "display asset is over the file budget";
        return false;
    }
    // Open once, then verify and return the bytes read from that same
    // descriptor. Resolve's earlier hash check cannot cover a file swapped in
    // between the check and this read.
    const int fd = ::open(found->second.c_str(),
                          O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
    {
        error = "cannot open display asset: " + relative;
        return false;
    }
    struct stat info
    {
    };
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)
        || static_cast<std::uint64_t>(info.st_size) != manifest_file->bytes)
    {
        ::close(fd);
        error = "display asset size does not match the manifest: " + relative;
        return false;
    }
    bytes.assign(static_cast<std::size_t>(manifest_file->bytes), '\0');
    std::size_t offset = 0;
    while (offset < bytes.size())
    {
        const ssize_t received =
            ::read(fd, bytes.data() + offset, bytes.size() - offset);
        if (received < 0 && errno == EINTR)
        {
            continue;
        }
        if (received <= 0)
        {
            ::close(fd);
            bytes.clear();
            error = "display asset read failed: " + relative;
            return false;
        }
        offset += static_cast<std::size_t>(received);
    }
    if (::close(fd) != 0)
    {
        bytes.clear();
        error = "cannot close display asset: " + relative;
        return false;
    }
    // The digest covers exactly the bytes returned to the caller.
    if (Lowercase(Sha256Hex(bytes)) != Lowercase(manifest_file->sha256))
    {
        bytes.clear();
        error = "display file hash does not match the manifest: " + relative;
        return false;
    }
    mime = MimeFor(relative);
    return true;
}

std::string ArtifactStore::MimeFor(const std::string& path)
{
    const std::size_t dot = path.find_last_of('.');
    const std::string extension =
        dot == std::string::npos ? std::string() : Lowercase(path.substr(dot));
    if (extension == ".html" || extension == ".htm") return "text/html";
    if (extension == ".js" || extension == ".mjs") return "text/javascript";
    if (extension == ".css") return "text/css";
    if (extension == ".json") return "application/json";
    if (extension == ".svg") return "image/svg+xml";
    if (extension == ".png") return "image/png";
    if (extension == ".jpg" || extension == ".jpeg") return "image/jpeg";
    if (extension == ".webp") return "image/webp";
    if (extension == ".gif") return "image/gif";
    if (extension == ".glb") return "model/gltf-binary";
    if (extension == ".gltf") return "model/gltf+json";
    if (extension == ".bin") return "application/octet-stream";
    if (extension == ".woff") return "font/woff";
    if (extension == ".woff2") return "font/woff2";
    if (extension == ".ttf") return "font/ttf";
    if (extension == ".wasm") return "application/wasm";
    if (extension == ".csv") return "text/csv";
    return "text/plain";
}

} // namespace klina::artifacts
