#include "frontend/hologram/detail/KhseAssetGeometry.h"

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <vector>

#include "frontend/hologram/detail/AssetRegistry.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/khse/KhseTemplates.h"
#include "frontend/scene/AssetRef.h"

namespace klina::hologram::detail
{
namespace
{

khse::MeshData ConvertMesh(const Mesh& mesh, float scale)
{
    khse::MeshData out;
    out.vertices.reserve(mesh.positions.size());
    for (const glm::vec3& position : mesh.positions)
    {
        out.vertices.push_back(khse::Vec3{
            position.x * scale, position.y * scale, position.z * scale});
    }
    out.indices.reserve(mesh.triangles.size() * 3u);
    for (const MeshTriangle& triangle : mesh.triangles)
    {
        if (triangle.a < 0 || triangle.b < 0 || triangle.c < 0)
        {
            continue;
        }
        out.indices.push_back(static_cast<uint32_t>(triangle.a));
        out.indices.push_back(static_cast<uint32_t>(triangle.b));
        out.indices.push_back(static_cast<uint32_t>(triangle.c));
    }
    // Deduplicate edges by (min, max); the harness draws structure once.
    std::unordered_set<std::uint64_t> seen;
    seen.reserve(mesh.edges.size() * 2u);
    for (const MeshEdge& edge : mesh.edges)
    {
        if (edge.a < 0 || edge.b < 0 || edge.a == edge.b)
        {
            continue;
        }
        const std::uint32_t low = static_cast<std::uint32_t>(
            std::min(edge.a, edge.b));
        const std::uint32_t high = static_cast<std::uint32_t>(
            std::max(edge.a, edge.b));
        const std::uint64_t key = (static_cast<std::uint64_t>(low) << 32u)
            | static_cast<std::uint64_t>(high);
        if (!seen.insert(key).second)
        {
            continue;
        }
        out.structuralEdges.emplace_back(low, high);
    }
    return out;
}

} // namespace

bool LoadKhseAssets(const khse::Document& document,
                    khse::GeometryRegistry& registry, std::string& error)
{
    error.clear();
    std::unordered_set<std::string> loaded;
    for (const khse::Object& object : document.objects)
    {
        const std::string& reference = object.geometry.asset;
        if (reference.empty() || !loaded.insert(reference).second)
        {
            continue;
        }
        scene::AssetRef ref;
        std::string parseError;
        if (!scene::ParseAssetRef(reference, ref, parseError))
        {
            error = "object \"" + object.id + "\" asset \"" + reference
                + "\": " + parseError;
            return false;
        }
        AssetRegistry& assets = AssetRegistry::Instance();
        ResolvedAsset resolved;
        std::string resolveError;
        if (!assets.Resolve(ref, resolved, resolveError))
        {
            error = "object \"" + object.id + "\" asset \"" + reference
                + "\": " + resolveError;
            return false;
        }
        if (resolved.path.empty() || resolved.entry == nullptr)
        {
            error = "object \"" + object.id + "\" asset \"" + reference
                + "\" has no mesh file";
            return false;
        }
        std::string loadError;
        const Mesh& mesh = assets.LoadMesh(ref, loadError);
        if (!mesh.loaded || mesh.triangles.empty())
        {
            error = "object \"" + object.id + "\" asset \"" + reference
                + "\" cannot be parsed: " + loadError;
            return false;
        }
        float scale = 1.0f;
        if (resolved.entry->defaultScale > 0.0f)
        {
            scale = resolved.entry->defaultScale;
        }
        registry.RegisterAsset(reference, ConvertMesh(mesh, scale));
    }
    return true;
}

bool BuildKhseGeometryRegistry(const khse::Document& document,
                               khse::GeometryRegistry& out,
                               std::string& error)
{
    out = khse::DomainGeometryRegistry();
    return LoadKhseAssets(document, out, error);
}

} // namespace klina::hologram::detail
