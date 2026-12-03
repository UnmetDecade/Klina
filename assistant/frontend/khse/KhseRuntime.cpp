#include "frontend/khse/KhseRuntime.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace klina::khse
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kDegToRad = kPi / 180.0f;

struct RevolveRing
{
    std::vector<uint32_t> vertices;
};

using EdgeSet = std::set<std::pair<uint32_t, uint32_t>>;

void AddEdge(EdgeSet& edges, uint32_t a, uint32_t b)
{
    if (a == b)
    {
        return;
    }
    if (a > b)
    {
        std::swap(a, b);
    }
    edges.emplace(a, b);
}

void FlushEdges(const EdgeSet& edges, MeshData& out)
{
    out.structuralEdges.assign(edges.begin(), edges.end());
}

bool CheckParamNames(
    const std::vector<std::pair<std::string, double>>& params,
    std::initializer_list<const char*> allowed, const char* shape,
    std::string& error)
{
    for (const auto& param : params)
    {
        bool known = false;
        for (const char* name : allowed)
        {
            if (param.first == name)
            {
                known = true;
                break;
            }
        }
        if (!known)
        {
            error = std::string(shape) + ": unknown param \"" + param.first
                + "\"";
            return false;
        }
    }
    return true;
}

bool GetParam(const std::vector<std::pair<std::string, double>>& params,
              const char* name, double fallback, double minValue,
              double maxValue, const char* shape, double& out,
              std::string& error)
{
    out = fallback;
    for (const auto& param : params)
    {
        if (param.first == name)
        {
            out = param.second;
            break;
        }
    }
    if (!std::isfinite(out) || out < minValue || out > maxValue)
    {
        error = std::string(shape) + ": param \"" + name
            + "\" must be in [" + std::to_string(minValue) + ", "
            + std::to_string(maxValue) + "]";
        return false;
    }
    return true;
}

int GetIntParam(const std::vector<std::pair<std::string, double>>& params,
                const char* name, int fallback, int minValue, int maxValue,
                const char* shape, std::string& error, bool& ok)
{
    double value = fallback;
    // Accumulate: several integer params are read through one `ok` flag.
    ok = ok && GetParam(params, name, fallback,
                        static_cast<double>(minValue),
                        static_cast<double>(maxValue), shape, value, error);
    if (!ok)
    {
        return fallback;
    }
    return static_cast<int>(std::lround(value));
}

void Revolve(const std::vector<std::pair<float, float>>& profile,
             int segments, MeshData& out, std::vector<RevolveRing>& rings)
{
    rings.clear();
    out.vertices.clear();
    out.indices.clear();

    for (const auto& point : profile)
    {
        RevolveRing ring;
        if (point.first <= 1.0e-6f)
        {
            ring.vertices.push_back(static_cast<uint32_t>(out.vertices.size()));
            out.vertices.push_back(Vec3{0.0f, point.second, 0.0f});
        }
        else
        {
            for (int j = 0; j < segments; ++j)
            {
                const float angle = kTwoPi * static_cast<float>(j)
                    / static_cast<float>(segments);
                ring.vertices.push_back(
                    static_cast<uint32_t>(out.vertices.size()));
                out.vertices.push_back(Vec3{point.first * std::cos(angle),
                                            point.second,
                                            point.first * std::sin(angle)});
            }
        }
        rings.push_back(std::move(ring));
    }

    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        const RevolveRing& lower = rings[i];
        const RevolveRing& upper = rings[i + 1];
        const bool lowerFull = lower.vertices.size() > 1u;
        const bool upperFull = upper.vertices.size() > 1u;
        if (lowerFull && upperFull)
        {
            const int n = static_cast<int>(lower.vertices.size());
            for (int j = 0; j < n; ++j)
            {
                const uint32_t a = lower.vertices[static_cast<std::size_t>(j)];
                const uint32_t a2 = lower.vertices[static_cast<std::size_t>(
                    (j + 1) % n)];
                const uint32_t b = upper.vertices[static_cast<std::size_t>(j)];
                const uint32_t b2 = upper.vertices[static_cast<std::size_t>(
                    (j + 1) % n)];
                out.indices.push_back(a);
                out.indices.push_back(b);
                out.indices.push_back(a2);
                out.indices.push_back(a2);
                out.indices.push_back(b);
                out.indices.push_back(b2);
            }
        }
        else if (!lowerFull && upperFull)
        {
            const uint32_t pole = lower.vertices.front();
            const int n = static_cast<int>(upper.vertices.size());
            for (int j = 0; j < n; ++j)
            {
                out.indices.push_back(pole);
                out.indices.push_back(
                    upper.vertices[static_cast<std::size_t>(j)]);
                out.indices.push_back(
                    upper.vertices[static_cast<std::size_t>((j + 1) % n)]);
            }
        }
        else if (lowerFull && !upperFull)
        {
            const uint32_t pole = upper.vertices.front();
            const int n = static_cast<int>(lower.vertices.size());
            for (int j = 0; j < n; ++j)
            {
                out.indices.push_back(
                    lower.vertices[static_cast<std::size_t>(j)]);
                out.indices.push_back(pole);
                out.indices.push_back(
                    lower.vertices[static_cast<std::size_t>((j + 1) % n)]);
            }
        }
    }
}

void AddRingEdges(const RevolveRing& ring, EdgeSet& edges)
{
    const std::size_t n = ring.vertices.size();
    if (n < 2u)
    {
        return;
    }
    for (std::size_t j = 0; j < n; ++j)
    {
        AddEdge(edges, ring.vertices[j], ring.vertices[(j + 1u) % n]);
    }
}

void AddMeridianEdges(const std::vector<RevolveRing>& rings, int segments,
                      int meridianCount, std::size_t firstProfile,
                      std::size_t lastProfile, EdgeSet& edges)
{
    if (meridianCount <= 0 || segments <= 0)
    {
        return;
    }
    for (int m = 0; m < meridianCount; ++m)
    {
        const std::size_t j = static_cast<std::size_t>(
            (segments * m) / meridianCount);
        for (std::size_t i = firstProfile;
             i + 1 < rings.size() && i < lastProfile; ++i)
        {
            const auto pick = [j](const RevolveRing& ring) {
                if (ring.vertices.size() <= 1u)
                {
                    return ring.vertices.front();
                }
                return ring.vertices[j % ring.vertices.size()];
            };
            AddEdge(edges, pick(rings[i]), pick(rings[i + 1]));
        }
    }
}

bool BuildBox(const std::vector<std::pair<std::string, double>>& params,
              MeshData& out, std::string& error)
{
    if (!CheckParamNames(params, {"width", "height", "depth"}, "box", error))
    {
        return false;
    }
    double width = 1.0;
    double height = 1.0;
    double depth = 1.0;
    if (!GetParam(params, "width", 1.0, 1.0e-4, 1000.0, "box", width, error)
        || !GetParam(params, "height", 1.0, 1.0e-4, 1000.0, "box", height,
                     error)
        || !GetParam(params, "depth", 1.0, 1.0e-4, 1000.0, "box", depth,
                     error))
    {
        return false;
    }
    const float hx = static_cast<float>(width) * 0.5f;
    const float hy = static_cast<float>(height) * 0.5f;
    const float hz = static_cast<float>(depth) * 0.5f;

    out.Clear();
    out.vertices = {
        {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz}, {-hx, hy, -hz},
        {-hx, -hy, hz},  {hx, -hy, hz},  {hx, hy, hz},  {-hx, hy, hz},
    };
    out.indices = {
        4, 5, 6, 4, 6, 7, // +z
        1, 0, 3, 1, 3, 2, // -z
        0, 4, 7, 0, 7, 3, // -x
        5, 1, 2, 5, 2, 6, // +x
        3, 7, 6, 3, 6, 2, // +y
        0, 1, 5, 0, 5, 4, // -y
    };
    EdgeSet edges;
    AddEdge(edges, 0, 1);
    AddEdge(edges, 1, 2);
    AddEdge(edges, 2, 3);
    AddEdge(edges, 3, 0);
    AddEdge(edges, 4, 5);
    AddEdge(edges, 5, 6);
    AddEdge(edges, 6, 7);
    AddEdge(edges, 7, 4);
    AddEdge(edges, 0, 4);
    AddEdge(edges, 1, 5);
    AddEdge(edges, 2, 6);
    AddEdge(edges, 3, 7);
    FlushEdges(edges, out);
    return true;
}

bool BuildSphere(const std::vector<std::pair<std::string, double>>& params,
                 MeshData& out, std::string& error)
{
    if (!CheckParamNames(params, {"radius", "segments", "rings"}, "sphere",
                         error))
    {
        return false;
    }
    double radius = 0.5;
    if (!GetParam(params, "radius", 0.5, 1.0e-4, 1000.0, "sphere", radius,
                  error))
    {
        return false;
    }
    bool ok = true;
    // The tessellation is the depth occluder and, since KHSE draws the wire
    // cage, also the resolution of every latitude ring and meridian. A
    // 16 x 8 sphere reads as a faceted polyhedron at hero size, so the
    // default is the resolution a smooth globe needs; an explicit params
    // pair still wins.
    const int segments =
        GetIntParam(params, "segments", 32, 4, 64, "sphere", error, ok);
    const int rings =
        GetIntParam(params, "rings", 16, 3, 32, "sphere", error, ok);
    if (!ok)
    {
        return false;
    }

    std::vector<std::pair<float, float>> profile;
    for (int i = 0; i <= rings; ++i)
    {
        const float angle = -kPi * 0.5f
            + kPi * static_cast<float>(i) / static_cast<float>(rings);
        profile.emplace_back(static_cast<float>(radius) * std::cos(angle),
                             static_cast<float>(radius) * std::sin(angle));
    }

    out.Clear();
    std::vector<RevolveRing> ringVertices;
    Revolve(profile, segments, out, ringVertices);

    // Structural cage: a globe, not a hint of one. Every interior ring is a
    // latitude line (the mesh rings already sit at even polar angles), and
    // the meridian count follows the tessellation but stays in the 6-10 band
    // that keeps the quads square. The previous cage drew three rings and
    // four meridians, so the equator carried a crowded band while the caps
    // were bare.
    EdgeSet edges;
    // Sample the interior rings down to the seven or eight latitude lines a
    // globe reads with; a dense tessellation must not turn the cage into a
    // mesh. Meridians still follow every ring vertex, so the strokes stay
    // smooth even when the latitude lines are sparse.
    const int stride = std::max(1, (rings + 4) / 8);
    for (int i = 1; i < rings; i += stride)
    {
        AddRingEdges(ringVertices[static_cast<std::size_t>(i)], edges);
    }
    const int meridians = std::clamp(segments / 2, 6, 9);
    AddMeridianEdges(ringVertices, segments, meridians, 0,
                     ringVertices.size() - 1, edges);
    FlushEdges(edges, out);
    return true;
}

bool BuildCylinder(const std::vector<std::pair<std::string, double>>& params,
                   MeshData& out, std::string& error)
{
    if (!CheckParamNames(params, {"radius", "height", "segments"}, "cylinder",
                         error))
    {
        return false;
    }
    double radius = 0.5;
    double height = 1.0;
    if (!GetParam(params, "radius", 0.5, 1.0e-4, 1000.0, "cylinder", radius,
                  error)
        || !GetParam(params, "height", 1.0, 1.0e-4, 1000.0, "cylinder",
                     height, error))
    {
        return false;
    }
    bool ok = true;
    const int segments =
        GetIntParam(params, "segments", 16, 4, 64, "cylinder", error, ok);
    if (!ok)
    {
        return false;
    }
    const float r = static_cast<float>(radius);
    const float hy = static_cast<float>(height) * 0.5f;

    std::vector<std::pair<float, float>> profile = {
        {0.0f, -hy}, {r, -hy}, {r, hy}, {0.0f, hy}};
    out.Clear();
    std::vector<RevolveRing> ringVertices;
    Revolve(profile, segments, out, ringVertices);

    EdgeSet edges;
    AddRingEdges(ringVertices[1], edges);
    AddRingEdges(ringVertices[2], edges);
    AddMeridianEdges(ringVertices, segments, 8, 1, 2, edges);
    FlushEdges(edges, out);
    return true;
}

bool BuildCone(const std::vector<std::pair<std::string, double>>& params,
               MeshData& out, std::string& error)
{
    if (!CheckParamNames(params, {"radius", "height", "segments"}, "cone",
                         error))
    {
        return false;
    }
    double radius = 0.5;
    double height = 1.0;
    if (!GetParam(params, "radius", 0.5, 1.0e-4, 1000.0, "cone", radius, error)
        || !GetParam(params, "height", 1.0, 1.0e-4, 1000.0, "cone", height,
                     error))
    {
        return false;
    }
    bool ok = true;
    const int segments =
        GetIntParam(params, "segments", 16, 4, 64, "cone", error, ok);
    if (!ok)
    {
        return false;
    }
    const float r = static_cast<float>(radius);
    const float hy = static_cast<float>(height) * 0.5f;

    std::vector<std::pair<float, float>> profile = {
        {0.0f, -hy}, {r, -hy}, {0.0f, hy}};
    out.Clear();
    std::vector<RevolveRing> ringVertices;
    Revolve(profile, segments, out, ringVertices);

    EdgeSet edges;
    AddRingEdges(ringVertices[1], edges);
    AddMeridianEdges(ringVertices, segments, 8, 1, 2, edges);
    FlushEdges(edges, out);
    return true;
}

bool BuildCapsule(const std::vector<std::pair<std::string, double>>& params,
                  MeshData& out, std::string& error)
{
    if (!CheckParamNames(params, {"radius", "length", "segments", "cap_rings"},
                         "capsule", error))
    {
        return false;
    }
    double radius = 0.25;
    double length = 1.0;
    if (!GetParam(params, "radius", 0.25, 1.0e-4, 1000.0, "capsule", radius,
                  error)
        || !GetParam(params, "length", 1.0, 0.0, 1000.0, "capsule", length,
                     error))
    {
        return false;
    }
    bool ok = true;
    const int segments =
        GetIntParam(params, "segments", 16, 4, 64, "capsule", error, ok);
    const int capRings =
        GetIntParam(params, "cap_rings", 6, 2, 16, "capsule", error, ok);
    if (!ok)
    {
        return false;
    }
    const float r = static_cast<float>(radius);
    const float hy = static_cast<float>(length) * 0.5f;

    std::vector<std::pair<float, float>> profile;
    profile.emplace_back(0.0f, -hy - r);
    for (int k = 1; k <= capRings; ++k)
    {
        const float angle = -kPi * 0.5f
            + (kPi * 0.5f) * static_cast<float>(k)
                / static_cast<float>(capRings);
        profile.emplace_back(r * std::cos(angle), -hy + r * std::sin(angle));
    }
    profile.emplace_back(r, hy);
    for (int k = 1; k <= capRings; ++k)
    {
        const float angle =
            (kPi * 0.5f) * static_cast<float>(k) / static_cast<float>(capRings);
        profile.emplace_back(r * std::cos(angle), hy + r * std::sin(angle));
    }

    out.Clear();
    std::vector<RevolveRing> ringVertices;
    Revolve(profile, segments, out, ringVertices);

    EdgeSet edges;
    // The full-radius rims sit at the end of the bottom cap ring list and at
    // the explicit top rim, not at the first profile ring.
    AddRingEdges(ringVertices[static_cast<std::size_t>(capRings)], edges);
    AddRingEdges(ringVertices[static_cast<std::size_t>(capRings) + 1u], edges);
    AddMeridianEdges(ringVertices, segments, 8, 0, ringVertices.size() - 1,
                     edges);
    FlushEdges(edges, out);
    return true;
}

bool BuildTorus(const std::vector<std::pair<std::string, double>>& params,
                MeshData& out, std::string& error)
{
    if (!CheckParamNames(params,
                         {"major_radius", "minor_radius", "major_segments",
                          "minor_segments"},
                         "torus", error))
    {
        return false;
    }
    double majorRadius = 1.0;
    double minorRadius = 0.3;
    if (!GetParam(params, "major_radius", 1.0, 1.0e-4, 1000.0, "torus",
                  majorRadius, error)
        || !GetParam(params, "minor_radius", 0.3, 1.0e-4, 1000.0, "torus",
                     minorRadius, error))
    {
        return false;
    }
    bool ok = true;
    const int majorSegments = GetIntParam(params, "major_segments", 16, 3, 64,
                                          "torus", error, ok);
    const int minorSegments = GetIntParam(params, "minor_segments", 8, 3, 32,
                                          "torus", error, ok);
    if (!ok || minorRadius >= majorRadius)
    {
        if (minorRadius >= majorRadius)
        {
            error = "torus: minor_radius must be smaller than major_radius";
        }
        return false;
    }

    const float R = static_cast<float>(majorRadius);
    const float r = static_cast<float>(minorRadius);
    out.Clear();
    for (int i = 0; i < majorSegments; ++i)
    {
        const float u =
            kTwoPi * static_cast<float>(i) / static_cast<float>(majorSegments);
        for (int j = 0; j < minorSegments; ++j)
        {
            const float v = kTwoPi * static_cast<float>(j)
                / static_cast<float>(minorSegments);
            const float ring = R + r * std::cos(v);
            out.vertices.push_back(Vec3{ring * std::cos(u), r * std::sin(v),
                                        ring * std::sin(u)});
        }
    }
    const auto index = [minorSegments](int i, int j) {
        return static_cast<uint32_t>(i * minorSegments + j);
    };
    for (int i = 0; i < majorSegments; ++i)
    {
        for (int j = 0; j < minorSegments; ++j)
        {
            const int i2 = (i + 1) % majorSegments;
            const int j2 = (j + 1) % minorSegments;
            const uint32_t a = index(i, j);
            const uint32_t b = index(i2, j);
            const uint32_t c = index(i2, j2);
            const uint32_t d = index(i, j2);
            out.indices.push_back(a);
            out.indices.push_back(b);
            out.indices.push_back(d);
            out.indices.push_back(d);
            out.indices.push_back(b);
            out.indices.push_back(c);
        }
    }

    EdgeSet edges;
    // Four minor rings around the tube.
    for (int m = 0; m < 4; ++m)
    {
        const int i = (majorSegments * m) / 4;
        for (int j = 0; j < minorSegments; ++j)
        {
            AddEdge(edges, index(i, j), index(i, (j + 1) % minorSegments));
        }
    }
    // Eight major rings around the hole.
    for (int m = 0; m < 8; ++m)
    {
        const int j = (minorSegments * m) / 8;
        for (int i = 0; i < majorSegments; ++i)
        {
            AddEdge(edges, index(i, j), index((i + 1) % majorSegments, j));
        }
    }
    FlushEdges(edges, out);
    return true;
}

struct TrackValue
{
    bool valid = false;
    KeyValue::Type type = KeyValue::Type::Number;
    double number = 0.0;
    Vec3 vec{};
    bool boolean = false;
};

TrackValue FromKey(const KeyValue& value)
{
    TrackValue out;
    out.valid = true;
    out.type = value.type;
    out.number = value.number;
    out.vec = value.vec;
    out.boolean = value.boolean;
    return out;
}

float Catmull(float p0, float p1, float p2, float p3, float t)
{
    const float t2 = t * t;
    const float t3 = t2 * t;
    return 0.5f
        * ((2.0f * p1) + (-p0 + p2) * t
           + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2
           + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

float BlendNumber(float a, float b, float alpha, Interpolation interpolation)
{
    switch (interpolation)
    {
    case Interpolation::Step:
        return a;
    case Interpolation::Linear:
        return a + (b - a) * alpha;
    case Interpolation::EaseInOut:
        return a + (b - a) * (alpha * alpha * (3.0f - 2.0f * alpha));
    case Interpolation::Cubic:
        // Neighbour-based Catmull-Rom is applied by the caller; this branch
        // is only reached for boolean tracks, which never interpolate.
        return a + (b - a) * alpha;
    }
    return a + (b - a) * alpha;
}

TrackValue EvaluateTrack(const Animation& animation, float time)
{
    const auto& keys = animation.keyframes;
    if (keys.empty())
    {
        return TrackValue{};
    }

    float t = time;
    if (animation.loop && animation.end > animation.start)
    {
        const float span = animation.end - animation.start;
        float relative = t - animation.start;
        relative = std::fmod(relative, span);
        if (relative < 0.0f)
        {
            relative += span;
        }
        t = animation.start + relative;
    }

    if (t <= keys.front().t)
    {
        return FromKey(keys.front().value);
    }
    if (t >= keys.back().t)
    {
        return FromKey(keys.back().value);
    }

    std::size_t i = 0;
    while (i + 1 < keys.size() && keys[i + 1].t <= t)
    {
        ++i;
    }
    const Keyframe& first = keys[i];
    const Keyframe& second = keys[i + 1];
    const float span = second.t - first.t;
    const float alpha = span > 1.0e-6f ? (t - first.t) / span : 1.0f;

    if (first.value.type == KeyValue::Type::Bool)
    {
        return FromKey(first.value);
    }
    if (animation.interpolation == Interpolation::Step)
    {
        return FromKey(first.value);
    }
    if (animation.interpolation == Interpolation::Cubic)
    {
        const Keyframe& before = i > 0 ? keys[i - 1] : first;
        const Keyframe& after = i + 2 < keys.size() ? keys[i + 2] : second;
        TrackValue out = FromKey(first.value);
        out.type = first.value.type;
        if (first.value.type == KeyValue::Type::Vec3)
        {
            out.vec = Vec3{
                Catmull(before.value.vec.x, first.value.vec.x,
                        second.value.vec.x, after.value.vec.x, alpha),
                Catmull(before.value.vec.y, first.value.vec.y,
                        second.value.vec.y, after.value.vec.y, alpha),
                Catmull(before.value.vec.z, first.value.vec.z,
                        second.value.vec.z, after.value.vec.z, alpha)};
        }
        else
        {
            out.number = Catmull(
                static_cast<float>(before.value.number),
                static_cast<float>(first.value.number),
                static_cast<float>(second.value.number),
                static_cast<float>(after.value.number), alpha);
        }
        return out;
    }

    TrackValue out = FromKey(first.value);
    out.type = first.value.type;
    if (first.value.type == KeyValue::Type::Vec3)
    {
        out.vec = Vec3{
            BlendNumber(static_cast<float>(first.value.vec.x),
                        static_cast<float>(second.value.vec.x), alpha,
                        animation.interpolation),
            BlendNumber(static_cast<float>(first.value.vec.y),
                        static_cast<float>(second.value.vec.y), alpha,
                        animation.interpolation),
            BlendNumber(static_cast<float>(first.value.vec.z),
                        static_cast<float>(second.value.vec.z), alpha,
                        animation.interpolation)};
    }
    else if (first.value.type == KeyValue::Type::Number)
    {
        out.number = BlendNumber(static_cast<float>(first.value.number),
                                 static_cast<float>(second.value.number),
                                 alpha, animation.interpolation);
    }
    return out;
}

} // namespace

void MeshData::Clear()
{
    vertices.clear();
    indices.clear();
    structuralEdges.clear();
}

void GeometryRegistry::RegisterProcedural(std::string name,
                                          ProceduralBuilder builder)
{
    for (auto& entry : procedurals_)
    {
        if (entry.first == name)
        {
            entry.second = std::move(builder);
            return;
        }
    }
    procedurals_.emplace_back(std::move(name), std::move(builder));
}

void GeometryRegistry::RegisterAsset(std::string name, MeshData mesh)
{
    for (auto& entry : assets_)
    {
        if (entry.first == name)
        {
            entry.second = std::move(mesh);
            return;
        }
    }
    assets_.emplace_back(std::move(name), std::move(mesh));
}

const ProceduralBuilder* GeometryRegistry::FindProcedural(
    const std::string& name) const
{
    for (const auto& entry : procedurals_)
    {
        if (entry.first == name)
        {
            return &entry.second;
        }
    }
    return nullptr;
}

const MeshData* GeometryRegistry::FindAsset(const std::string& name) const
{
    for (const auto& entry : assets_)
    {
        if (entry.first == name)
        {
            return &entry.second;
        }
    }
    return nullptr;
}

const GeometryRegistry& DefaultGeometryRegistry()
{
    static const GeometryRegistry registry;
    return registry;
}

bool BuildPrimitiveMesh(
    PrimitiveKind kind, const std::vector<std::pair<std::string, double>>& params,
    MeshData& out, std::string& error)
{
    switch (kind)
    {
    case PrimitiveKind::Box:
        return BuildBox(params, out, error);
    case PrimitiveKind::Sphere:
        return BuildSphere(params, out, error);
    case PrimitiveKind::Cylinder:
        return BuildCylinder(params, out, error);
    case PrimitiveKind::Cone:
        return BuildCone(params, out, error);
    case PrimitiveKind::Torus:
        return BuildTorus(params, out, error);
    case PrimitiveKind::Capsule:
        return BuildCapsule(params, out, error);
    case PrimitiveKind::None:
        break;
    }
    error = "geometry has no primitive kind";
    return false;
}

CompileResult Compile(const Document& document,
                      const GeometryRegistry& registry)
{
    CompileResult result;
    const auto fail = [&result](const char* code, std::string message) {
        result.ok = false;
        result.error.code = code;
        result.error.message = std::move(message);
        return result;
    };

    if (document.objects.empty())
    {
        return fail("empty_scene", "document has no objects");
    }

    CompiledScene& scene = result.scene;
    scene.id = document.scene.id;
    scene.title = document.scene.title;
    scene.domain = document.scene.domain;
    scene.duration = document.scene.duration;
    scene.loop = document.scene.loop;
    scene.environment = document.environment;
    scene.style = document.style;
    scene.camera = document.camera;

    for (std::size_t i = 0; i < document.objects.size(); ++i)
    {
        const Object& object = document.objects[i];
        // Static `visible: false` is only the initial state: a `visibility`
        // animation can show the object later, so geometry is compiled for
        // every mesh/primitive and per-frame visibility selects what draws.
        if (object.type != ObjectType::Mesh
            && object.type != ObjectType::Primitive)
        {
            continue;
        }

        MeshData mesh;
        std::string geometryError;
        bool built = false;
        if (object.geometry.primitive != PrimitiveKind::None)
        {
            built = BuildPrimitiveMesh(object.geometry.primitive,
                                       object.geometry.params, mesh,
                                       geometryError);
        }
        else if (!object.geometry.procedural.empty())
        {
            const ProceduralBuilder* builder =
                registry.FindProcedural(object.geometry.procedural);
            if (builder == nullptr)
            {
                geometryError = "unknown procedural \""
                    + object.geometry.procedural + "\"";
            }
            else
            {
                built = (*builder)(object.geometry.params, mesh, geometryError);
            }
        }
        else if (!object.geometry.asset.empty())
        {
            const MeshData* asset = registry.FindAsset(object.geometry.asset);
            if (asset == nullptr)
            {
                geometryError =
                    "unknown asset \"" + object.geometry.asset + "\"";
            }
            else
            {
                mesh = *asset;
                built = true;
            }
        }
        else if (!object.geometry.meshPositions.empty())
        {
            mesh.vertices = object.geometry.meshPositions;
            mesh.indices = object.geometry.meshIndices;
            mesh.structuralEdges = object.geometry.meshEdges;
            const std::size_t vertexCount = mesh.vertices.size();
            bool valid = mesh.indices.size() % 3u == 0u;
            for (uint32_t index : mesh.indices)
            {
                if (index >= vertexCount)
                {
                    valid = false;
                    break;
                }
            }
            for (const auto& edge : mesh.structuralEdges)
            {
                if (edge.first >= vertexCount || edge.second >= vertexCount
                    || edge.first == edge.second)
                {
                    valid = false;
                    break;
                }
            }
            if (!valid)
            {
                geometryError = "inline mesh index out of range";
            }
            else
            {
                if (mesh.structuralEdges.empty())
                {
                    EdgeSet edges;
                    for (std::size_t t = 0; t + 2u < mesh.indices.size();
                         t += 3u)
                    {
                        AddEdge(edges, mesh.indices[t], mesh.indices[t + 1u]);
                        AddEdge(edges, mesh.indices[t + 1u],
                                mesh.indices[t + 2u]);
                        AddEdge(edges, mesh.indices[t + 2u], mesh.indices[t]);
                    }
                    FlushEdges(edges, mesh);
                }
                built = true;
            }
        }
        else
        {
            geometryError = "geometry has no source";
        }

        if (!built)
        {
            return fail("geometry_invalid",
                        "/objects/" + std::to_string(i) + "/geometry: "
                            + geometryError);
        }
        // A part must have something drawable. Triangles are not required:
        // cutaway frames (the engine crankcase/bore/head) are authored
        // as edge-only geometry on purpose, so the depth prepass has no
        // surface to occlude the mechanism behind them.
        if (mesh.vertices.empty()
            || (mesh.indices.empty() && mesh.structuralEdges.empty()))
        {
            return fail("geometry_invalid",
                        "/objects/" + std::to_string(i)
                            + "/geometry: builder produced an empty mesh");
        }

        CompiledPart part;
        part.id = object.id;
        part.objectIndex = i;
        part.parent = object.parent;
        part.semanticRole = object.semanticRole;
        part.type = object.type;
        part.primitive = object.geometry.primitive;
        part.local = object.transform;
        part.joint = object.joint;
        part.wire = object.wire;
        part.mesh = std::move(mesh);
        scene.totalVertices += part.mesh.vertices.size();
        scene.totalTriangles += part.mesh.indices.size() / 3u;
        scene.totalEdges += part.mesh.structuralEdges.size();
        scene.parts.push_back(std::move(part));
    }

    if (scene.totalVertices > kMaxCompiledVertices
        || scene.totalTriangles > kMaxCompiledTriangles
        || scene.totalEdges > kMaxCompiledEdges)
    {
        return fail("budget_exceeded", "compiled mesh budgets exceeded");
    }

    for (std::size_t i = 0; i < document.annotations.size(); ++i)
    {
        const Annotation& annotation = document.annotations[i];
        CompiledAnnotation compiled;
        compiled.id = annotation.id;
        compiled.text = annotation.text;
        compiled.hasPoint = annotation.anchor.hasPoint;
        compiled.point = annotation.anchor.point;
        compiled.offset = annotation.anchor.offset;
        compiled.size = annotation.size;
        compiled.maxWidth = annotation.maxWidth;
        compiled.color = annotation.color;
        compiled.start = annotation.start;
        compiled.end = annotation.end;
        compiled.priority = annotation.priority;
        compiled.avoid = annotation.avoid;
        compiled.type = annotation.type;
        compiled.placement = annotation.placement;
        compiled.hasScreenPosition = annotation.hasScreenPosition;
        compiled.screenX = annotation.screenX;
        compiled.screenY = annotation.screenY;
        compiled.leader = annotation.leader;
        compiled.anchorObject = static_cast<std::size_t>(-1);
        if (!annotation.anchor.object.empty())
        {
            bool found = false;
            for (std::size_t j = 0; j < document.objects.size(); ++j)
            {
                if (document.objects[j].id == annotation.anchor.object)
                {
                    compiled.anchorObject = j;
                    found = true;
                    break;
                }
            }
            if (!found)
            {
                return fail("unknown_reference",
                            "/annotations/" + std::to_string(i)
                                + "/anchor/object");
            }
        }
        scene.annotations.push_back(std::move(compiled));
    }

    result.ok = true;
    return result;
}

bool EvaluatePose(const Document& document, float time, Pose& out,
                  CompileError* error)
{
    const std::size_t count = document.objects.size();
    out.world.assign(count, Identity());
    out.jointAngleDeg.assign(count, 0.0f);
    out.jointOffset.assign(count, 0.0f);
    out.visible.assign(count, 1u);

    std::vector<std::size_t> parentIndex(count, static_cast<std::size_t>(-1));
    for (std::size_t i = 0; i < count; ++i)
    {
        if (document.objects[i].parent.empty())
        {
            continue;
        }
        for (std::size_t j = 0; j < count; ++j)
        {
            if (document.objects[j].id == document.objects[i].parent)
            {
                parentIndex[i] = j;
                break;
            }
        }
    }

    std::vector<unsigned char> state(count, 0u); // 0 new, 1 visiting, 2 done
    bool cycle = false;
    const std::function<bool(std::size_t)> resolve =
        [&](std::size_t index) -> bool {
        if (state[index] == 2u)
        {
            return true;
        }
        if (state[index] == 1u)
        {
            cycle = true;
            return false;
        }
        state[index] = 1u;
        if (parentIndex[index] != static_cast<std::size_t>(-1)
            && !resolve(parentIndex[index]))
        {
            return false;
        }

        const Object& object = document.objects[index];
        Transform transform = object.transform;
        float jointAngle = 0.0f;
        float jointOffset = 0.0f;
        unsigned char visible = object.visible ? 1u : 0u;

        for (const Animation& animation : document.animations)
        {
            if (animation.target != object.id)
            {
                continue;
            }
            const TrackValue value = EvaluateTrack(animation, time);
            if (!value.valid)
            {
                continue;
            }
            switch (animation.property)
            {
            case Property::Translation:
                if (value.type == KeyValue::Type::Vec3)
                {
                    transform.translation = value.vec;
                }
                break;
            case Property::RotationEulerDeg:
                if (value.type == KeyValue::Type::Vec3)
                {
                    transform.rotationEulerDeg = value.vec;
                }
                break;
            case Property::Scale:
                if (value.type == KeyValue::Type::Vec3 && value.vec.x > 0.0f
                    && value.vec.y > 0.0f && value.vec.z > 0.0f)
                {
                    transform.scale = value.vec;
                }
                break;
            case Property::JointAngleDeg:
                if (value.type == KeyValue::Type::Number)
                {
                    jointAngle = static_cast<float>(value.number);
                }
                break;
            case Property::JointOffset:
                if (value.type == KeyValue::Type::Number)
                {
                    jointOffset = static_cast<float>(value.number);
                }
                break;
            case Property::Visibility:
                if (value.type == KeyValue::Type::Bool)
                {
                    visible = value.boolean ? 1u : 0u;
                }
                break;
            }
        }

        Mat4 local = LocalMatrix(transform);
        if (object.type == ObjectType::Joint)
        {
            // Limits are constraints: an authored track may ask for more, but
            // the sampled value the renderer sees stays inside [min, max].
            // Equal limits (the schema default) mean unconstrained.
            const bool hasRange =
                object.joint.maxValue > object.joint.minValue;
            if (hasRange)
            {
                if (object.joint.type == JointType::Revolute)
                {
                    jointAngle = std::clamp(jointAngle, object.joint.minValue,
                                            object.joint.maxValue);
                }
                else if (object.joint.type == JointType::Prismatic)
                {
                    jointOffset = std::clamp(jointOffset, object.joint.minValue,
                                             object.joint.maxValue);
                }
            }
            out.jointAngleDeg[index] = jointAngle;
            out.jointOffset[index] = jointOffset;
            if (object.joint.type == JointType::Revolute)
            {
                local = Multiply(
                    local,
                    RotationAxis(object.joint.axis, jointAngle * kDegToRad));
            }
            else if (object.joint.type == JointType::Prismatic)
            {
                const Vec3 direction = Normalize(object.joint.axis);
                local = Multiply(
                    local, TranslationMatrix(Scale(direction, jointOffset)));
            }
        }

        if (parentIndex[index] != static_cast<std::size_t>(-1))
        {
            out.world[index] =
                Multiply(out.world[parentIndex[index]], local);
            if (out.visible[parentIndex[index]] == 0u)
            {
                visible = 0u;
            }
        }
        else
        {
            out.world[index] = local;
        }
        out.visible[index] = visible;
        state[index] = 2u;
        return true;
    };

    for (std::size_t i = 0; i < count; ++i)
    {
        if (!resolve(i))
        {
            if (error != nullptr)
            {
                error->code = "hierarchy_cycle";
                error->message = "parent chain contains a cycle";
            }
            return false;
        }
    }
    (void)cycle;
    return true;
}

bool EvaluateCamera(const Document& document, float time, float aspect,
                    CameraState& out, CompileError* error)
{
    if (document.camera.shots.empty())
    {
        if (error != nullptr)
        {
            error->code = "camera_missing";
            error->message = "document has no camera shots";
        }
        return false;
    }

    // Shot activation comes from the timeline when it has `camera_shot`
    // events; otherwise each shot's own `start` is the activation. This keeps
    // documents that place cuts on the timeline authoritative without
    // changing how shot-authored cuts behave.
    struct Activation
    {
        float time = 0.0f;
        std::size_t shot = 0;
    };
    std::vector<Activation> activations;
    for (const TimelineEvent& event : document.timeline)
    {
        if (event.kind != TimelineEventKind::CameraShot)
        {
            continue;
        }
        for (std::size_t i = 0; i < document.camera.shots.size(); ++i)
        {
            if (document.camera.shots[i].id == event.target)
            {
                activations.push_back({event.time, i});
                break;
            }
        }
    }
    if (activations.empty())
    {
        for (std::size_t i = 0; i < document.camera.shots.size(); ++i)
        {
            activations.push_back({document.camera.shots[i].start, i});
        }
    }
    else
    {
        std::stable_sort(activations.begin(), activations.end(),
                         [](const Activation& a, const Activation& b) {
                             return a.time < b.time;
                         });
        // A timeline that begins after t=0 still needs a camera before its
        // first cut: the shot that starts earliest (document order breaks
        // ties) is the establishing shot.
        if (activations.front().time > 1.0e-5f)
        {
            std::size_t establishing = 0;
            for (std::size_t i = 1; i < document.camera.shots.size(); ++i)
            {
                if (document.camera.shots[i].start
                    < document.camera.shots[establishing].start)
                {
                    establishing = i;
                }
            }
            activations.insert(activations.begin(), {0.0f, establishing});
        }
    }
    std::stable_sort(activations.begin(), activations.end(),
                     [](const Activation& a, const Activation& b) {
                         return a.time < b.time;
                     });

    std::size_t current = activations.front().shot;
    float switchTime = activations.front().time;
    std::size_t previous = static_cast<std::size_t>(-1);
    for (std::size_t i = 0; i < activations.size(); ++i)
    {
        if (activations[i].time <= time + 1.0e-5f)
        {
            current = activations[i].shot;
            switchTime = activations[i].time;
            previous = i > 0 ? activations[i - 1].shot
                             : static_cast<std::size_t>(-1);
        }
    }

    const CameraShot& shot = document.camera.shots[current];
    Vec3 position = shot.position;
    Vec3 target = shot.target;
    Vec3 up = shot.up;

    if (previous != static_cast<std::size_t>(-1) && previous != current)
    {
        const CameraShot& before = document.camera.shots[previous];
        float alpha = 1.0f;
        if (time >= switchTime)
        {
            const float transition = std::max(shot.transitionSeconds, 0.0f);
            if (transition > 1.0e-4f)
            {
                alpha = Ease(shot.transitionEasing,
                             (time - switchTime) / transition);
            }
        }
        else
        {
            alpha = 0.0f;
        }
        position = Lerp(before.position, shot.position, alpha);
        target = Lerp(before.target, shot.target, alpha);
        up = Lerp(before.up, shot.up, alpha);
    }

    // Auto framing is skipped inside close_up/cutaway/custom, but switching
    // between an authored close-up and a staged shot used to change the fitted
    // distance in a single frame while the camera pose still blended. Carry a
    // weight across the same transition so the label anchors and the subject
    // move continuously; at either end the authored or fitted pose is exact.
    const bool authoredPreset =
        shot.preset == ShotPreset::CloseUp
        || shot.preset == ShotPreset::Cutaway
        || shot.preset == ShotPreset::Custom;
    float framingWeight = authoredPreset ? 0.0f : 1.0f;
    if (previous != static_cast<std::size_t>(-1) && previous != current)
    {
        const CameraShot& before = document.camera.shots[previous];
        const bool beforeAuthored =
            before.preset == ShotPreset::CloseUp
            || before.preset == ShotPreset::Cutaway
            || before.preset == ShotPreset::Custom;
        float alpha = 1.0f;
        if (time >= switchTime)
        {
            const float transition = std::max(shot.transitionSeconds, 0.0f);
            if (transition > 1.0e-4f)
            {
                alpha = Ease(shot.transitionEasing,
                             (time - switchTime) / transition);
            }
        }
        else
        {
            alpha = 0.0f;
        }
        if (beforeAuthored && !authoredPreset)
        {
            framingWeight = alpha;
        }
        else if (!beforeAuthored && authoredPreset)
        {
            framingWeight = 1.0f - alpha;
        }
    }

    out.position = position;
    out.target = target;
    out.up = up;
    out.shotPreset = shot.preset;
    out.autoFrameWeight = std::clamp(framingWeight, 0.0f, 1.0f);
    out.nearPlane = document.camera.nearPlane;
    out.farPlane = document.camera.farPlane;
    out.view = LookAt(position, target, up);
    out.projection = document.camera.projection == "orthographic"
        ? Orthographic(document.camera.orthoHeight, aspect,
                       document.camera.nearPlane, document.camera.farPlane)
        : Perspective(document.camera.fovDegrees, aspect,
                      document.camera.nearPlane, document.camera.farPlane);
    return true;
}

namespace
{

// Atmosphere, stars and backdrops are scenery, not subject. Fitting the camera
// to a sky dome or a 200 m dust field would zoom the scene out until the
// subject vanished, so those roles are excluded from framing bounds.
bool IsBackdropRole(const std::string& role)
{
    // Scenery that must never set the fit distance. A 220 m runway or a ground
    // plane would otherwise dominate the bounds and shrink the subject to a
    // sliver. These are the same roles the annotation keep-out already treats
    // as background.
    if (role == "background" || role == "backdrop" || role == "sky"
        || role == "starfield" || role == "star_field"
        || role == "ambient" || role == "decoration" || role == "runway"
        || role == "base_plate" || role == "ground" || role == "ground_plane"
        || role == "terrain" || role == "track" || role == "floor"
        || role == "link")
    {
        return true;
    }
    return role.rfind("background_", 0) == 0
        || role.rfind("backdrop_", 0) == 0;
}

// Visits every world-space vertex that belongs to the framing subject: visible
// mesh parts under the current pose, excluding annotation anchors and scenery
// roles. Returns false when the scene has no such geometry.
template <typename Fn>
bool VisitSubjectVertices(const Document& document, const CompiledScene& scene,
                          const Pose& pose, Fn&& visit)
{
    bool any = false;
    for (const CompiledPart& part : scene.parts)
    {
        const std::size_t index = part.objectIndex;
        if (index >= pose.world.size() || index >= document.objects.size())
        {
            continue;
        }
        if (part.type == ObjectType::AnnotationAnchor)
        {
            continue;
        }
        if (index < pose.visible.size() && pose.visible[index] == 0u)
        {
            continue;
        }
        if (IsBackdropRole(document.objects[index].semanticRole))
        {
            continue;
        }
        const Mat4& world = pose.world[index];
        for (const Vec3& vertex : part.mesh.vertices)
        {
            any = true;
            visit(TransformPoint(world, vertex));
        }
    }
    return any;
}

} // namespace

bool SubjectBounds(const Document& document, const CompiledScene& scene,
                   const Pose& pose, Vec3& outCenter, float& outRadius)
{
    bool any = false;
    Vec3 lo{};
    Vec3 hi{};
    VisitSubjectVertices(
        document, scene, pose, [&](const Vec3& p)
        {
            if (!any)
            {
                lo = p;
                hi = p;
                any = true;
                return;
            }
            lo.x = std::min(lo.x, p.x);
            lo.y = std::min(lo.y, p.y);
            lo.z = std::min(lo.z, p.z);
            hi.x = std::max(hi.x, p.x);
            hi.y = std::max(hi.y, p.y);
            hi.z = std::max(hi.z, p.z);
        });
    if (!any)
    {
        return false;
    }
    // The fit sphere is centred on the box and reaches the farthest vertex.
    // Half the box diagonal would also be direction-safe but overshoots a
    // round body by 73%, shrinking the subject for no reason; the farthest
    // vertex is exact for a sphere and still encloses every shape.
    outCenter = Scale(Add(lo, hi), 0.5f);
    float radiusSquared = 0.0f;
    VisitSubjectVertices(
        document, scene, pose, [&](const Vec3& p)
        {
            const Vec3 d = Sub(p, outCenter);
            radiusSquared = std::max(
                radiusSquared, d.x * d.x + d.y * d.y + d.z * d.z);
        });
    outRadius = std::sqrt(radiusSquared);
    return true;
}

void ApplyAutoFraming(const Document& document, const CompiledScene& scene,
                      const Pose& pose, float aspect, CameraState& camera)
{
    const Camera& settings = document.camera;
    if (!settings.autoFrame)
    {
        return;
    }
    // Close-ups, cutaways and custom shots are authored intent: the director
    // chose that distance on purpose, often to crop. EvaluateCamera already
    // reports zero weight there; a transition into or out of such a shot ramps
    // the weight instead of flipping in one frame.
    const float weight = std::clamp(camera.autoFrameWeight, 0.0f, 1.0f);
    if (weight <= 1.0e-4f)
    {
        return;
    }
    // Keep the authored pose so a transition can blend toward the fit instead
    // of jumping to it. At weight 1 the fit is exact and the base is unused.
    const Vec3 basePosition = camera.position;
    const Vec3 baseTarget = camera.target;
    const float baseNear = camera.nearPlane;
    const float baseFar = camera.farPlane;
    Vec3 center{};
    float radius = 0.0f;
    if (!SubjectBounds(document, scene, pose, center, radius)
        || !(radius > 1.0e-4f))
    {
        return;
    }

    Vec3 direction = Sub(camera.position, camera.target);
    if (Length(direction) < 1.0e-4f)
    {
        direction = Sub(camera.position, center);
    }
    if (Length(direction) < 1.0e-4f)
    {
        direction = Vec3{0.0f, 0.0f, 1.0f};
    }
    direction = Normalize(direction);

    const float safeAspect = std::max(aspect, 1.0e-3f);
    const float fovDegrees =
        std::clamp(settings.fovDegrees, 5.0f, 170.0f);
    const float vfov = fovDegrees * 3.14159265358979323846f / 180.0f;
    const float hfov =
        2.0f * std::atan(std::tan(vfov * 0.5f) * safeAspect);
    const float margin = std::clamp(settings.frameMargin, 1.0f, 2.5f);

    // Fit the subject's real extent across the shot's own view axes instead of
    // its bounding sphere: a flat disc (a solar system, a wing seen top-down)
    // would otherwise be fitted to its diameter in *both* axes and lose half
    // the frame. The basis is the authored direction with the shot's up.
    Vec3 right = Cross(direction, camera.up);
    if (Length(right) < 1.0e-4f)
    {
        right = Vec3{1.0f, 0.0f, 0.0f};
    }
    right = Normalize(right);
    const Vec3 viewUp = Normalize(Cross(right, direction));
    // Each vertex needs distance >= depth + lateral*margin/tan(halfAngle):
    // a point nearer the camera than the centre projects larger, which is why
    // a flat disc fitted at the centre distance still clipped its near edge.
    const float widthScale = margin / std::tan(hfov * 0.5f);
    const float heightScale = margin / std::tan(vfov * 0.5f);
    float distance = 0.0f;
    VisitSubjectVertices(
        document, scene, pose, [&](const Vec3& p)
        {
            const Vec3 d = Sub(p, center);
            const float depth = Dot(d, direction);
            const float needWidth =
                depth + std::abs(Dot(d, right)) * widthScale;
            const float needHeight =
                depth + std::abs(Dot(d, viewUp)) * heightScale;
            distance = std::max(distance, std::max(needWidth, needHeight));
        });

    // Keep the whole subject in front of the near plane.
    const float nearFloor = std::max(settings.nearPlane, 0.01f);
    distance = std::max(distance, radius * 1.05f + nearFloor * 2.0f);

    const Vec3 fittedTarget = center;
    const Vec3 fittedPosition = Add(center, Scale(direction, distance));
    camera.target = Lerp(baseTarget, fittedTarget, weight);
    camera.position = Lerp(basePosition, fittedPosition, weight);

    // The authored near plane may be coarser than the fitted distance needs;
    // pulling it in is safe and only stops the front of the subject clipping.
    const float clearance = distance - radius;
    const float nearPlane =
        clearance < nearFloor * 2.0f
            ? std::max(0.01f, clearance * 0.5f)
            : settings.nearPlane;
    const float farPlane =
        std::max(settings.farPlane, distance + radius * 2.0f + 1.0f);

    // Mid-transition the pose sits between authored and fitted. Take the
    // tighter near and the wider far plane so no blended position clips the
    // subject; at weight 0 the function already returned, so an authored shot
    // keeps its own clip planes untouched.
    camera.nearPlane = std::min(baseNear, nearPlane);
    camera.farPlane = std::max(baseFar, farPlane);
    camera.view = LookAt(camera.position, camera.target, camera.up);
    camera.projection = document.camera.projection == "orthographic"
        ? Orthographic(std::max(document.camera.orthoHeight, radius * 2.2f),
                       aspect, camera.nearPlane, camera.farPlane)
        : Perspective(fovDegrees, aspect, camera.nearPlane, camera.farPlane);
}

FrameMetrics MeasureFrame(const Document& document, const CompiledScene& scene,
                          const Pose& pose, const CameraState& camera,
                          int width, int height)
{
    FrameMetrics metrics;
    const int safeWidth = std::max(width, 1);
    const int safeHeight = std::max(height, 1);
    metrics.nearFarValid =
        camera.nearPlane > 0.0f && camera.farPlane > camera.nearPlane;
    metrics.authoredCrop = camera.shotPreset == ShotPreset::CloseUp
        || camera.shotPreset == ShotPreset::Cutaway
        || camera.shotPreset == ShotPreset::Custom;

    const Mat4 viewProjection = Multiply(camera.projection, camera.view);
    const auto project = [&viewProjection, safeWidth, safeHeight](
                             const Vec3& p, float& x, float& y, float& w,
                             bool& inDepth)
    {
        const float clipX = viewProjection.m[0] * p.x
            + viewProjection.m[4] * p.y + viewProjection.m[8] * p.z
            + viewProjection.m[12];
        const float clipY = viewProjection.m[1] * p.x
            + viewProjection.m[5] * p.y + viewProjection.m[9] * p.z
            + viewProjection.m[13];
        const float clipZ = viewProjection.m[2] * p.x
            + viewProjection.m[6] * p.y + viewProjection.m[10] * p.z
            + viewProjection.m[14];
        w = viewProjection.m[3] * p.x + viewProjection.m[7] * p.y
            + viewProjection.m[11] * p.z + viewProjection.m[15];
        if (!(w > 1.0e-4f))
        {
            return false;
        }
        const float ndcX = clipX / w;
        const float ndcY = clipY / w;
        const float ndcZ = clipZ / w;
        x = (ndcX * 0.5f + 0.5f) * static_cast<float>(safeWidth);
        y = (0.5f - ndcY * 0.5f) * static_cast<float>(safeHeight);
        inDepth = ndcZ >= -1.0f && ndcZ <= 1.0f;
        return true;
    };

    bool any = false;
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    VisitSubjectVertices(
        document, scene, pose, [&](const Vec3& p)
        {
            float x = 0.0f;
            float y = 0.0f;
            float w = 0.0f;
            bool inDepth = false;
            if (!project(p, x, y, w, inDepth) || !inDepth)
            {
                metrics.nearFarValid = false;
            }
            if (x < 0.0f || x > static_cast<float>(safeWidth) || y < 0.0f
                || y > static_cast<float>(safeHeight))
            {
                metrics.subjectOffscreen = true;
            }
            if (!any)
            {
                minX = maxX = x;
                minY = maxY = y;
                any = true;
                return;
            }
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        });
    metrics.hasSubject = any;
    if (any)
    {
        const float area = std::max(0.0f, maxX - minX)
            * std::max(0.0f, maxY - minY);
        metrics.subjectCoverage =
            area / static_cast<float>(safeWidth * safeHeight);
    }

    // Per-part screen size and line budget, over the same subject set.
    std::size_t edges = 0;
    for (const CompiledPart& part : scene.parts)
    {
        const std::size_t index = part.objectIndex;
        if (index >= pose.world.size() || index >= document.objects.size()
            || part.type == ObjectType::AnnotationAnchor
            || (index < pose.visible.size() && pose.visible[index] == 0u)
            || IsBackdropRole(document.objects[index].semanticRole)
            || part.mesh.vertices.empty())
        {
            continue;
        }
        ++metrics.visibleParts;
        edges += part.mesh.structuralEdges.size();
        float loX = 0.0f;
        float hiX = 0.0f;
        float loY = 0.0f;
        float hiY = 0.0f;
        bool seen = false;
        const Mat4& world = pose.world[index];
        for (const Vec3& vertex : part.mesh.vertices)
        {
            float x = 0.0f;
            float y = 0.0f;
            float w = 0.0f;
            bool inDepth = false;
            if (!project(TransformPoint(world, vertex), x, y, w, inDepth))
            {
                continue;
            }
            if (!seen)
            {
                loX = hiX = x;
                loY = hiY = y;
                seen = true;
                continue;
            }
            loX = std::min(loX, x);
            hiX = std::max(hiX, x);
            loY = std::min(loY, y);
            hiY = std::max(hiY, y);
        }
        if (seen)
        {
            const float size = std::max(hiX - loX, hiY - loY);
            metrics.minPartPx = metrics.visibleParts == 1
                ? size
                : std::min(metrics.minPartPx, size);
        }
    }
    const float megapixels = static_cast<float>(safeWidth)
        * static_cast<float>(safeHeight) / 1.0e6f;
    metrics.lineDensity =
        megapixels > 0.0f ? static_cast<float>(edges) / megapixels : 0.0f;
    return metrics;
}

bool EvaluateAnnotationWorld(const Document& document, const Pose& pose,
                             const Annotation& annotation, Vec3& out)
{
    if (annotation.anchor.hasPoint)
    {
        out = Add(annotation.anchor.point, annotation.anchor.offset);
        return true;
    }
    for (std::size_t i = 0; i < document.objects.size(); ++i)
    {
        if (document.objects[i].id != annotation.anchor.object)
        {
            continue;
        }
        if (i >= pose.world.size()
            || (i < pose.visible.size() && pose.visible[i] == 0u))
        {
            return false;
        }
        out = TransformPoint(pose.world[i], annotation.anchor.offset);
        return true;
    }
    return false;
}

// --- playback --------------------------------------------------------------
namespace
{

void PushMovingChunk(PlaybackSchedule& schedule, float speed, float from,
                     float to, float& wall)
{
    if (to <= from + 1.0e-6f)
    {
        return;
    }
    PlaybackChunk chunk;
    chunk.sceneStart = from;
    chunk.sceneEnd = to;
    chunk.wallStart = wall;
    chunk.speed = speed;
    chunk.wallLength = (to - from) / speed;
    schedule.chunks.push_back(chunk);
    wall += chunk.wallLength;
}

} // namespace

PlaybackSchedule BuildPlaybackSchedule(const Document& document)
{
    PlaybackSchedule schedule;
    const float duration = std::max(document.scene.duration, 0.0f);
    float scene = 0.0f;
    float wall = 0.0f;
    float speed = 1.0f;

    for (const TimelineEvent& event : document.timeline)
    {
        const float t = std::clamp(event.time, 0.0f, duration);
        if (t > scene)
        {
            PushMovingChunk(schedule, speed, scene, t, wall);
            scene = t;
        }
        if (event.kind == TimelineEventKind::Pause)
        {
            const float hold = static_cast<float>(
                std::max(event.value, 0.0));
            if (hold > 1.0e-6f)
            {
                PlaybackChunk chunk;
                chunk.sceneStart = scene;
                chunk.sceneEnd = scene;
                chunk.wallStart = wall;
                chunk.wallLength = hold;
                chunk.speed = 0.0f;
                schedule.chunks.push_back(chunk);
                wall += hold;
            }
        }
        else if (event.kind == TimelineEventKind::Speed)
        {
            speed = std::clamp(static_cast<float>(event.value),
                               kMinPlaybackSpeed, kMaxPlaybackSpeed);
        }
    }
    PushMovingChunk(schedule, speed, scene, duration, wall);
    schedule.wallDuration = wall;
    return schedule;
}

float SceneTimeAtWall(const PlaybackSchedule& schedule, float wallSeconds)
{
    if (schedule.chunks.empty())
    {
        return 0.0f;
    }
    const float wall = std::max(wallSeconds, 0.0f);
    for (const PlaybackChunk& chunk : schedule.chunks)
    {
        if (wall < chunk.wallStart + chunk.wallLength)
        {
            if (chunk.speed <= 0.0f)
            {
                return chunk.sceneStart;
            }
            return chunk.sceneStart + (wall - chunk.wallStart) * chunk.speed;
        }
    }
    const PlaybackChunk& last = schedule.chunks.back();
    return last.speed > 0.0f ? last.sceneEnd : last.sceneStart;
}

float WallTimeAtScene(const PlaybackSchedule& schedule, float sceneSeconds)
{
    const float scene = std::max(sceneSeconds, 0.0f);
    for (const PlaybackChunk& chunk : schedule.chunks)
    {
        if (chunk.speed <= 0.0f)
        {
            if (scene <= chunk.sceneStart + 1.0e-6f)
            {
                return chunk.wallStart;
            }
            continue;
        }
        if (scene <= chunk.sceneEnd + 1.0e-6f)
        {
            return chunk.wallStart
                + (scene - chunk.sceneStart) / chunk.speed;
        }
    }
    return schedule.wallDuration;
}

void PlaybackClock::Reset()
{
    wallTime_ = 0.0;
    sceneTime_ = 0.0f;
    paused_ = false;
}

void PlaybackClock::SetPaused(bool paused)
{
    paused_ = paused;
}

void PlaybackClock::Seek(const Document& document, float sceneSeconds)
{
    const PlaybackSchedule schedule = BuildPlaybackSchedule(document);
    sceneTime_ = std::clamp(sceneSeconds, 0.0f,
                            std::max(document.scene.duration, 0.0f));
    wallTime_ = WallTimeAtScene(schedule, sceneTime_);
}

void PlaybackClock::Step(const Document& document, float sceneDeltaSeconds)
{
    Seek(document, sceneTime_ + sceneDeltaSeconds);
}

float PlaybackClock::Advance(const Document& document,
                             float wallDeltaSeconds)
{
    if (paused_ || !(wallDeltaSeconds > 0.0f))
    {
        return sceneTime_;
    }
    const PlaybackSchedule schedule = BuildPlaybackSchedule(document);
    wallTime_ += static_cast<double>(wallDeltaSeconds);
    if (document.scene.loop && schedule.wallDuration > 1.0e-6f)
    {
        wallTime_ = std::fmod(wallTime_,
                              static_cast<double>(schedule.wallDuration));
    }
    else if (wallTime_ > static_cast<double>(schedule.wallDuration))
    {
        wallTime_ = static_cast<double>(schedule.wallDuration);
    }
    sceneTime_ = SceneTimeAtWall(schedule, static_cast<float>(wallTime_));
    return sceneTime_;
}

} // namespace klina::khse
