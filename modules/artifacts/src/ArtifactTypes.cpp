#include "klina/artifacts/ArtifactTypes.h"

#include "klina/common/Json.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace klina::artifacts
{
namespace
{

constexpr std::size_t kMaxPathBytes = 256;
constexpr std::size_t kMaxIdBytes = 96;

bool IsHexDigest(const std::string& value)
{
    if (value.size() != 64u)
    {
        return false;
    }
    for (const char ch : value)
    {
        if (!std::isxdigit(static_cast<unsigned char>(ch)))
        {
            return false;
        }
    }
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

// Turn/session ids are compared, never used as paths. They still must stay
// bounded and printable so a status line or journal stays parseable.
bool IsBoundedToken(const std::string& value, std::size_t max_bytes)
{
    if (value.size() > max_bytes)
    {
        return false;
    }
    for (const unsigned char ch : value)
    {
        if (ch < 0x20u || ch == 0x7fu)
        {
            return false;
        }
    }
    return true;
}

bool HasAllowedExtension(const std::string& path)
{
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos)
    {
        return false;
    }
    const std::string extension = Lowercase(path.substr(dot));
    static const char* const kAllowed[] = {
        ".html", ".htm", ".js", ".mjs", ".css", ".json", ".svg", ".png",
        ".jpg", ".jpeg", ".webp", ".gif", ".glb", ".gltf", ".bin", ".woff",
        ".woff2", ".ttf", ".wasm", ".txt", ".csv",
    };
    for (const char* candidate : kAllowed)
    {
        if (extension == candidate)
        {
            return true;
        }
    }
    return false;
}

} // namespace

bool IsSafeRelativePath(const std::string& path)
{
    if (path.empty() || path.size() > kMaxPathBytes)
    {
        return false;
    }
    if (path.front() == '/' || path.back() == '/')
    {
        return false;
    }
    if (path.find('\\') != std::string::npos
        || path.find('\0') != std::string::npos
        || path.find(':') != std::string::npos)
    {
        return false;
    }
    std::size_t start = 0;
    while (start <= path.size())
    {
        const std::size_t slash = path.find('/', start);
        const std::string segment = path.substr(
            start, slash == std::string::npos ? std::string::npos
                                              : slash - start);
        if (segment.empty() || segment == "." || segment == "..")
        {
            return false;
        }
        for (const char ch : segment)
        {
            if (static_cast<unsigned char>(ch) < 0x20u)
            {
                return false;
            }
        }
        if (slash == std::string::npos)
        {
            break;
        }
        start = slash + 1;
    }
    return HasAllowedExtension(path);
}

bool IsSafeArtifactId(const std::string& id)
{
    if (id.empty() || id.size() > kMaxIdBytes || id.front() == '.')
    {
        return false;
    }
    for (const char ch : id)
    {
        const bool safe = std::isalnum(static_cast<unsigned char>(ch))
            || ch == '-' || ch == '_' || ch == '.';
        if (!safe)
        {
            return false;
        }
    }
    return true;
}

std::string DefaultDisplayRoot()
{
    const char* explicit_root = std::getenv("KLINA_DISPLAY_ROOT");
    if (explicit_root != nullptr && explicit_root[0] != '\0')
    {
        return explicit_root;
    }
    const char* runtime = std::getenv("KLINA_RUNTIME_DIR");
    if (runtime != nullptr && runtime[0] != '\0')
    {
        return std::string(runtime) + "/display";
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0')
    {
        return std::string(home)
            + "/Library/Application Support/Klina/display";
    }
    return "/tmp/klina-display";
}

ParseResult ParseArtifactManifest(const std::string& manifest,
                                  std::size_t max_manifest_bytes,
                                  std::size_t max_files,
                                  std::uint64_t max_total_bytes)
{
    ParseResult result;
    if (manifest.empty() || manifest.size() > max_manifest_bytes)
    {
        result.error = "display manifest missing or over budget";
        return result;
    }
    common::JsonValue value;
    common::Error parse_error;
    if (!common::JsonValue::TryParse(manifest, value, &parse_error)
        || !value.IsObject())
    {
        result.error = "display manifest is not a JSON object";
        return result;
    }
    Artifact& artifact = result.artifact;
    artifact.manifest_json = manifest;
    artifact.kind = value.StringOr("kind", std::string());
    artifact.backend = value.StringOr("backend", std::string());
    artifact.version = value.StringOr("version", std::string());
    artifact.artifact_id = value.StringOr("artifact_id", std::string());
    artifact.entry = value.StringOr("entry", std::string());
    artifact.interaction_json = value.Find("interaction") != nullptr
        ? value.Find("interaction")->Dump()
        : std::string();
    artifact.source_agent = value.StringOr("source_agent", std::string());
    artifact.created_at = value.Find("created_at") != nullptr
        ? value.Find("created_at")->AsDouble(0.0)
        : 0.0;
    artifact.turn_id = value.StringOr("turn_id", std::string());
    artifact.session_id = value.StringOr("session_id", std::string());
    artifact.role = value.StringOr("role", std::string());
    artifact.final = value.BoolOr("final", false);
    artifact.content_hash = value.StringOr("content_hash", std::string());

    if (!IsBoundedToken(artifact.turn_id, 160u)
        || !IsBoundedToken(artifact.session_id, 160u)
        || !IsBoundedToken(artifact.role, 32u))
    {
        result.error = "display turn/session/role identity is malformed";
        return result;
    }
    if (!artifact.content_hash.empty()
        && !IsHexDigest(artifact.content_hash))
    {
        result.error = "display content_hash must be a lowercase sha256";
        return result;
    }
    if (artifact.kind != "web_bundle" && artifact.kind != "svg_document"
        && artifact.kind != "glb_asset")
    {
        result.error = "unsupported display artifact kind: "
            + (artifact.kind.empty() ? std::string("<empty>") : artifact.kind);
        return result;
    }
    if (artifact.backend != "threejs" && artifact.backend != "web"
        && artifact.backend != "canvas" && artifact.backend != "glb")
    {
        result.error = "unsupported display backend: "
            + (artifact.backend.empty() ? std::string("<empty>")
                                        : artifact.backend);
        return result;
    }
    if (artifact.version.empty() || artifact.version.size() > 32u)
    {
        result.error = "display artifact version must be 1..32 bytes";
        return result;
    }
    if (!IsSafeArtifactId(artifact.artifact_id))
    {
        result.error = "display artifact_id is missing or unsafe";
        return result;
    }
    if (!IsSafeRelativePath(artifact.entry))
    {
        result.error = "display entry is not a safe relative path";
        return result;
    }
    const std::string entry_extension =
        Lowercase(artifact.entry.substr(artifact.entry.find_last_of('.')));
    if (artifact.kind == "web_bundle" && entry_extension != ".html"
        && entry_extension != ".htm")
    {
        result.error = "web_bundle entry must be .html";
        return result;
    }
    if (artifact.kind == "svg_document" && entry_extension != ".svg")
    {
        result.error = "svg_document entry must be .svg";
        return result;
    }
    if (artifact.kind == "glb_asset" && entry_extension != ".glb"
        && entry_extension != ".gltf")
    {
        result.error = "glb_asset entry must be .glb or .gltf";
        return result;
    }
    const common::JsonValue* files = value.Find("files");
    if (files == nullptr || !files->IsArray() || files->Items().empty())
    {
        result.error = "display manifest needs a non-empty files array";
        return result;
    }
    if (files->Items().size() > max_files)
    {
        result.error = "display manifest lists too many files";
        return result;
    }
    std::uint64_t total = 0;
    bool entry_listed = false;
    for (const common::JsonValue& item : files->Items())
    {
        if (!item.IsObject())
        {
            result.error = "display file entry must be an object";
            return result;
        }
        ArtifactFile file;
        file.path = item.StringOr("path", std::string());
        file.bytes = static_cast<std::uint64_t>(
            std::max<std::int64_t>(0, item.IntOr("bytes", 0)));
        file.sha256 = item.StringOr("sha256", std::string());
        if (!IsSafeRelativePath(file.path))
        {
            result.error = "display file path is unsafe: " + file.path;
            return result;
        }
        if (file.bytes == 0 || file.bytes > max_total_bytes)
        {
            result.error = "display file is empty or over budget: "
                + file.path;
            return result;
        }
        if (!IsHexDigest(file.sha256))
        {
            result.error = "display file needs a lowercase sha256: "
                + file.path;
            return result;
        }
        total += file.bytes;
        if (total > max_total_bytes)
        {
            result.error = "display artifact exceeds the total byte budget";
            return result;
        }
        if (file.path == artifact.entry)
        {
            entry_listed = true;
        }
        artifact.files.push_back(std::move(file));
    }
    if (!entry_listed)
    {
        result.error = "display entry is not listed in files";
        return result;
    }
    result.ok = true;
    return result;
}

} // namespace klina::artifacts
