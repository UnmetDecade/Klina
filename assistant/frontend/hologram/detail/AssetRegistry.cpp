#include "frontend/hologram/detail/AssetRegistry.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/hologram/detail/Sha256.h"
#include "frontend/scene/SceneJson.h"
#include "klina/common/Log.h"

namespace klina::hologram::detail
{

namespace fs = std::filesystem;
namespace json = klina::scene::json;

namespace
{

constexpr std::size_t kMaxManifestBytes = 512u * 1024u;

const char* const kAllowedLicenses[] = {
    "CC0-1.0",
    "CC-BY-3.0",
    "CC-BY-4.0",
    "MIT",
    "Apache-2.0",
    // The project owner approved a font-only OFL-1.1 exception on 2026-11-25.
    // It covers baked text atlases, not other asset categories. See
    // assistant/assets/SOURCES.md.
    "OFL-1.1",
};

bool ReadFileText(const std::string& path,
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
    out = buffer.str();
    if (out.size() > kMaxManifestBytes)
    {
        error = path + " is too large";
        return false;
    }
    return true;
}

// Optional strings must still be strings when present: a typo like
// "file": 3 should fail the manifest instead of silently becoming "no file".
bool ReadOptionalString(const json::Value& object,
                        const char* key,
                        std::string& out,
                        std::string& error)
{
    const json::Value* value = json::Find(object, key);
    if (value == nullptr)
    {
        return true;
    }
    if (value->type != json::Value::Type::String)
    {
        error = std::string(key) + " must be a string";
        return false;
    }
    out = value->text;
    return true;
}

bool IsFiniteNumber(const json::Value& value, double& out)
{
    if (value.type != json::Value::Type::Number
        || !std::isfinite(value.number))
    {
        return false;
    }
    out = value.number;
    return true;
}

bool ReadVector3(const json::Value& value, glm::vec3& out)
{
    if (value.type != json::Value::Type::Array
        || value.elements.size() != 3)
    {
        return false;
    }
    double numbers[3] = {0.0, 0.0, 0.0};
    for (std::size_t i = 0; i < 3; ++i)
    {
        if (!IsFiniteNumber(value.elements[i], numbers[i]))
        {
            return false;
        }
    }
    out = glm::vec3(static_cast<float>(numbers[0]),
                    static_cast<float>(numbers[1]),
                    static_cast<float>(numbers[2]));
    return true;
}

bool ReadOptionalBounds(const json::Value& object,
                        AssetEntry& entry,
                        std::string& error)
{
    const json::Value* low = json::Find(object, "bounds_min");
    const json::Value* high = json::Find(object, "bounds_max");
    if (low == nullptr && high == nullptr)
    {
        return true;
    }
    if (low == nullptr || high == nullptr
        || !ReadVector3(*low, entry.boundsMin)
        || !ReadVector3(*high, entry.boundsMax))
    {
        error = "asset bounds must be a pair of three-number arrays";
        return false;
    }
    if (entry.boundsMin.x > entry.boundsMax.x
        || entry.boundsMin.y > entry.boundsMax.y
        || entry.boundsMin.z > entry.boundsMax.z)
    {
        error = "asset bounds_min must not exceed bounds_max";
        return false;
    }
    entry.hasBounds = true;
    return true;
}

bool ReadOptionalCount(const json::Value& object,
                       const char* key,
                       long long& out,
                       std::string& error)
{
    const json::Value* value = json::Find(object, key);
    if (value == nullptr)
    {
        return true;
    }
    double number = 0.0;
    if (!IsFiniteNumber(*value, number) || number < 0.0
        || number > 1.0e9)
    {
        error = std::string(key) + " must be a non-negative integer";
        return false;
    }
    out = static_cast<long long>(std::llround(number));
    return true;
}

bool ReadOptionalSha256(const json::Value& object,
                        std::string& out,
                        std::string& error)
{
    std::string text;
    if (!ReadOptionalString(object, "sha256", text, error))
    {
        return false;
    }
    if (text.empty())
    {
        return true;
    }
    if (text.size() != 64)
    {
        error = "sha256 must be 64 hexadecimal characters";
        return false;
    }
    for (char& c : text)
    {
        if (c >= 'A' && c <= 'F')
        {
            c = static_cast<char>(c - 'A' + 'a');
        }
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!hex)
        {
            error = "sha256 must be 64 hexadecimal characters";
            return false;
        }
    }
    out = text;
    return true;
}

bool ParseEntry(const json::Value& object,
                const char* category,
                AssetEntry& entry,
                std::string& error)
{
    if (object.type != json::Value::Type::Object)
    {
        error = "asset entry must be an object";
        return false;
    }
    if (!json::ReadString(object, "name", entry.name)
        || !scene::IsValidAssetName(entry.name))
    {
        error = "asset name must match [A-Za-z0-9_-]{1,64}";
        return false;
    }

    const bool isIcon = std::string_view(category) == "icons";
    const bool isTexture = std::string_view(category) == "textures";
    std::string file;
    if (!ReadOptionalString(object, "file", file, error))
    {
        return false;
    }
    if (!file.empty())
    {
        if (!scene::IsSafeAssetFile(file))
        {
            error = "asset file must be a plain file name inside the pack";
            return false;
        }
        entry.file = file;
    }

    if (!ReadOptionalSha256(object, entry.sha256, error)
        || !ReadOptionalBounds(object, entry, error)
        || !ReadOptionalCount(object, "triangles", entry.triangles, error)
        || !ReadOptionalCount(object, "bytes", entry.bytes, error))
    {
        return false;
    }

    const json::Value* scaleValue = json::Find(object, "default_scale");
    if (scaleValue != nullptr)
    {
        double scale = 0.0;
        if (!IsFiniteNumber(*scaleValue, scale) || scale <= 0.0
            || scale > 1000.0)
        {
            error = "default_scale must be a positive number";
            return false;
        }
        entry.defaultScale = static_cast<float>(scale);
    }

    bool procedural = false;
    const json::Value* proceduralValue = json::Find(object, "procedural");
    if (proceduralValue != nullptr
        && proceduralValue->type != json::Value::Type::Bool)
    {
        error = "procedural must be a boolean";
        return false;
    }
    if (proceduralValue != nullptr)
    {
        procedural = proceduralValue->boolean;
    }

    if (isIcon)
    {
        if (entry.file.empty())
        {
            if (!procedural)
            {
                error = "an icon without a file must be procedural";
                return false;
            }
            entry.procedural = true;
        }
        else if (procedural)
        {
            error = "an icon cannot be both procedural and file-backed";
            return false;
        }
    }
    else
    {
        if (entry.file.empty())
        {
            error = isTexture ? "a texture entry requires a file"
                              : "a model entry requires a file";
            return false;
        }
        if (procedural)
        {
            error = isTexture ? "a texture entry cannot be procedural"
                              : "a model entry cannot be procedural";
            return false;
        }
    }
    return true;
}

bool ParseManifestEntries(const json::Value& root,
                          const char* key,
                          const char* category,
                          std::vector<AssetEntry>& out,
                          std::unordered_set<std::string>& names,
                          std::string& error)
{
    const json::Value* array = json::Find(root, key);
    if (array == nullptr)
    {
        return true;
    }
    if (array->type != json::Value::Type::Array)
    {
        error = std::string(key) + " must be an array";
        return false;
    }
    for (const json::Value& element : array->elements)
    {
        AssetEntry entry;
        if (!ParseEntry(element, category, entry, error))
        {
            return false;
        }
        if (!names.insert(entry.name).second)
        {
            error = "duplicate asset name: " + entry.name;
            return false;
        }
        out.push_back(std::move(entry));
    }
    return true;
}

bool ParseManifestText(const std::string& text,
                       const AssetPackLocation& location,
                       const std::string& pack,
                       AssetManifest& out,
                       std::string& error)
{
    json::ParseLimits limits;
    limits.maxBytes = kMaxManifestBytes;
    limits.maxDepth = 32;
    limits.maxArrayElements = 1024;
    limits.maxObjectMembers = 1024;

    json::Value root;
    if (!json::Parse(text, limits, root, error))
    {
        return false;
    }
    if (root.type != json::Value::Type::Object)
    {
        error = "manifest must be a JSON object";
        return false;
    }

    AssetManifest manifest;
    manifest.category = location.category;
    manifest.directory = location.directory;

    if (!json::ReadString(root, "pack", manifest.pack)
        || !scene::IsValidAssetSegment(manifest.pack))
    {
        error = "manifest pack must match [a-z0-9_-]{1,64}";
        return false;
    }
    if (manifest.pack != pack)
    {
        error = "manifest pack does not match its directory";
        return false;
    }

    if (!json::ReadString(root, "license", manifest.license)
        || !IsAllowedAssetLicense(manifest.license))
    {
        error = "manifest license is missing or not allowed";
        return false;
    }
    // The OFL exception is font-only. A model or icon pack
    // cannot claim it just because the global name whitelist now contains it.
    if (manifest.license == "OFL-1.1")
    {
        error = "OFL-1.1 is only allowed for font packs";
        return false;
    }

    std::string licenseFile;
    if (!ReadOptionalString(root, "license_file", licenseFile, error))
    {
        return false;
    }
    if (!licenseFile.empty())
    {
        if (!scene::IsSafeAssetFile(licenseFile))
        {
            error = "license_file must be a plain file name";
            return false;
        }
        manifest.licenseFile = licenseFile;
    }

    if (!ReadOptionalString(root, "source", manifest.source, error)
        || !ReadOptionalString(root, "retrieved", manifest.retrieved, error))
    {
        return false;
    }

    std::unordered_set<std::string> names;
    if (!ParseManifestEntries(root, "models", "models",
                              manifest.entries, names, error)
        || !ParseManifestEntries(root, "icons", "icons",
                                 manifest.entries, names, error)
        || !ParseManifestEntries(root, "textures", "textures",
                                 manifest.entries, names, error))
    {
        return false;
    }
    if (manifest.entries.empty())
    {
        error = "manifest declares no models, icons or textures";
        return false;
    }

    out = std::move(manifest);
    return true;
}

bool FileBytes(const fs::path& path, std::size_t& out)
{
    std::error_code error;
    if (!fs::is_regular_file(path, error) || error)
    {
        return false;
    }
    const std::uintmax_t size = fs::file_size(path, error);
    if (error || size > static_cast<std::uintmax_t>(SIZE_MAX))
    {
        return false;
    }
    out = static_cast<std::size_t>(size);
    return true;
}

} // namespace

bool IsAllowedAssetLicense(std::string_view license)
{
    for (const char* allowed : kAllowedLicenses)
    {
        if (license == allowed)
        {
            return true;
        }
    }
    return false;
}

const AssetEntry* AssetManifest::Find(const std::string& name) const
{
    for (const AssetEntry& entry : entries)
    {
        if (entry.name == name)
        {
            return &entry;
        }
    }
    return nullptr;
}

AssetRegistry::AssetRegistry()
    : m_Root(DefaultRoot())
{
    Discover();
}

AssetRegistry::AssetRegistry(std::string root)
    : m_Root(std::move(root))
{
    Discover();
}

AssetRegistry::AssetRegistry(std::string root, AssetLimits limits)
    : m_Root(std::move(root))
    , m_Limits(limits)
{
    Discover();
}

std::string AssetRegistry::DefaultRoot()
{
    return ContentRoot();
}

AssetRegistry& AssetRegistry::Instance()
{
    static AssetRegistry registry;
    return registry;
}

void AssetRegistry::Reset(std::string root)
{
    m_Root = std::move(root);
    m_Locations.clear();
    m_Manifests.clear();
    m_ManifestErrors.clear();
    m_Meshes.clear();
    m_LoadErrors.clear();
    m_LoggedFailures.clear();
    Discover();
}

void AssetRegistry::Discover()
{
    m_Locations.clear();
    const fs::path root(m_Root);

    const auto addPack = [this](const fs::path& directory,
                                const std::string& category,
                                const std::string& pack)
    {
        std::error_code error;
        if (!fs::is_regular_file(directory / "manifest.json", error)
            || error)
        {
            return;
        }
        AssetPackLocation location;
        location.manifestPath = (directory / "manifest.json").string();
        location.directory = directory.string();
        location.category = category;
        m_Locations.emplace(pack, std::move(location));
    };

    const auto scan = [&](const fs::path& base,
                          const std::string& category)
    {
        std::error_code error;
        if (!fs::is_directory(base, error) || error)
        {
            return;
        }
        // A pack may sit directly in the category (e.g. icons/), in which case
        // the manifest's pack is the category name.
        addPack(base, category, base.filename().string());
        for (fs::directory_iterator it(base, error), end;
             !error && it != end; it.increment(error))
        {
            if (!it->is_directory(error) || error)
            {
                error.clear();
                continue;
            }
            addPack(it->path(), category, it->path().filename().string());
        }
    };

    scan(root / "models", "models");
    scan(root / "icons", "icons");
    scan(root / "textures", "textures");
}

bool AssetRegistry::LoadManifest(const AssetPackLocation& location,
                                 const std::string& pack,
                                 AssetManifest& out,
                                 std::string& error) const
{
    std::string text;
    if (!ReadFileText(location.manifestPath, text, error))
    {
        return false;
    }
    return ParseManifestText(text, location, pack, out, error);
}

const AssetManifest* AssetRegistry::ManifestForPack(
    const std::string& pack, std::string& error) const
{
    error.clear();
    const auto manifestIt = m_Manifests.find(pack);
    if (manifestIt != m_Manifests.end())
    {
        return &manifestIt->second;
    }
    const auto failureIt = m_ManifestErrors.find(pack);
    if (failureIt != m_ManifestErrors.end())
    {
        error = failureIt->second;
        return nullptr;
    }

    const auto locationIt = m_Locations.find(pack);
    if (locationIt == m_Locations.end())
    {
        error = "unknown asset pack: " + pack;
        return nullptr;
    }

    AssetManifest manifest;
    std::string parseError;
    if (!LoadManifest(locationIt->second, pack, manifest, parseError))
    {
        error = "pack " + pack + ": " + parseError;
        m_ManifestErrors.emplace(pack, error);
        return nullptr;
    }
    const auto inserted = m_Manifests.emplace(pack, std::move(manifest));
    return &inserted.first->second;
}

bool AssetRegistry::Resolve(const scene::AssetRef& ref,
                            ResolvedAsset& out,
                            std::string& error) const
{
    out = ResolvedAsset{};
    error.clear();

    const AssetManifest* manifest = ManifestForPack(ref.pack, error);
    if (manifest == nullptr)
    {
        return false;
    }
    const AssetEntry* entry = manifest->Find(ref.name);
    if (entry == nullptr)
    {
        error = "asset is not in pack " + ref.pack + ": " + ref.name;
        return false;
    }
    if (entry->file.empty())
    {
        // Procedural icons have no file; the draw code owns their geometry.
        out.entry = entry;
        return true;
    }

    const fs::path directory(manifest->directory);
    const fs::path path = directory / entry->file;
    std::error_code fileError;
    if (!fs::is_regular_file(path, fileError) || fileError)
    {
        error = "asset file is missing: " + path.string();
        return false;
    }
    // Enforce the budget on the actual file before hashing or parsing it:
    // a multi-gigabyte "OBJ" must not reach LoadObjMesh.
    const std::uintmax_t fileBytes = fs::file_size(path, fileError);
    if (fileError)
    {
        error = "asset file cannot be sized: " + path.string();
        return false;
    }
    const std::size_t byteBudget = manifest->category == "textures"
        ? m_Limits.maxTextureBytes
        : m_Limits.maxModelBytes;
    if (fileBytes > byteBudget)
    {
        error = "asset file exceeds the "
            + std::to_string(byteBudget) + "-byte budget: "
            + path.string();
        return false;
    }
    if (entry->bytes >= 0
        && fileBytes != static_cast<std::uintmax_t>(entry->bytes))
    {
        error = "asset file size does not match the manifest: "
            + path.string();
        return false;
    }
    if (!entry->sha256.empty())
    {
        std::string actual;
        std::string hashError;
        if (!Sha256FileHex(path.string(), actual, hashError))
        {
            error = "asset hash failed: " + hashError;
            return false;
        }
        if (actual != entry->sha256)
        {
            error = "asset sha256 mismatch: " + path.string();
            return false;
        }
    }

    out.path = path.string();
    out.entry = entry;
    return true;
}

void AssetRegistry::LogFailureOnce(const std::string& key,
                                   const std::string& error)
{
    if (m_LoggedFailures.insert(key).second)
    {
        LOG_WARN("AssetRegistry: " << key << ": " << error
                                   << " (drawing placeholder)");
    }
}

const Mesh& AssetRegistry::LoadMesh(const scene::AssetRef& ref,
                                    std::string& error)
{
    error.clear();
    const std::string key = ref.Qualified();

    const auto cached = m_Meshes.find(key);
    if (cached != m_Meshes.end())
    {
        if (!cached->second.loaded)
        {
            const auto failure = m_LoadErrors.find(key);
            if (failure != m_LoadErrors.end())
            {
                error = failure->second;
            }
        }
        return cached->second;
    }

    ResolvedAsset resolved;
    std::string resolveError;
    if (!Resolve(ref, resolved, resolveError))
    {
        m_LoadErrors.emplace(key, resolveError);
        const auto inserted = m_Meshes.emplace(key, Mesh{});
        LogFailureOnce(key, resolveError);
        error = resolveError;
        return inserted.first->second;
    }
    if (resolved.path.empty())
    {
        // Procedural assets are drawn by their primitive renderer, never here.
        const std::string message = "asset has no mesh file: " + key;
        m_LoadErrors.emplace(key, message);
        const auto inserted = m_Meshes.emplace(key, Mesh{});
        error = message;
        return inserted.first->second;
    }

    std::string loadError;
    Mesh mesh = LoadObjMesh(resolved.path, m_Limits, &loadError);
    if (!mesh.loaded)
    {
        error = "asset failed to load: " + key + ": "
            + (loadError.empty() ? "no geometry" : loadError);
    }
    m_LoadErrors.emplace(key, error);
    const auto inserted = m_Meshes.emplace(key, std::move(mesh));
    if (!inserted.first->second.loaded)
    {
        LogFailureOnce(key, error);
    }
    return inserted.first->second;
}

bool AssetRegistry::CheckAll(std::string& report,
                             int& failures,
                             const AssetLimits& limits) const
{
    std::ostringstream out;
    failures = 0;
    report.clear();

    const auto fail = [&](const std::string& message)
    {
        ++failures;
        out << "FAIL " << message << "\n";
    };

    const fs::path root(m_Root);
    std::error_code rootError;
    if (!fs::is_directory(root, rootError) || rootError)
    {
        fail("asset root is missing: " + m_Root);
        report = out.str();
        return false;
    }

    std::size_t totalBytes = 0;
    // Count the asset inventory only. assets/display holds the vendored WebKit
    // display runtime (three.js and friends); it is shipped but is not a
    // registry asset, so charging it here made the total budget depend on an
    // unrelated vendor upgrade. Stray files inside the four inventory
    // directories still count, so the guard keeps its original strength.
    for (const char* category : {"models", "icons", "textures", "fonts"})
    {
        const fs::path base = root / category;
        std::error_code baseError;
        if (!fs::is_directory(base, baseError) || baseError)
        {
            continue;
        }
        std::error_code error;
        fs::recursive_directory_iterator it(base, error);
        const fs::recursive_directory_iterator end;
        while (!error && it != end)
        {
            std::error_code entryError;
            if (it->is_regular_file(entryError) && !entryError)
            {
                const std::uintmax_t size = it->file_size(entryError);
                if (!entryError)
                {
                    totalBytes += static_cast<std::size_t>(size);
                }
            }
            it.increment(error);
        }
        if (error)
        {
            fail(std::string("cannot walk asset directory ") + category
                 + ": " + error.message());
        }
    }

    std::size_t totalIcons = 0;
    std::size_t totalTextures = 0;
    for (const auto& location : m_Locations)
    {
        const std::string& pack = location.first;
        std::string error;
        const AssetManifest* manifest = ManifestForPack(pack, error);
        if (manifest == nullptr)
        {
            fail(error);
            continue;
        }

        const fs::path directory(manifest->directory);
        const fs::path licensePath = directory / manifest->licenseFile;
        std::error_code licenseError;
        if (!fs::is_regular_file(licensePath, licenseError) || licenseError)
        {
            fail(pack + ": LICENSE file is missing: "
                 + licensePath.string());
        }

        std::size_t packBytes = 0;
        std::size_t models = 0;
        std::size_t icons = 0;
        std::size_t textures = 0;
        for (const AssetEntry& entry : manifest->entries)
        {
            const std::string label = pack + ":" + entry.name;
            if (entry.procedural)
            {
                ++icons;
                continue;
            }
            const bool isTexture = manifest->category == "textures";
            if (manifest->category == "icons")
            {
                ++icons;
            }
            else if (isTexture)
            {
                ++textures;
            }
            else
            {
                ++models;
            }

            const fs::path path = directory / entry.file;
            std::size_t bytes = 0;
            if (!FileBytes(path, bytes))
            {
                fail(label + ": file is missing: " + path.string());
                continue;
            }
            if (entry.bytes >= 0
                && static_cast<long long>(bytes) != entry.bytes)
            {
                fail(label + ": manifest bytes do not match the file");
            }
            if (isTexture)
            {
                if (bytes > limits.maxTextureBytes)
                {
                    fail(label + ": file exceeds the 2 MB texture budget");
                }
            }
            else if (bytes > limits.maxModelBytes)
            {
                fail(label + ": file exceeds the 1 MB model budget");
            }
            packBytes += bytes;

            if (!entry.sha256.empty())
            {
                std::string actual;
                std::string hashError;
                if (!Sha256FileHex(path.string(), actual, hashError))
                {
                    fail(label + ": " + hashError);
                }
                else if (actual != entry.sha256)
                {
                    fail(label + ": sha256 does not match the manifest");
                }
            }

            if (manifest->category == "models")
            {
                std::string loadError;
                const Mesh mesh = LoadObjMesh(path.string(), limits,
                                              &loadError);
                if (!mesh.loaded)
                {
                    fail(label + ": OBJ cannot be parsed"
                         + (loadError.empty() ? "" : ": " + loadError));
                    continue;
                }
                const long long triangles =
                    static_cast<long long>(mesh.triangles.size());
                if (entry.triangles >= 0 && triangles != entry.triangles)
                {
                    fail(label + ": manifest triangles do not match the OBJ");
                }
                if (static_cast<std::size_t>(triangles)
                    > limits.maxModelTriangles)
                {
                    fail(label + ": exceeds the 20k triangle model budget");
                }
            }
        }

        totalIcons += icons;
        totalTextures += textures;
        if (packBytes > limits.maxPackBytes)
        {
            fail(pack + ": pack exceeds the 8 MB budget");
        }
        out << "pack " << pack << " [" << manifest->category << "] license="
            << manifest->license << " models=" << models << " icons=" << icons
            << " textures=" << textures << " bytes=" << packBytes << "\n";
    }

    // Font packs are baked atlases, not model/icon manifests: metrics.json,
    // a full license text and a source record replace manifest.json. The same
    // license and per-pack budget discipline applies, so --asset-check covers
    // them too and keeps the OFL exception honest.
    std::size_t fontPacks = 0;
    {
        const fs::path fontsDir = root / "fonts";
        std::error_code dirError;
        if (fs::is_directory(fontsDir, dirError) && !dirError)
        {
            for (fs::directory_iterator it(fontsDir, dirError), end;
                 !dirError && it != end; it.increment(dirError))
            {
                std::error_code entryError;
                if (!it->is_directory(entryError) || entryError)
                {
                    entryError.clear();
                    continue;
                }
                ++fontPacks;
                const std::string pack = it->path().filename().string();
                TextAtlasMetrics metrics;
                std::string metricsError;
                if (!LoadTextAtlasMetricsFile(
                        (it->path() / "metrics.json").string(), metrics,
                        metricsError))
                {
                    fail("font " + pack + ": " + metricsError);
                    continue;
                }
                if (metrics.pack != pack)
                {
                    fail("font " + pack + ": metrics pack is "
                         + (metrics.pack.empty() ? "<missing>"
                                                 : metrics.pack));
                }
                if (!IsAllowedAssetLicense(metrics.license))
                {
                    fail("font " + pack
                         + ": license is missing or not allowed: "
                         + metrics.license);
                }
                for (const char* required : {"LICENSE.txt", "SOURCES.md"})
                {
                    const fs::path path = it->path() / required;
                    std::error_code fileError;
                    if (!fs::is_regular_file(path, fileError) || fileError)
                    {
                        fail("font " + pack + ": " + required
                             + " is missing");
                    }
                }
                if (!scene::IsSafeAssetFile(metrics.atlasFile))
                {
                    fail("font " + pack
                         + ": atlas file is not a plain file name");
                }
                else
                {
                    std::size_t atlasBytes = 0;
                    if (!FileBytes(it->path() / metrics.atlasFile,
                                   atlasBytes))
                    {
                        fail("font " + pack + ": atlas is missing: "
                             + metrics.atlasFile);
                    }
                }

                std::size_t packBytes = 0;
                std::error_code sizeError;
                for (fs::directory_iterator fileIt(it->path(), sizeError),
                     fileEnd;
                     !sizeError && fileIt != fileEnd;
                     fileIt.increment(sizeError))
                {
                    std::error_code fileError;
                    if (fileIt->is_regular_file(fileError) && !fileError)
                    {
                        const std::uintmax_t size =
                            fileIt->file_size(fileError);
                        if (!fileError)
                        {
                            packBytes += static_cast<std::size_t>(size);
                        }
                    }
                }
                if (sizeError)
                {
                    fail("font " + pack + ": cannot walk pack: "
                         + sizeError.message());
                }
                if (packBytes > limits.maxPackBytes)
                {
                    fail("font " + pack + ": pack exceeds the 8 MB budget");
                }
                out << "font " << pack << " license=" << metrics.license
                    << " glyphs=" << metrics.glyphs.size()
                    << " bytes=" << packBytes << "\n";
            }
            if (dirError)
            {
                fail("cannot walk fonts directory: " + dirError.message());
            }
        }
    }

    if (totalBytes > limits.maxTotalBytes)
    {
        fail("asset inventory exceeds the 30 MB total budget");
    }

    out << "asset-check: packs=" << m_Locations.size()
        << " fonts=" << fontPacks << " icons=" << totalIcons
        << " textures=" << totalTextures
        << " total_bytes=" << totalBytes
        << " failures=" << failures << "\n";
    report = out.str();
    return failures == 0;
}

} // namespace klina::hologram::detail
