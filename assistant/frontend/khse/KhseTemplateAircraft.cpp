#include "frontend/khse/KhseTemplates.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "frontend/khse/KhseSerialize.h"
#include "frontend/khse/KhseTemplateInternal.h"
#include "frontend/khse/KhseTemplateSupport.h"

namespace klina::khse
{

namespace
{

// --- aircraft builders -----------------------------------------------------
//
// Every builder is a deterministic pure function of its params. Dimensions are
// in meters (the objects carry no scale); the document places them.

// Fuselage lofted along Z, nose at -length/2, tail at +length/2. The radius
// profile is a rounded nose, a constant cabin section and a tapered tail.
bool BuildFuselage(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"length", 12.4}, {"radius", 0.9}}, values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float length = static_cast<float>(values[0]);
    const float radius = static_cast<float>(values[1]);

    struct Station
    {
        float s;
        float factor;
    };
    static const Station kStations[] = {
        {0.00f, 0.02f}, {0.03f, 0.12f}, {0.08f, 0.34f}, {0.16f, 0.60f},
        {0.28f, 0.84f}, {0.42f, 1.00f}, {0.55f, 0.99f}, {0.68f, 0.90f},
        {0.80f, 0.70f}, {0.90f, 0.46f}, {0.96f, 0.24f}, {1.00f, 0.03f},
    };
    constexpr uint32_t kSegments = 16;
    constexpr std::size_t kStationCount =
        sizeof(kStations) / sizeof(kStations[0]);

    std::vector<uint32_t> rings;
    rings.reserve(kStationCount);
    for (const Station& station : kStations)
    {
        const float z = (station.s - 0.5f) * length;
        const float r = radius * station.factor;
        std::vector<Vec3> ring;
        ring.reserve(kSegments);
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            const float angle =
                2.0f * kPi * static_cast<float>(i) / kSegments;
            ring.push_back(Vec3{r * std::cos(angle), r * std::sin(angle), z});
        }
        rings.push_back(AppendRing(out, ring));
    }
    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        LinkRings(out, rings[i], rings[i + 1], kSegments);
    }
    // Four cabin rings and eight longitudinal feature lines.
    for (const std::size_t index : {std::size_t{2}, std::size_t{5},
                                    std::size_t{7}, std::size_t{10}})
    {
        AddRingEdges(out, rings[index], kSegments);
    }
    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        AddLongitudinalEdges(out, rings[i], rings[i + 1], kSegments, 2);
    }
    NormalizeEdges(out);
    return true;
}

// Half wing lofted from the root section (x=0) to the tip (x=span). The
// object's `side` param mirrors the half; the document places two of them.
bool BuildWing(const std::vector<std::pair<std::string, double>>& params,
               MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"span", 6.8},
                     {"root_chord", 3.2},
                     {"tip_chord", 1.5},
                     {"sweep", 1.8},
                     {"thickness", 0.30},
                     {"dihedral_deg", 4.0},
                     {"side", 1.0}},
                    values, error))
    {
        return false;
    }
    const float span = static_cast<float>(values[0]);
    const float rootChord = static_cast<float>(values[1]);
    const float tipChord = static_cast<float>(values[2]);
    const float sweep = static_cast<float>(values[3]);
    const float thickness = static_cast<float>(values[4]);
    const float dihedral = std::tan(static_cast<float>(values[5]) * kDegToRad);
    const float side = values[6] < 0.0 ? -1.0f : 1.0f;
    if (!(span > 0.0f) || !(rootChord > 0.0f) || !(tipChord > 0.0f)
        || !(thickness > 0.0f) || !std::isfinite(dihedral))
    {
        error = "wing parameters out of range";
        return false;
    }

    // Chord fraction, half-thickness fraction. Leading edge at -0.5 chord.
    static const float kProfile[8][2] = {
        {-0.50f, 0.00f}, {-0.30f, 0.42f}, {-0.05f, 0.50f}, {0.25f, 0.30f},
        {0.50f, 0.00f},  {0.25f, -0.20f}, {-0.05f, -0.35f},
        {-0.30f, -0.28f},
    };
    constexpr uint32_t kProfilePoints = 8;

    std::vector<uint32_t> rings;
    for (const float s : {0.0f, 0.5f, 1.0f})
    {
        const float chord = rootChord + (tipChord - rootChord) * s;
        const float x = side * span * s;
        const float y = span * s * dihedral;
        const float zOffset = sweep * s;
        std::vector<Vec3> ring;
        ring.reserve(kProfilePoints);
        for (const auto& point : kProfile)
        {
            ring.push_back(Vec3{x, y + point[1] * thickness,
                                zOffset + point[0] * chord});
        }
        rings.push_back(AppendRing(out, ring));
    }
    LinkRings(out, rings[0], rings[1], kProfilePoints);
    LinkRings(out, rings[1], rings[2], kProfilePoints);
    AddRingEdges(out, rings[0], kProfilePoints);
    AddRingEdges(out, rings[1], kProfilePoints);
    AddRingEdges(out, rings[2], kProfilePoints);
    AddLongitudinalEdges(out, rings[0], rings[1], kProfilePoints, 1);
    AddLongitudinalEdges(out, rings[1], rings[2], kProfilePoints, 1);
    NormalizeEdges(out);
    return true;
}

// Vertical fin lofted along +Y; root at y=0, tip at y=height.
bool BuildVerticalStabilizer(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"height", 1.9},
                     {"root_chord", 1.6},
                     {"tip_chord", 0.7},
                     {"sweep", 0.7},
                     {"thickness", 0.10}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float height = static_cast<float>(values[0]);
    const float rootChord = static_cast<float>(values[1]);
    const float tipChord = static_cast<float>(values[2]);
    const float sweep = static_cast<float>(values[3]);
    const float thickness = static_cast<float>(values[4]);

    static const float kProfile[8][2] = {
        {-0.50f, 0.00f}, {-0.30f, 0.42f}, {-0.05f, 0.50f}, {0.25f, 0.30f},
        {0.50f, 0.00f},  {0.25f, -0.20f}, {-0.05f, -0.35f},
        {-0.30f, -0.28f},
    };
    constexpr uint32_t kProfilePoints = 8;

    std::vector<uint32_t> rings;
    for (const float s : {0.0f, 0.5f, 1.0f})
    {
        const float chord = rootChord + (tipChord - rootChord) * s;
        const float y = height * s;
        const float zOffset = sweep * s;
        std::vector<Vec3> ring;
        ring.reserve(kProfilePoints);
        for (const auto& point : kProfile)
        {
            ring.push_back(Vec3{point[1] * thickness, y,
                                zOffset + point[0] * chord});
        }
        rings.push_back(AppendRing(out, ring));
    }
    LinkRings(out, rings[0], rings[1], kProfilePoints);
    LinkRings(out, rings[1], rings[2], kProfilePoints);
    AddRingEdges(out, rings[0], kProfilePoints);
    AddRingEdges(out, rings[1], kProfilePoints);
    AddRingEdges(out, rings[2], kProfilePoints);
    AddLongitudinalEdges(out, rings[0], rings[1], kProfilePoints, 1);
    AddLongitudinalEdges(out, rings[1], rings[2], kProfilePoints, 1);
    NormalizeEdges(out);
    return true;
}

// Engine cowl along Z, intake at -length/2.
bool BuildNacelle(const std::vector<std::pair<std::string, double>>& params,
                  MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"radius", 0.45}, {"length", 2.4}}, values,
                    error)
        || !Positive(values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    const float length = static_cast<float>(values[1]);

    struct Station
    {
        float s;
        float factor;
    };
    static const Station kStations[] = {
        {-0.50f, 0.80f}, {-0.44f, 1.00f}, {-0.20f, 1.00f},
        {0.20f, 0.92f},  {0.42f, 0.72f},  {0.50f, 0.55f},
    };
    constexpr uint32_t kSegments = 16;
    std::vector<uint32_t> rings;
    for (const Station& station : kStations)
    {
        const float z = station.s * length;
        const float r = radius * station.factor;
        std::vector<Vec3> ring;
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            const float angle =
                2.0f * kPi * static_cast<float>(i) / kSegments;
            ring.push_back(Vec3{r * std::cos(angle), r * std::sin(angle), z});
        }
        rings.push_back(AppendRing(out, ring));
    }
    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        LinkRings(out, rings[i], rings[i + 1], kSegments);
    }
    AddRingEdges(out, rings[1], kSegments);
    AddRingEdges(out, rings[3], kSegments);
    AddRingEdges(out, rings[5], kSegments);
    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        AddLongitudinalEdges(out, rings[i], rings[i + 1], kSegments, 2);
    }
    NormalizeEdges(out);
    return true;
}

// Landing-gear strut from the attach point (y=0) down to y=-length.
bool BuildLandingGear(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"length", 1.0}, {"radius", 0.09}}, values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float length = static_cast<float>(values[0]);
    const float radius = static_cast<float>(values[1]);

    struct Station
    {
        float s;
        float factor;
    };
    static const Station kStations[] = {
        {0.00f, 1.00f}, {0.45f, 1.00f}, {0.55f, 1.70f},
        {0.60f, 1.70f}, {1.00f, 1.00f},
    };
    constexpr uint32_t kSegments = 8;
    std::vector<uint32_t> rings;
    for (const Station& station : kStations)
    {
        const float y = -length * station.s;
        const float r = radius * station.factor;
        std::vector<Vec3> ring;
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            const float angle =
                2.0f * kPi * static_cast<float>(i) / kSegments;
            ring.push_back(Vec3{r * std::cos(angle), y, r * std::sin(angle)});
        }
        rings.push_back(AppendRing(out, ring));
    }
    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        LinkRings(out, rings[i], rings[i + 1], kSegments);
    }
    AddRingEdges(out, rings[0], kSegments);
    AddRingEdges(out, rings[2], kSegments);
    AddRingEdges(out, rings[4], kSegments);
    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        AddLongitudinalEdges(out, rings[i], rings[i + 1], kSegments, 2);
    }
    NormalizeEdges(out);
    return true;
}

// Wheel with its axis along X, centered at the origin. Outer tread rings,
// side discs and four spokes per side make the joint rotation visible.
bool BuildWheel(const std::vector<std::pair<std::string, double>>& params,
                MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"radius", 0.42}, {"width", 0.24}}, values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    const float halfWidth = 0.5f * static_cast<float>(values[1]);
    constexpr uint32_t kSegments = 16;
    const float hubRadius = radius * 0.38f;

    std::vector<uint32_t> outer;
    std::vector<uint32_t> hub;
    for (const float x : {-halfWidth, halfWidth})
    {
        std::vector<Vec3> ring;
        std::vector<Vec3> hubRing;
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            const float angle =
                2.0f * kPi * static_cast<float>(i) / kSegments;
            ring.push_back(Vec3{x, radius * std::cos(angle),
                                radius * std::sin(angle)});
            hubRing.push_back(Vec3{x, hubRadius * std::cos(angle),
                                   hubRadius * std::sin(angle)});
        }
        outer.push_back(AppendRing(out, ring));
        hub.push_back(AppendRing(out, hubRing));
    }
    // Tread.
    LinkRings(out, outer[0], outer[1], kSegments);
    // Side discs (outer ring -> hub ring) and hub caps.
    for (std::size_t side = 0; side < 2; ++side)
    {
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            const uint32_t j = (i + 1) % kSegments;
            AddQuad(out, outer[side] + i, outer[side] + j, hub[side] + j,
                    hub[side] + i);
        }
        const float x = side == 0 ? -halfWidth : halfWidth;
        const uint32_t center = AddVertex(out, x, 0.0f, 0.0f);
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            AddTriangle(out, center, hub[side] + i,
                        hub[side] + (i + 1) % kSegments);
        }
    }
    // Ring edges on both tread rims and both hub rims.
    AddRingEdges(out, outer[0], kSegments);
    AddRingEdges(out, outer[1], kSegments);
    AddRingEdges(out, hub[0], kSegments);
    AddRingEdges(out, hub[1], kSegments);
    // Tread feature lines every quarter turn.
    for (uint32_t i = 0; i < kSegments; i += 4)
    {
        AddEdge(out, outer[0] + i, outer[1] + i);
    }
    // Four spokes per side: what actually shows the wheel spinning.
    for (std::size_t side = 0; side < 2; ++side)
    {
        for (uint32_t i = 0; i < kSegments; i += 4)
        {
            AddEdge(out, hub[side] + i, outer[side] + i);
        }
    }
    NormalizeEdges(out);
    return true;
}

// Force arrow along +Y, base at the origin, tip at y=length (unit length is
// authored in the params; the document scales y).
bool BuildArrow(const std::vector<std::pair<std::string, double>>& params,
                MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"length", 1.0},
                     {"shaft_radius", 0.06},
                     {"head_radius", 0.16},
                     {"head_length", 0.22}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float length = static_cast<float>(values[0]);
    const float shaftRadius = static_cast<float>(values[1]);
    const float headRadius = static_cast<float>(values[2]);
    const float headLength = static_cast<float>(values[3]);
    if (headLength >= length)
    {
        error = "arrow head is longer than the shaft";
        return false;
    }
    const float shaftEnd = length - headLength;
    constexpr uint32_t kSegments = 8;

    std::vector<uint32_t> rings;
    for (const float y : {0.0f, shaftEnd * 0.5f, shaftEnd})
    {
        std::vector<Vec3> ring;
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            const float angle =
                2.0f * kPi * static_cast<float>(i) / kSegments;
            ring.push_back(Vec3{shaftRadius * std::cos(angle), y,
                                shaftRadius * std::sin(angle)});
        }
        rings.push_back(AppendRing(out, ring));
    }
    LinkRings(out, rings[0], rings[1], kSegments);
    LinkRings(out, rings[1], rings[2], kSegments);

    std::vector<Vec3> headRing;
    for (uint32_t i = 0; i < kSegments; ++i)
    {
        const float angle = 2.0f * kPi * static_cast<float>(i) / kSegments;
        headRing.push_back(Vec3{headRadius * std::cos(angle), shaftEnd,
                                headRadius * std::sin(angle)});
    }
    const uint32_t headStart = AppendRing(out, headRing);
    const uint32_t headBaseCenter = AddVertex(out, 0.0f, shaftEnd, 0.0f);
    const uint32_t tip = AddVertex(out, 0.0f, length, 0.0f);
    // Close the shaft end so the arrow head never shows an open silhouette.
    for (uint32_t i = 0; i < kSegments; ++i)
    {
        const uint32_t j = (i + 1) % kSegments;
        AddTriangle(out, headBaseCenter, rings[2] + j, rings[2] + i);
        AddTriangle(out, headBaseCenter, headStart + i, headStart + j);
        AddTriangle(out, headStart + i, tip, headStart + j);
    }
    AddRingEdges(out, rings[0], kSegments);
    AddRingEdges(out, rings[2], kSegments);
    AddRingEdges(out, headStart, kSegments);
    AddLongitudinalEdges(out, rings[0], rings[1], kSegments, 2);
    AddLongitudinalEdges(out, rings[1], rings[2], kSegments, 2);
    for (uint32_t i = 0; i < kSegments; i += 2)
    {
        AddEdge(out, headStart + i, tip);
    }
    NormalizeEdges(out);
    return true;
}

// Runway along Z with a dashed centerline. The surface sits at y=0; dashes
// float 3 cm above it so the depth prepass never hides them.
bool BuildRunway(const std::vector<std::pair<std::string, double>>& params,
                 MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"width", 24.0}, {"length", 220.0}}, values,
                    error)
        || !Positive(values, error))
    {
        return false;
    }
    const float width = static_cast<float>(values[0]);
    const float length = static_cast<float>(values[1]);
    const float halfWidth = width * 0.5f;
    const float halfLength = length * 0.5f;

    const uint32_t a = AddVertex(out, -halfWidth, 0.0f, -halfLength);
    const uint32_t b = AddVertex(out, halfWidth, 0.0f, -halfLength);
    const uint32_t c = AddVertex(out, halfWidth, 0.0f, halfLength);
    const uint32_t d = AddVertex(out, -halfWidth, 0.0f, halfLength);
    AddQuad(out, a, b, c, d);
    AddEdge(out, a, b);
    AddEdge(out, b, c);
    AddEdge(out, c, d);
    AddEdge(out, d, a);

    constexpr int kDashes = 22;
    const float dashLength = 4.5f;
    const float dashWidth = 0.7f;
    const float spacing = (length - 24.0f) / static_cast<float>(kDashes - 1);
    for (int i = 0; i < kDashes; ++i)
    {
        const float z = -halfLength + 12.0f + spacing * static_cast<float>(i);
        const uint32_t p0 =
            AddVertex(out, -dashWidth * 0.5f, 0.03f, z - dashLength * 0.5f);
        const uint32_t p1 =
            AddVertex(out, dashWidth * 0.5f, 0.03f, z - dashLength * 0.5f);
        const uint32_t p2 =
            AddVertex(out, dashWidth * 0.5f, 0.03f, z + dashLength * 0.5f);
        const uint32_t p3 =
            AddVertex(out, -dashWidth * 0.5f, 0.03f, z + dashLength * 0.5f);
        AddQuad(out, p0, p1, p2, p3);
        AddEdge(out, p0, p1);
        AddEdge(out, p1, p2);
        AddEdge(out, p2, p3);
        AddEdge(out, p3, p0);
    }
    NormalizeEdges(out);
    return true;
}

// --- document helpers ------------------------------------------------------

Object& AddObject(Document& document, std::string id, ObjectType type,
                  std::string parent, std::string role)
{
    Object object;
    object.id = std::move(id);
    object.type = type;
    object.parent = std::move(parent);
    object.semanticRole = std::move(role);
    document.objects.push_back(std::move(object));
    return document.objects.back();
}

Object& AddProcedural(Document& document, const std::string& id,
                      const std::string& parent, const std::string& builder,
                      std::vector<std::pair<std::string, double>> params,
                      Transform transform, const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Mesh, parent, role);
    object.geometry.procedural = builder;
    object.geometry.params = std::move(params);
    object.transform = transform;
    return object;
}

Object& AddPrimitive(Document& document, const std::string& id,
                     const std::string& parent, PrimitiveKind kind,
                     std::vector<std::pair<std::string, double>> params,
                     Transform transform, const std::string& role)
{
    Object& object =
        AddObject(document, id, ObjectType::Primitive, parent, role);
    object.geometry.primitive = kind;
    object.geometry.params = std::move(params);
    object.transform = transform;
    return object;
}

Object& AddJoint(Document& document, const std::string& id,
                 const std::string& parent, Vec3 axis, Transform transform,
                 const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Joint, parent, role);
    object.joint.type = JointType::Revolute;
    object.joint.axis = axis;
    object.transform = transform;
    return object;
}

Vec3 MakeVec3(float x, float y, float z)
{
    return Vec3{x, y, z};
}

void AddTranslationTrack(Document& document, const std::string& id,
                         const std::string& target, float duration)
{
    Animation animation;
    animation.id = id;
    animation.target = target;
    animation.property = Property::Translation;
    animation.start = 0.0f;
    animation.end = duration;
    animation.interpolation = Interpolation::Linear;
    constexpr int kSamples = 25;
    for (int i = 0; i < kSamples; ++i)
    {
        const float t = duration * static_cast<float>(i)
            / static_cast<float>(kSamples - 1);
        const AircraftMotion motion = EvaluateAircraftMotion(t);
        KeyValue value;
        value.type = KeyValue::Type::Vec3;
        value.vec = MakeVec3(0.0f, motion.altitude, -motion.distance);
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

void AddPitchTrack(Document& document, const std::string& id,
                   const std::string& target, float duration)
{
    Animation animation;
    animation.id = id;
    animation.target = target;
    animation.property = Property::RotationEulerDeg;
    animation.start = 0.0f;
    animation.end = duration;
    animation.interpolation = Interpolation::Linear;
    constexpr int kSamples = 25;
    for (int i = 0; i < kSamples; ++i)
    {
        const float t = duration * static_cast<float>(i)
            / static_cast<float>(kSamples - 1);
        const AircraftMotion motion = EvaluateAircraftMotion(t);
        KeyValue value;
        value.type = KeyValue::Type::Vec3;
        value.vec = MakeVec3(motion.pitchDeg, 0.0f, 0.0f);
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

void AddWheelTrack(Document& document, const std::string& id,
                   const std::string& target, float radius, float duration)
{
    Animation animation;
    animation.id = id;
    animation.target = target;
    animation.property = Property::JointAngleDeg;
    animation.start = 0.0f;
    animation.end = duration;
    animation.interpolation = Interpolation::Linear;
    constexpr int kSamples = 25;
    for (int i = 0; i < kSamples; ++i)
    {
        const float t = duration * static_cast<float>(i)
            / static_cast<float>(kSamples - 1);
        const AircraftMotion motion = EvaluateAircraftMotion(t);
        KeyValue value;
        value.type = KeyValue::Type::Number;
        value.number =
            -static_cast<double>(motion.distance / radius) * kRadToDeg;
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

Annotation& AddAnnotation(Document& document, const std::string& id,
                          const std::string& text, const std::string& anchor,
                          Vec3 offset, float size, float maxWidth, int priority,
                          float start, float end,
                          const std::string& type = "object_label",
                          const std::string& placement = "world_anchored",
                          const std::string& leader = "straight",
                          bool hasScreenPosition = false, float screenX = 0.5f,
                          float screenY = 0.5f)
{
    Annotation annotation;
    annotation.id = id;
    annotation.text = text;
    annotation.anchor.object = anchor;
    annotation.anchor.offset = offset;
    annotation.size = size;
    annotation.maxWidth = maxWidth;
    annotation.priority = priority;
    annotation.start = start;
    annotation.end = end;
    annotation.type = type;
    annotation.placement = placement;
    annotation.leader = leader;
    annotation.hasScreenPosition = hasScreenPosition;
    annotation.screenX = screenX;
    annotation.screenY = screenY;
    document.annotations.push_back(std::move(annotation));
    return document.annotations.back();
}

CameraShot MakeShot(const std::string& id, ShotPreset preset, Vec3 position,
                    Vec3 target, float start, float end,
                    float transitionSeconds)
{
    CameraShot shot;
    shot.id = id;
    shot.preset = preset;
    shot.position = position;
    shot.target = target;
    shot.start = start;
    shot.end = end;
    shot.transitionSeconds = transitionSeconds;
    shot.transitionEasing = Easing::EaseInOut;
    return shot;
}

Document BuildAircraftTakeoffDocument()
{
    Document document;
    document.scene.id = "aircraft_takeoff";
    document.scene.title = "飞机如何起飞";
    document.scene.domain = "aerodynamics.aircraft_takeoff";
    document.scene.duration = kAircraftTakeoffDuration;
    document.scene.loop = false;

    document.environment.background = "black";
    document.style.lineWidth = 1.2f;
    document.style.glowIntensity = 0.22f;
    document.camera.fovDegrees = 45.0f;
    document.camera.nearPlane = 0.1f;
    document.camera.farPlane = 900.0f;

    // Static runway. The aircraft pivot starts at z=0, so the runway extends
    // 30 m behind and 190 m ahead of it.
    Transform runwayTransform;
    runwayTransform.translation = MakeVec3(0.0f, 0.0f, -80.0f);
    AddProcedural(document, "runway", "", "aircraft.runway",
                  {{"width", 24.0}, {"length", 220.0}}, runwayTransform,
                  "runway");

    // The aircraft root sits at the main-gear contact point (y=0, z=0). Pitch
    // therefore rotates about the main wheels, raising the nose exactly like
    // a real rotation. Translation carries it down the runway and into the
    // climb.
    AddObject(document, "aircraft", ObjectType::Group, "", "aircraft");

    Transform fuselageTransform;
    fuselageTransform.translation = MakeVec3(0.0f, 1.7f, -1.2f);
    AddProcedural(document, "fuselage", "aircraft", "aircraft.fuselage",
                  {{"length", 12.4}, {"radius", 0.9}}, fuselageTransform,
                  "fuselage");

    Transform wingTransform;
    wingTransform.translation = MakeVec3(0.0f, 1.55f, -0.6f);
    AddProcedural(document, "wing_right", "aircraft", "aircraft.wing",
                  {{"span", 6.8},
                   {"root_chord", 3.2},
                   {"tip_chord", 1.5},
                   {"sweep", 1.8},
                   {"thickness", 0.30},
                   {"dihedral_deg", 4.0},
                   {"side", 1.0}},
                  wingTransform, "wing");
    AddProcedural(document, "wing_left", "aircraft", "aircraft.wing",
                  {{"span", 6.8},
                   {"root_chord", 3.2},
                   {"tip_chord", 1.5},
                   {"sweep", 1.8},
                   {"thickness", 0.30},
                   {"dihedral_deg", 4.0},
                   {"side", -1.0}},
                  wingTransform, "wing");

    // Engines hang under the wings on short pylons.
    for (const float side : {-1.0f, 1.0f})
    {
        const std::string suffix = side < 0.0f ? "left" : "right";
        Transform pylonTransform;
        pylonTransform.translation = MakeVec3(side * 2.4f, 1.42f, -2.5f);
        AddPrimitive(document, "pylon_" + suffix, "aircraft",
                     PrimitiveKind::Box,
                     {{"width", 0.16}, {"height", 0.55}, {"depth", 1.0}},
                     pylonTransform, "engine_pylon");
        Transform nacelleTransform;
        nacelleTransform.translation = MakeVec3(side * 2.4f, 1.15f, -3.2f);
        AddProcedural(document, "engine_" + suffix, "aircraft",
                      "aircraft.nacelle",
                      {{"radius", 0.45}, {"length", 2.4}}, nacelleTransform,
                      "engine");
        Transform exhaustTransform;
        exhaustTransform.translation = MakeVec3(side * 2.4f, 1.15f, -1.85f);
        exhaustTransform.rotationEulerDeg = MakeVec3(90.0f, 0.0f, 0.0f);
        AddPrimitive(document, "exhaust_" + suffix, "aircraft",
                     PrimitiveKind::Cone,
                     {{"radius", 0.30}, {"height", 0.7}}, exhaustTransform,
                     "engine_exhaust");
    }

    // Tail: two horizontal halves plus the vertical fin.
    Transform hstabTransform;
    hstabTransform.translation = MakeVec3(0.0f, 2.25f, 3.7f);
    AddProcedural(document, "stabilizer_right", "aircraft", "aircraft.wing",
                  {{"span", 1.3},
                   {"root_chord", 1.5},
                   {"tip_chord", 0.8},
                   {"sweep", 0.55},
                   {"thickness", 0.10},
                   {"dihedral_deg", 0.0},
                   {"side", 1.0}},
                  hstabTransform, "horizontal_stabilizer");
    AddProcedural(document, "stabilizer_left", "aircraft", "aircraft.wing",
                  {{"span", 1.3},
                   {"root_chord", 1.5},
                   {"tip_chord", 0.8},
                   {"sweep", 0.55},
                   {"thickness", 0.10},
                   {"dihedral_deg", 0.0},
                   {"side", -1.0}},
                  hstabTransform, "horizontal_stabilizer");
    Transform vstabTransform;
    vstabTransform.translation = MakeVec3(0.0f, 2.35f, 3.6f);
    AddProcedural(document, "stabilizer_vertical", "aircraft",
                  "aircraft.stabilizer_v",
                  {{"height", 1.9},
                   {"root_chord", 1.6},
                   {"tip_chord", 0.7},
                   {"sweep", 0.7},
                   {"thickness", 0.10}},
                  vstabTransform, "vertical_stabilizer");

    // Landing gear. The builder runs from the attach point down; the joint is
    // placed at the wheel centre so the wheel spins in place.
    struct Gear
    {
        const char* name;
        const char* joint;
        const char* wheel;
        float x;
        float attachY;
        float length;
        float wheelRadius;
    };
    static const Gear kGears[] = {
        {"nose_gear", "nose_wheel_joint", "nose_wheel", 0.0f, 1.35f, 1.0f,
         0.35f},
        {"main_gear_left", "main_wheel_joint_left", "main_wheel_left", -1.8f,
         1.35f, 0.93f, 0.42f},
        {"main_gear_right", "main_wheel_joint_right", "main_wheel_right", 1.8f,
         1.35f, 0.93f, 0.42f},
    };
    for (const Gear& gear : kGears)
    {
        Transform gearTransform;
        gearTransform.translation = MakeVec3(gear.x, gear.attachY, gear.name
                                                     == std::string("nose_gear")
                                                 ? -6.9f
                                                 : 0.0f);
        AddProcedural(document, gear.name, "aircraft", "aircraft.landing_gear",
                      {{"length", gear.length}, {"radius", 0.09}},
                      gearTransform, "landing_gear");

        Transform jointTransform;
        jointTransform.translation = MakeVec3(0.0f, -gear.length, 0.0f);
        AddJoint(document, gear.joint, gear.name, MakeVec3(1.0f, 0.0f, 0.0f),
                 jointTransform, "wheel_joint");

        Transform wheelTransform;
        AddProcedural(document, gear.wheel, gear.joint, "aircraft.wheel",
                      {{"radius", gear.wheelRadius}, {"width", 0.24}},
                      wheelTransform, "wheel");
    }

    // Force vectors. They start on the airframe (wing, centre of gravity,
    // engine, tail) and point away from it, so they never replace the body.
    Transform liftTransform;
    liftTransform.translation = MakeVec3(0.0f, 2.1f, -0.8f);
    liftTransform.scale = MakeVec3(1.0f, 3.0f, 1.0f);
    AddProcedural(document, "force_lift", "aircraft", "aircraft.arrow",
                  {{"length", 1.0},
                   {"shaft_radius", 0.06},
                   {"head_radius", 0.16},
                   {"head_length", 0.22}},
                  liftTransform, "force_lift");

    Transform weightTransform;
    weightTransform.translation = MakeVec3(0.0f, 1.6f, -1.2f);
    weightTransform.rotationEulerDeg = MakeVec3(180.0f, 0.0f, 0.0f);
    weightTransform.scale = MakeVec3(1.0f, 1.4f, 1.0f);
    AddProcedural(document, "force_weight", "aircraft", "aircraft.arrow",
                  {{"length", 1.0},
                   {"shaft_radius", 0.06},
                   {"head_radius", 0.16},
                   {"head_length", 0.22}},
                  weightTransform, "force_weight");

    Transform thrustTransform;
    thrustTransform.translation = MakeVec3(0.0f, 1.15f, -2.6f);
    thrustTransform.rotationEulerDeg = MakeVec3(-90.0f, 0.0f, 0.0f);
    thrustTransform.scale = MakeVec3(1.0f, 2.0f, 1.0f);
    AddProcedural(document, "force_thrust", "aircraft", "aircraft.arrow",
                  {{"length", 1.0},
                   {"shaft_radius", 0.06},
                   {"head_radius", 0.16},
                   {"head_length", 0.22}},
                  thrustTransform, "force_thrust");

    Transform dragTransform;
    dragTransform.translation = MakeVec3(0.0f, 2.4f, 4.2f);
    dragTransform.rotationEulerDeg = MakeVec3(90.0f, 0.0f, 0.0f);
    dragTransform.scale = MakeVec3(1.0f, 1.5f, 1.0f);
    AddProcedural(document, "force_drag", "aircraft", "aircraft.arrow",
                  {{"length", 1.0},
                   {"shaft_radius", 0.06},
                   {"head_radius", 0.16},
                   {"head_length", 0.22}},
                  dragTransform, "force_drag");

    // Animation: one deterministic trajectory drives translation and pitch;
    // the wheel joints use the same distance function divided by their radius.
    AddTranslationTrack(document, "aircraft_translation", "aircraft",
                        kAircraftTakeoffDuration);
    AddPitchTrack(document, "aircraft_pitch", "aircraft",
                  kAircraftTakeoffDuration);
    AddWheelTrack(document, "nose_wheel_spin", "nose_wheel_joint", 0.35f,
                  kAircraftTakeoffDuration);
    AddWheelTrack(document, "main_wheel_spin_left", "main_wheel_joint_left",
                  0.42f, kAircraftTakeoffDuration);
    AddWheelTrack(document, "main_wheel_spin_right", "main_wheel_joint_right",
                  0.42f, kAircraftTakeoffDuration);

    // Labels. The scene title is a fixed-screen P0 label: it never moves and
    // needs no leader. Every callout is world-anchored: the text holds its
    // screen slot and a straight leader points at the part or force arrow it
    // names. When two callouts overlap the lower-priority one hides until
    // they separate.
    AddAnnotation(document, "title_takeoff", "A320 起飞剖面", "aircraft",
                  MakeVec3(0.0f, 3.0f, 0.0f), 18.0f, 320.0f, 10, 0.0f, 12.0f,
                  "scene_title", "fixed_screen", "none", true, 0.5f, 0.07f);
    AddAnnotation(document, "label_lift", "升力 L", "force_lift",
                  MakeVec3(0.0f, 1.0f, 0.0f), 18.0f, 200.0f, 9, 0.0f, 12.0f,
                  "physical_label", "world_anchored", "straight");
    AddAnnotation(document, "label_weight", "重力 W", "force_weight",
                  MakeVec3(0.0f, 1.0f, 0.0f), 18.0f, 200.0f, 8, 0.0f, 12.0f,
                  "physical_label", "world_anchored", "straight");
    AddAnnotation(document, "label_thrust", "推力 T", "force_thrust",
                  MakeVec3(0.0f, 1.0f, 0.0f), 18.0f, 200.0f, 8, 0.0f, 12.0f,
                  "physical_label", "world_anchored", "straight");
    AddAnnotation(document, "label_drag", "阻力 D", "force_drag",
                  MakeVec3(0.0f, 1.0f, 0.0f), 18.0f, 200.0f, 7, 0.0f, 12.0f,
                  "physical_label", "world_anchored", "straight");
    AddAnnotation(document, "label_wing", "机翼上表面流速快 → 压力低 → 升力",
                  "wing_right", MakeVec3(3.4f, 0.4f, 0.0f), 16.0f, 300.0f, 6,
                  1.0f, 12.0f, "annotation_note", "world_anchored",
                  "straight");
    AddAnnotation(document, "label_rotation", "绕主轮抬轮 ≈10°", "nose_gear",
                  MakeVec3(0.0f, 1.9f, 0.0f), 16.0f, 240.0f, 6, 6.0f, 12.0f,
                  "phase_label", "world_anchored", "straight");
    AddAnnotation(document, "label_liftoff", "8 s 离地：升力 ≥ 重力",
                  "main_gear_left", MakeVec3(-0.9f, 0.25f, 0.0f), 16.0f,
                  280.0f, 6, 8.0f, 12.0f, "phase_label",
                  "world_anchored", "straight");

    // Camera. KHSE shots are static, so a follow is authored as a stepped
    // sequence of short shots whose targets ride the trajectory; the 0.7 s
    // transitions turn the steps into one continuous move. Ten cuts keep the
    // whole aircraft framed through the roll, the rotation and the climb.
    const float cuts[] = {0.0f, 1.5f, 3.0f, 4.5f, 6.0f,
                          7.0f, 8.0f, 9.2f, 10.2f, 11.2f,
                          kAircraftTakeoffDuration};
    constexpr int kShotCount = 10;
    const auto midOf = [&cuts](int index)
    {
        return 0.5f * (cuts[index] + cuts[index + 1]);
    };
    const auto addShot = [&document, &cuts](const char* id, ShotPreset preset,
                                            int index, Vec3 position,
                                            Vec3 target, float transition)
    {
        document.camera.shots.push_back(
            MakeShot(id, preset, position, target, cuts[index],
                     cuts[index + 1], transition));
    };

    addShot("establishing", ShotPreset::Establishing, 0,
            MakeVec3(18.0f, 8.0f, 16.0f), MakeVec3(0.0f, 2.0f, -2.0f), 0.0f);

    for (int index = 1; index <= 3; ++index)
    {
        const AircraftMotion motion = EvaluateAircraftMotion(midOf(index));
        const std::string id = "roll_side_" + std::to_string(index);
        addShot(id.c_str(), ShotPreset::SideFollow, index,
                MakeVec3(24.0f + 1.0f * static_cast<float>(index), 4.5f,
                         -motion.distance),
                MakeVec3(0.0f, 2.2f, -motion.distance), 0.7f);
    }

    {
        const AircraftMotion motion = EvaluateAircraftMotion(midOf(4));
        addShot("rotation_side", ShotPreset::SideFollow, 4,
                MakeVec3(24.0f, 5.2f, -motion.distance + 2.0f),
                MakeVec3(0.0f, 3.0f, -motion.distance), 0.7f);
    }
    {
        const AircraftMotion motion = EvaluateAircraftMotion(midOf(5));
        addShot("nose_up", ShotPreset::CloseUp, 5,
                MakeVec3(16.0f, 5.5f, -motion.distance + 13.0f),
                MakeVec3(0.0f, 3.2f, -motion.distance - 1.0f), 0.6f);
    }
    for (int index = 6; index <= 9; ++index)
    {
        const AircraftMotion motion = EvaluateAircraftMotion(midOf(index));
        const float step = static_cast<float>(index - 6);
        const std::string id = "climb_quarter_" + std::to_string(index - 5);
        addShot(id.c_str(), ShotPreset::ThreeQuarter, index,
                MakeVec3(20.0f + 2.0f * step, motion.altitude + 8.0f + step,
                         -motion.distance + 22.0f + 2.0f * step),
                MakeVec3(0.0f, motion.altitude + 2.2f, -motion.distance),
                0.7f);
    }

    // The timeline owns every cut. Annotation windows are authored on the
    // annotations themselves, so there are no redundant visibility events.
    for (const CameraShot& shot : document.camera.shots)
    {
        TimelineEvent cut;
        cut.kind = TimelineEventKind::CameraShot;
        cut.time = shot.start;
        cut.target = shot.id;
        document.timeline.push_back(cut);
    }

    // Palette: a dawn airfield. Airframe white-blue, hot exhausts, and the
    // four force arrows each own a signal colour.
    document.style.preset = "cinematic_technical";
    document.style.primaryColor = 0xB8C6D8;
    document.style.secondaryColor = 0x4A5A6C;
    document.style.accentColor = 0xFFB347;
    document.style.glowIntensity = 0.30f;
    document.style.surfaceOpacity = 0.30f;
    document.style.bloomStrength = 1.10f;
    document.style.dofStrength = 1.0f;
    const auto paint = [&document](const char* id, unsigned int color)
    {
        for (Object& object : document.objects)
        {
            if (object.id == id)
            {
                object.color = color;
                return;
            }
        }
    };
    const auto appearance = [&document](const char* id, AppearanceMode mode,
                                        float opacity, float emissive)
    {
        for (Object& object : document.objects)
        {
            if (object.id == id)
            {
                object.appearance.mode = mode;
                object.appearance.opacity = opacity;
                object.appearance.emissive = emissive;
                return;
            }
        }
    };
    paint("runway", 0x33506B);
    paint("fuselage", 0xD7E4F0);
    paint("wing_right", 0x9DB3C8);
    paint("wing_left", 0x9DB3C8);
    paint("stabilizer_right", 0x8FA6BB);
    paint("stabilizer_left", 0x8FA6BB);
    paint("stabilizer_vertical", 0x8FA6BB);
    paint("pylon_left", 0x64798D);
    paint("pylon_right", 0x64798D);
    paint("engine_left", 0x4F6F96);
    paint("engine_right", 0x4F6F96);
    paint("exhaust_left", 0xFF8A3C);
    paint("exhaust_right", 0xFF8A3C);
    paint("nose_gear", 0x74899E);
    paint("main_gear_left", 0x74899E);
    paint("main_gear_right", 0x74899E);
    paint("nose_wheel", 0x3E5266);
    paint("main_wheel_left", 0x3E5266);
    paint("main_wheel_right", 0x3E5266);
    paint("force_lift", 0x67F0C0);
    paint("force_weight", 0xFF6B6B);
    paint("force_thrust", 0xFFB347);
    paint("force_drag", 0x7FB2FF);

    // A metallic hero body with local wireframe, a translucent vertical fin
    // and line-only support structure: four appearance modes in one scene.
    appearance("fuselage", AppearanceMode::SurfaceWithEdges, 0.46f, 0.04f);
    appearance("wing_left", AppearanceMode::SurfaceWithEdges, 0.34f, 0.03f);
    appearance("wing_right", AppearanceMode::SurfaceWithEdges, 0.34f, 0.03f);
    appearance("engine_left", AppearanceMode::SurfaceWithEdges, 0.58f, 0.06f);
    appearance("engine_right", AppearanceMode::SurfaceWithEdges, 0.58f, 0.06f);
    appearance("exhaust_left", AppearanceMode::Solid, 1.0f, 0.70f);
    appearance("exhaust_right", AppearanceMode::Solid, 1.0f, 0.70f);
    appearance("stabilizer_vertical", AppearanceMode::TransparentSurface,
               0.20f, 0.04f);
    // A faint surface gives the strip a body of its own, so the aircraft no
    // longer reads as floating over the bare haze; the edges still carry it.
    appearance("runway", AppearanceMode::TransparentSurface, 0.05f, 0.02f);
    for (const char* force :
         {"force_lift", "force_weight", "force_thrust", "force_drag"})
    {
        appearance(force, AppearanceMode::WireframeGlow, 0.0f, 0.0f);
    }

    Backdrop& backdrop = document.environment.backdrop;
    backdrop.enabled = true;
    backdrop.mode = "atmosphere";
    backdrop.topColor = 0x06101E;
    // Dusk reads from the warm glow, not from a lit floor: at 0x2C241E with
    // haze 0.20 the downward late shots were a brown wash and the runway edge
    // lights disappeared into it.
    backdrop.bottomColor = 0x1A1512;
    backdrop.glowColor = 0xFF9A55;
    backdrop.glowX = 0.52f;
    backdrop.glowY = 0.64f;
    backdrop.glowSize = 0.52f;
    backdrop.glowStrength = 0.045f;
    backdrop.stars = 0.03f;
    backdrop.nebula = 0.03f;
    backdrop.vignette = 0.54f;
    backdrop.haze = 0.10f;
    backdrop.grid = 0.12f;
    backdrop.parallax = 0.12f;

    for (const char* engine : {"engine_left", "engine_right"})
    {
        Effect exhaust;
        exhaust.id = std::string("exhaust_") + engine;
        exhaust.type = EffectType::Particles;
        exhaust.parent = engine;
        exhaust.start = 0.6f;
        exhaust.end = kAircraftTakeoffDuration;
        exhaust.particles.kind = "exhaust_particles";
        exhaust.particles.shape = EmitterShape::Point;
        exhaust.particles.center = MakeVec3(0.0f, 0.0f, 1.35f);
        exhaust.particles.count = 60;
        exhaust.particles.lifetime = 1.1f;
        exhaust.particles.speed = 2.2f;
        exhaust.particles.spread = 0.28f;
        exhaust.particles.direction = MakeVec3(0.0f, 0.0f, 1.0f);
        exhaust.particles.sizeStart = 7.0f;
        exhaust.particles.sizeEnd = 2.0f;
        exhaust.particles.colorStart = 0xFFC27A;
        exhaust.particles.colorEnd = 0xFF4F1F;
        exhaust.particles.alpha = 0.42f;
        exhaust.particles.cell = 2;
        exhaust.particles.seed =
            std::string(engine) == "engine_left" ? 31 : 47;
        document.effects.push_back(exhaust);
    }

    // Runway centreline: a travelling warm pulse shows the takeoff direction
    // independent of the camera. World-space, so it is occluded by the airframe
    // exactly like the painted surface.
    Effect centreline;
    centreline.id = "runway_centreline";
    centreline.type = EffectType::Lines;
    centreline.start = 0.0f;
    centreline.end = kAircraftTakeoffDuration;
    centreline.lines.style = "flow_line";
    centreline.lines.color = 0xFFD27A;
    centreline.lines.width = 1.8f;
    centreline.lines.glow = 0.45f;
    centreline.lines.alpha = 0.72f;
    centreline.lines.flowSpeed = 18.0f;
    centreline.lines.flowPeriod = 9.0f;
    for (int i = 0; i <= 8; ++i)
    {
        centreline.lines.points.push_back(
            MakeVec3(0.0f, 0.06f, 24.0f - 26.0f * static_cast<float>(i)));
    }
    document.effects.push_back(centreline);

    // Runway edge lights: two bright structural lines are what make the strip
    // read as a runway under the dusk haze. The wireframe outline alone was
    // lost against the ground.
    for (const float side : {-1.0f, 1.0f})
    {
        Effect edge;
        edge.id = side < 0.0f ? "runway_edge_left" : "runway_edge_right";
        edge.type = EffectType::Lines;
        edge.start = 0.0f;
        edge.end = kAircraftTakeoffDuration;
        edge.lines.style = "structural";
        edge.lines.color = 0x8FC8FF;
        edge.lines.width = 1.6f;
        edge.lines.glow = 0.40f;
        edge.lines.alpha = 0.50f;
        edge.lines.dash = 3.0f;
        edge.lines.points = {MakeVec3(side * 11.0f, 0.05f, 30.0f),
                             MakeVec3(side * 11.0f, 0.05f, -190.0f)};
        document.effects.push_back(edge);
    }

    // Airflow streamlines: accelerated flow over the upper wing surface and a
    // slower, dashed freestream line under the wing. These carry the
    // pressure-difference story in the line channel itself, not only in the
    // annotation text.
    Effect airflow;
    airflow.id = "wing_airflow";
    airflow.type = EffectType::Lines;
    airflow.parent = "wing_right";
    airflow.start = 1.0f;
    airflow.end = kAircraftTakeoffDuration;
    airflow.lines.style = "flow_line";
    airflow.lines.color = 0x67E8FF;
    airflow.lines.width = 1.8f;
    airflow.lines.glow = 0.60f;
    airflow.lines.alpha = 0.55f;
    airflow.lines.dash = 1.1f;
    airflow.lines.flowSpeed = 18.0f;
    airflow.lines.flowPeriod = 7.0f;
    for (int i = 0; i <= 10; ++i)
    {
        const float u = static_cast<float>(i) / 10.0f;
        airflow.lines.points.push_back(
            MakeVec3(0.4f + 6.2f * u,
                     0.55f + 0.45f * std::sin(u * kPi * 2.4f),
                     -1.75f + 0.55f * u));
    }
    document.effects.push_back(airflow);

    Effect freestream;
    freestream.id = "freestream";
    freestream.type = EffectType::Lines;
    freestream.parent = "wing_left";
    freestream.start = 1.0f;
    freestream.end = kAircraftTakeoffDuration;
    freestream.lines.style = "flow_line";
    freestream.lines.color = 0x7FB2FF;
    freestream.lines.width = 1.2f;
    freestream.lines.glow = 0.35f;
    freestream.lines.alpha = 0.35f;
    freestream.lines.dash = 1.8f;
    freestream.lines.flowSpeed = 12.0f;
    freestream.lines.flowPeriod = 8.0f;
    for (int i = 0; i <= 8; ++i)
    {
        const float u = static_cast<float>(i) / 8.0f;
        freestream.lines.points.push_back(
            MakeVec3(-0.4f - 6.0f * u, -0.55f, -1.9f + 0.35f * u));
    }
    document.effects.push_back(freestream);

    // Lift as a semantic force vector with a camera-facing arrowhead, rising
    // from the centre of gravity. The 3D arrow mesh stays for volume; the line
    // makes the vector readable from any camera distance.
    Effect liftLine;
    liftLine.id = "lift_vector";
    liftLine.type = EffectType::Lines;
    liftLine.parent = "force_lift";
    liftLine.start = 2.0f;
    liftLine.end = kAircraftTakeoffDuration;
    liftLine.lines.style = "force_vector";
    liftLine.lines.color = 0x67F0C0;
    liftLine.lines.width = 2.4f;
    liftLine.lines.glow = 0.70f;
    liftLine.lines.alpha = 0.90f;
    liftLine.lines.arrow = true;
    // Local space of force_lift is scaled 3x in Y, so unit local length is the
    // 3 m arrow the 3D mesh already draws. Matching it keeps one arrowhead.
    liftLine.lines.points = {MakeVec3(0.0f, 0.0f, 0.0f),
                             MakeVec3(0.0f, 1.0f, 0.0f)};
    document.effects.push_back(liftLine);

    // The aircraft's ground track: a motion path that stays in the world, so
    // the climb is legible even when the follow camera moves with the body.
    Effect groundTrack;
    groundTrack.id = "takeoff_track";
    groundTrack.type = EffectType::Lines;
    groundTrack.start = 0.0f;
    groundTrack.end = kAircraftTakeoffDuration;
    groundTrack.lines.style = "motion_path";
    groundTrack.lines.color = 0xFFB347;
    groundTrack.lines.width = 1.4f;
    groundTrack.lines.glow = 0.28f;
    groundTrack.lines.alpha = 0.28f;
    groundTrack.lines.dash = 2.2f;
    groundTrack.lines.arrow = true;
    for (int i = 0; i <= 16; ++i)
    {
        const float t = kAircraftTakeoffDuration * static_cast<float>(i) / 16.0f;
        const AircraftMotion motion = EvaluateAircraftMotion(t);
        groundTrack.lines.points.push_back(
            MakeVec3(0.0f, motion.altitude + 0.05f, -motion.distance));
    }
    document.effects.push_back(groundTrack);

    return document;
}

bool ContainsAscii(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

} // namespace

AircraftMotion EvaluateAircraftMotion(float time)
{
    AircraftMotion motion;
    const float t = std::clamp(time, 0.0f, kAircraftTakeoffDuration);
    if (t <= 3.0f)
    {
        motion.distance = 0.5f * 2.5f * t * t;
        motion.speed = 2.5f * t;
    }
    else if (t <= 6.0f)
    {
        const float dt = t - 3.0f;
        motion.distance = 11.25f + 7.5f * dt + 0.75f * dt * dt;
        motion.speed = 7.5f + 1.5f * dt;
    }
    else if (t <= 8.0f)
    {
        motion.distance = 40.5f + 12.0f * (t - 6.0f);
        motion.speed = 12.0f;
    }
    else
    {
        motion.distance = 64.5f + 14.0f * (t - 8.0f);
        motion.speed = 14.0f;
    }
    if (t > 8.0f)
    {
        const float dt = t - 8.0f;
        motion.altitude = 1.25f * dt * dt;
    }

    // Nose-up schedule: hold, rotate to 10 deg by liftoff, ease up through
    // 14 deg, then relax in the climb. Smoothstep segments keep the camera
    // and the rendered pitch on the same curve.
    struct PitchKey
    {
        float t;
        float deg;
    };
    static const PitchKey kPitch[] = {
        {0.0f, 0.0f},  {5.5f, 0.0f}, {6.0f, 3.0f},  {7.0f, 7.0f},
        {8.0f, 10.0f}, {9.5f, 12.0f}, {10.5f, 14.0f}, {12.0f, 8.0f},
    };
    constexpr std::size_t kPitchCount = sizeof(kPitch) / sizeof(kPitch[0]);
    if (t <= 0.0f)
    {
        motion.pitchDeg = 0.0f;
    }
    else if (t >= kAircraftTakeoffDuration)
    {
        motion.pitchDeg = kPitch[kPitchCount - 1].deg;
    }
    else
    {
        for (std::size_t i = 0; i + 1 < kPitchCount; ++i)
        {
            if (t <= kPitch[i + 1].t)
            {
                const float span = kPitch[i + 1].t - kPitch[i].t;
                float u = span > 0.0f ? (t - kPitch[i].t) / span : 1.0f;
                u = std::clamp(u, 0.0f, 1.0f);
                u = u * u * (3.0f - 2.0f * u);
                motion.pitchDeg =
                    kPitch[i].deg + (kPitch[i + 1].deg - kPitch[i].deg) * u;
                break;
            }
        }
    }
    return motion;
}

namespace internal
{

void RegisterAircraftBuilders(GeometryRegistry& registry)
{
    registry.RegisterProcedural("aircraft.fuselage", BuildFuselage);
    registry.RegisterProcedural("aircraft.wing", BuildWing);
    registry.RegisterProcedural("aircraft.stabilizer_v",
                                BuildVerticalStabilizer);
    registry.RegisterProcedural("aircraft.nacelle", BuildNacelle);
    registry.RegisterProcedural("aircraft.landing_gear", BuildLandingGear);
    registry.RegisterProcedural("aircraft.wheel", BuildWheel);
    registry.RegisterProcedural("aircraft.arrow", BuildArrow);
    registry.RegisterProcedural("aircraft.runway", BuildRunway);
}

std::string BuildAircraftTakeoffJson()
{
    return SerializeDocument(BuildAircraftTakeoffDocument());
}

bool MatchesAircraftIntent(const std::string& commandLower)
{
    return ContainsAscii(commandLower, "飞机")
        || ContainsAscii(commandLower, "客机")
        || ContainsAscii(commandLower, "aircraft")
        || ContainsAscii(commandLower, "airplane")
        || ContainsAscii(commandLower, "takeoff")
        || ContainsAscii(commandLower, "take-off")
        || ContainsAscii(commandLower, "take off")
        || ContainsAscii(commandLower, "fixed-wing");
}

} // namespace internal

} // namespace klina::khse
