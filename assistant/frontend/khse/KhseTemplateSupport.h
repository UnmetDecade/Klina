#pragma once

// Shared mesh-building helpers for domain templates.
//
// Every template builder is a deterministic pure function of its params that
// returns a MeshData in real meters: vertices, triangles for the depth
// prepass, and structural edges for the wireframe pass. These helpers are the
// only shared vocabulary; there is no scene-graph or GL state here.
//
// Header-only and inline so templates can stay separate translation units
// without a link-time dependency on each other.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "frontend/khse/KhseRuntime.h"

namespace klina::khse
{

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;
inline constexpr float kRadToDeg = 180.0f / kPi;

inline uint32_t AddVertex(MeshData& mesh, float x, float y, float z)
{
    mesh.vertices.push_back(Vec3{x, y, z});
    return static_cast<uint32_t>(mesh.vertices.size() - 1);
}

inline void AddTriangle(MeshData& mesh, uint32_t a, uint32_t b, uint32_t c)
{
    if (a == b || b == c || a == c)
    {
        return;
    }
    mesh.indices.push_back(a);
    mesh.indices.push_back(b);
    mesh.indices.push_back(c);
}

inline void AddQuad(MeshData& mesh, uint32_t a, uint32_t b, uint32_t c,
                    uint32_t d)
{
    AddTriangle(mesh, a, b, c);
    AddTriangle(mesh, a, c, d);
}

inline void AddEdge(MeshData& mesh, uint32_t a, uint32_t b)
{
    if (a == b)
    {
        return;
    }
    mesh.structuralEdges.emplace_back(a, b);
}

// Sorts, deduplicates and drops degenerate/out-of-range edges. Every builder
// ends with this so the runtime never has to re-sort a builder's output.
inline void NormalizeEdges(MeshData& mesh)
{
    const uint32_t count = static_cast<uint32_t>(mesh.vertices.size());
    std::vector<std::pair<uint32_t, uint32_t>> edges;
    edges.reserve(mesh.structuralEdges.size());
    for (const auto& edge : mesh.structuralEdges)
    {
        if (edge.first == edge.second || edge.first >= count
            || edge.second >= count)
        {
            continue;
        }
        edges.emplace_back(std::min(edge.first, edge.second),
                           std::max(edge.first, edge.second));
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    mesh.structuralEdges = std::move(edges);
}

inline uint32_t AppendRing(MeshData& mesh, const std::vector<Vec3>& points)
{
    const uint32_t start = static_cast<uint32_t>(mesh.vertices.size());
    for (const Vec3& point : points)
    {
        mesh.vertices.push_back(point);
    }
    return start;
}

inline void LinkRings(MeshData& mesh, uint32_t a, uint32_t b,
                      uint32_t segments)
{
    for (uint32_t i = 0; i < segments; ++i)
    {
        const uint32_t j = (i + 1) % segments;
        AddQuad(mesh, a + i, a + j, b + j, b + i);
    }
}

inline void AddRingEdges(MeshData& mesh, uint32_t start, uint32_t segments)
{
    for (uint32_t i = 0; i < segments; ++i)
    {
        AddEdge(mesh, start + i, start + (i + 1) % segments);
    }
}

inline void AddLongitudinalEdges(MeshData& mesh, uint32_t a, uint32_t b,
                                 uint32_t segments, uint32_t every)
{
    for (uint32_t i = 0; i < segments; i += every)
    {
        AddEdge(mesh, a + i, b + i);
    }
}

// Shared UV sphere: triangles for the depth prepass, latitude rings and
// `meridianEvery` meridians as structural edges. Used by the solar, atom and
// generic templates so a "ball" always has the same edge language.
inline void AddUvSphere(MeshData& mesh, Vec3 center, float radius,
                        uint32_t segments, uint32_t rings,
                        uint32_t ringEvery, uint32_t meridianEvery)
{
    segments = std::max(segments, 4u);
    rings = std::max(rings, 3u);
    std::vector<uint32_t> ringStarts;
    ringStarts.reserve(rings + 1);
    for (uint32_t i = 0; i <= rings; ++i)
    {
        const float latitude = -kPi * 0.5f
            + kPi * static_cast<float>(i) / static_cast<float>(rings);
        std::vector<Vec3> points;
        points.reserve(segments);
        for (uint32_t j = 0; j < segments; ++j)
        {
            const float longitude =
                2.0f * kPi * static_cast<float>(j)
                / static_cast<float>(segments);
            const float ringRadius = radius * std::cos(latitude);
            points.push_back(Vec3{
                center.x + ringRadius * std::cos(longitude),
                center.y + radius * std::sin(latitude),
                center.z + ringRadius * std::sin(longitude)});
        }
        ringStarts.push_back(AppendRing(mesh, points));
    }
    for (uint32_t i = 0; i + 1 <= rings; ++i)
    {
        LinkRings(mesh, ringStarts[i], ringStarts[i + 1], segments);
    }
    for (uint32_t i = 1; i < rings; ++i)
    {
        if ((i % std::max(ringEvery, 1u)) == 0u)
        {
            AddRingEdges(mesh, ringStarts[i], segments);
        }
    }
    const uint32_t every = std::max(meridianEvery, 1u);
    for (uint32_t j = 0; j < segments; j += every)
    {
        for (uint32_t i = 0; i < rings; ++i)
        {
            AddEdge(mesh, ringStarts[i] + j, ringStarts[i + 1] + j);
        }
    }
}

// Edge-only circle in the XZ plane: orbit rings, shell traces, data rings.
inline void AddCircleEdgesXZ(MeshData& mesh, Vec3 center, float radius,
                             uint32_t segments)
{
    segments = std::max(segments, 3u);
    std::vector<Vec3> points;
    points.reserve(segments);
    for (uint32_t i = 0; i < segments; ++i)
    {
        const float angle =
            2.0f * kPi * static_cast<float>(i) / static_cast<float>(segments);
        points.push_back(Vec3{center.x + radius * std::cos(angle), center.y,
                              center.z + radius * std::sin(angle)});
    }
    const uint32_t ring = AppendRing(mesh, points);
    AddRingEdges(mesh, ring, segments);
}

struct ParamSpec
{
    const char* name;
    double value;
};

// Reads named params into `out` (defaults first). Unknown names and
// non-finite values are errors: a builder must never silently ignore input.
inline bool ReadParams(
    const std::vector<std::pair<std::string, double>>& params,
    std::initializer_list<ParamSpec> specs, std::vector<double>& out,
    std::string& error)
{
    out.clear();
    for (const ParamSpec& spec : specs)
    {
        out.push_back(spec.value);
    }
    for (const auto& param : params)
    {
        bool found = false;
        std::size_t index = 0;
        for (const ParamSpec& spec : specs)
        {
            if (param.first == spec.name)
            {
                out[index] = param.second;
                found = true;
                break;
            }
            ++index;
        }
        if (!found)
        {
            error = "unknown parameter '" + param.first + "'";
            return false;
        }
        if (!std::isfinite(param.second))
        {
            error = "parameter '" + param.first + "' is not finite";
            return false;
        }
    }
    return true;
}

inline bool Positive(const std::vector<double>& values, std::string& error)
{
    for (const double value : values)
    {
        if (!(value > 0.0) || value > 10000.0)
        {
            error = "parameter out of range";
            return false;
        }
    }
    return true;
}

} // namespace klina::khse
