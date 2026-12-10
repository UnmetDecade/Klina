#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "frontend/scene/AssetRef.h"

namespace klina::hologram::detail
{

struct Mesh;

// One model or icon declared by a pack manifest. Models always name a file;
// procedural icons carry `procedural = true` and no file.
struct AssetEntry
{
    std::string name;
    std::string file;
    std::string sha256;
    bool hasBounds = false;
    glm::vec3 boundsMin{0.0f};
    glm::vec3 boundsMax{0.0f};
    // Normalizes the model's longest bounding axis to roughly one stage unit.
    // Zero means the manifest did not specify one; the renderer then derives a
    // fit factor.
    float defaultScale = 0.0f;
    long long triangles = -1; // manifest claim, verified by --asset-check
    long long bytes = -1;     // manifest claim, verified by --asset-check
    bool procedural = false;  // icon drawn in code, no file to load
};

struct AssetManifest
{
    std::string pack;
    std::string category; // "models", "icons" or "textures"
    std::string directory; // absolute directory containing the manifest
    std::string license;
    std::string licenseFile = "LICENSE.txt";
    std::string source;
    std::string retrieved;
    std::vector<AssetEntry> entries;

    const AssetEntry* Find(const std::string& name) const;
};

// The asset license policy. Anything else is rejected before a
// pack can be used at runtime.
bool IsAllowedAssetLicense(std::string_view license);

// One budget definition shared by the offline --asset-check and every runtime
// Resolve/LoadMesh path. Keeping a single struct is what stops the CI check
// and the renderer from disagreeing about what an acceptable asset is.
struct AssetLimits
{
    std::size_t maxModelBytes = 1u * 1024u * 1024u;
    std::size_t maxModelTriangles = 20000u;
    std::size_t maxModelVertices = 200000u;
    std::size_t maxModelNormals = 200000u;
    std::size_t maxModelTexCoords = 200000u;
    // A single OBJ line longer than this is treated as malformed; it bounds
    // the memory a text-format asset can make one std::getline allocate.
    std::size_t maxObjLineBytes = 64u * 1024u;
    // Fan triangulation turns one face with N corners into N-2 triangles;
    // refuse absurd polygons before building that fan.
    std::size_t maxFaceCorners = 1024u;
    // Sprite atlases and background/noise textures are heavier than a single
    // low-poly OBJ but still stay well under a 2 MB per-file ceiling.
    std::size_t maxTextureBytes = 2u * 1024u * 1024u;
    std::size_t maxPackBytes = 8u * 1024u * 1024u;
    // Budget for the asset inventory (models/icons/textures/fonts). The
    // registry root also hosts the vendored WebKit display runtime under
    // assets/display, which has its own shipping cost and is not part of this
    // inventory, so it is deliberately excluded from this total.
    std::size_t maxTotalBytes = 30u * 1024u * 1024u;
};

// What a successful resolve established: the exact absolute file, its manifest
// entry (bounds/default scale) and the path. It does not imply the mesh parsed;
// LoadMesh reports that separately so the caller can still draw the bounds-based
// placeholder.
struct ResolvedAsset
{
    std::string path;
    const AssetEntry* entry = nullptr;
};

// A discovered pack: its manifest file, absolute directory and category.
struct AssetPackLocation
{
    std::string manifestPath;
    std::string directory;
    std::string category;
};

// Offline pack -> manifest -> file resolver. Manifests and meshes are scanned
// and cached once; changing a manifest requires a restart.
// There is no network path in this class.
class AssetRegistry
{
public:
    AssetRegistry();
    explicit AssetRegistry(std::string root);
    AssetRegistry(std::string root, AssetLimits limits);

    // Process-wide registry used by the renderer and the compat LoadMesh.
    static AssetRegistry& Instance();
    // KLINA_ASSETS_DIR / compiled-in content root, matching ContentRoot().
    static std::string DefaultRoot();

    // Discards manifests, meshes and failure logs, then rescans `root`.
    void Reset(std::string root);
    void Reset() { Reset(DefaultRoot()); }

    const std::string& Root() const { return m_Root; }

    // Lazy manifest access. Returns null and sets `error` if the pack is not
    // discovered, its manifest is malformed, or its license is not allowed.
    const AssetManifest* ManifestForPack(const std::string& pack,
                                         std::string& error) const;

    // Validates pack:name against the manifest whitelist and verifies the file
    // exists, stays inside the pack directory, and matches its sha256.
    bool Resolve(const scene::AssetRef& ref,
                 ResolvedAsset& out,
                 std::string& error) const;

    // Resolves, parses and caches a mesh by "pack:name". A failed load returns a
    // cached empty Mesh; the failure is logged exactly once per asset.
    const Mesh& LoadMesh(const scene::AssetRef& ref, std::string& error);

    // Offline CI asset check. Walks every discovered
    // manifest, verifies license, LICENSE file, files, sha256, per-model and
    // per-pack budgets and the whole asset root budget. `report` is suitable
    // for stdout; `failures` is the number of violations.
    bool CheckAll(std::string& report,
                  int& failures,
                  const AssetLimits& limits = AssetLimits{}) const;

    // Number of distinct assets whose load has failed and been logged.
    std::size_t FailureCount() const { return m_LoggedFailures.size(); }

private:
    void Discover();
    bool LoadManifest(const AssetPackLocation& location,
                      const std::string& pack,
                      AssetManifest& out,
                      std::string& error) const;
    void LogFailureOnce(const std::string& key, const std::string& error);

    std::string m_Root;
    AssetLimits m_Limits;
    std::map<std::string, AssetPackLocation> m_Locations;
    mutable std::map<std::string, AssetManifest> m_Manifests;
    mutable std::map<std::string, std::string> m_ManifestErrors;
    std::unordered_map<std::string, Mesh> m_Meshes;
    std::unordered_map<std::string, std::string> m_LoadErrors;
    std::unordered_set<std::string> m_LoggedFailures;
};

} // namespace klina::hologram::detail
