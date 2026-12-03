// Four-stroke engine template.
//
// One cylinder, cut away: the crankcase/cylinder/head are edge-only frames so
// the piston, rod, crank and valves are readable through them. The mechanism
// is a real slider-crank:
//
//   crank angle theta(t) = 720 deg * t / 8 s        (one 720 deg cycle)
//   crank pin            = (-r sin theta, r cos theta)
//   piston pin height    = r cos theta + sqrt(L^2 - r^2 sin^2 theta)
//   rod world angle      = -asin(r sin theta / L)  (about Z, from +Y)
//   rod local angle      = rod world angle - theta
//
// The rod is parented to the rotating crank at the crank-pin offset, so the
// tree is not over-constrained: the crank rotates, the rod swings relative to
// it, and the piston follows. All three tracks are sampled from the same
// function.

#include <cmath>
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

constexpr float kCycleSeconds = 8.0f;
constexpr float kCrankRadius = 0.22f;
constexpr float kRodLength = 0.62f;
constexpr float kCrankDegPerSecond = 720.0f / kCycleSeconds;
constexpr int kMotionSamples = 61; // 12 deg of crank between keys
constexpr uint32_t kSegments = 16;

float CrankAngleDeg(float time)
{
    return kCrankDegPerSecond * time;
}

float PistonPinHeight(float crankDeg)
{
    const float theta = crankDeg * kDegToRad;
    const float s = kCrankRadius * std::sin(theta);
    return kCrankRadius * std::cos(theta)
        + std::sqrt(kRodLength * kRodLength - s * s);
}

float RodWorldAngleDeg(float crankDeg)
{
    const float theta = crankDeg * kDegToRad;
    return -std::asin(kCrankRadius * std::sin(theta) / kRodLength) * kRadToDeg;
}

float RodLocalAngleDeg(float crankDeg)
{
    return RodWorldAngleDeg(crankDeg) - crankDeg;
}

// --- geometry helpers ------------------------------------------------------

std::vector<Vec3> CircleXZ(float centerX, float centerZ, float y, float radius)
{
    std::vector<Vec3> points;
    points.reserve(kSegments);
    for (uint32_t i = 0; i < kSegments; ++i)
    {
        const float angle =
            2.0f * kPi * static_cast<float>(i) / static_cast<float>(kSegments);
        points.push_back(Vec3{centerX + radius * std::cos(angle), y,
                              centerZ + radius * std::sin(angle)});
    }
    return points;
}

std::vector<Vec3> CircleXY(float centerX, float centerY, float z,
                           float radius, uint32_t segments)
{
    std::vector<Vec3> points;
    points.reserve(segments);
    for (uint32_t i = 0; i < segments; ++i)
    {
        const float angle =
            2.0f * kPi * static_cast<float>(i) / static_cast<float>(segments);
        points.push_back(Vec3{centerX + radius * std::cos(angle),
                              centerY + radius * std::sin(angle), z});
    }
    return points;
}

// Solid cylinder along +Y with caps, ring edges and `every` longitudes.
void TubeY(MeshData& mesh, float centerX, float centerZ, float y0, float y1,
           float radius, bool caps, uint32_t every)
{
    const uint32_t a = AppendRing(mesh, CircleXZ(centerX, centerZ, y0, radius));
    const uint32_t b = AppendRing(mesh, CircleXZ(centerX, centerZ, y1, radius));
    LinkRings(mesh, a, b, kSegments);
    AddRingEdges(mesh, a, kSegments);
    AddRingEdges(mesh, b, kSegments);
    AddLongitudinalEdges(mesh, a, b, kSegments, every);
    if (caps)
    {
        const uint32_t bottom = AddVertex(mesh, centerX, y0, centerZ);
        const uint32_t top = AddVertex(mesh, centerX, y1, centerZ);
        for (uint32_t i = 0; i < kSegments; ++i)
        {
            const uint32_t j = (i + 1) % kSegments;
            AddTriangle(mesh, bottom, a + j, a + i);
            AddTriangle(mesh, top, b + i, b + j);
        }
    }
}

// Solid cylinder along Z, centered at (centerX, centerY) in the XY plane.
void TubeZ(MeshData& mesh, float centerX, float centerY, float z0, float z1,
           float radius, uint32_t segments, bool caps, uint32_t every)
{
    const uint32_t a = AppendRing(
        mesh, CircleXY(centerX, centerY, z0, radius, segments));
    const uint32_t b = AppendRing(
        mesh, CircleXY(centerX, centerY, z1, radius, segments));
    LinkRings(mesh, a, b, segments);
    AddRingEdges(mesh, a, segments);
    AddRingEdges(mesh, b, segments);
    AddLongitudinalEdges(mesh, a, b, segments, every);
    if (caps)
    {
        const uint32_t front = AddVertex(mesh, centerX, centerY, z0);
        const uint32_t back = AddVertex(mesh, centerX, centerY, z1);
        for (uint32_t i = 0; i < segments; ++i)
        {
            const uint32_t j = (i + 1) % segments;
            AddTriangle(mesh, front, a + j, a + i);
            AddTriangle(mesh, back, b + i, b + j);
        }
    }
}

// Edge-only box: the cutaway frame of the engine.
void BoxOutline(MeshData& mesh, float x0, float x1, float y0, float y1, float z0,
                float z1)
{
    const uint32_t p000 = AddVertex(mesh, x0, y0, z0);
    const uint32_t p100 = AddVertex(mesh, x1, y0, z0);
    const uint32_t p110 = AddVertex(mesh, x1, y1, z0);
    const uint32_t p010 = AddVertex(mesh, x0, y1, z0);
    const uint32_t p001 = AddVertex(mesh, x0, y0, z1);
    const uint32_t p101 = AddVertex(mesh, x1, y0, z1);
    const uint32_t p111 = AddVertex(mesh, x1, y1, z1);
    const uint32_t p011 = AddVertex(mesh, x0, y1, z1);
    AddEdge(mesh, p000, p100);
    AddEdge(mesh, p100, p110);
    AddEdge(mesh, p110, p010);
    AddEdge(mesh, p010, p000);
    AddEdge(mesh, p001, p101);
    AddEdge(mesh, p101, p111);
    AddEdge(mesh, p111, p011);
    AddEdge(mesh, p011, p001);
    AddEdge(mesh, p000, p001);
    AddEdge(mesh, p100, p101);
    AddEdge(mesh, p110, p111);
    AddEdge(mesh, p010, p011);
}

// Solid box with caps: the connecting-rod beam and similar small parts.
void SolidBox(MeshData& mesh, float x0, float x1, float y0, float y1, float z0,
              float z1)
{
    const uint32_t p000 = AddVertex(mesh, x0, y0, z0);
    const uint32_t p100 = AddVertex(mesh, x1, y0, z0);
    const uint32_t p110 = AddVertex(mesh, x1, y1, z0);
    const uint32_t p010 = AddVertex(mesh, x0, y1, z0);
    const uint32_t p001 = AddVertex(mesh, x0, y0, z1);
    const uint32_t p101 = AddVertex(mesh, x1, y0, z1);
    const uint32_t p111 = AddVertex(mesh, x1, y1, z1);
    const uint32_t p011 = AddVertex(mesh, x0, y1, z1);
    AddQuad(mesh, p000, p100, p110, p010); // front (-Z)
    AddQuad(mesh, p101, p001, p011, p111); // back (+Z)
    AddQuad(mesh, p001, p000, p010, p011); // left
    AddQuad(mesh, p100, p101, p111, p110); // right
    AddQuad(mesh, p010, p110, p111, p011); // top
    AddQuad(mesh, p000, p001, p101, p100); // bottom
    AddEdge(mesh, p000, p100);
    AddEdge(mesh, p100, p110);
    AddEdge(mesh, p110, p010);
    AddEdge(mesh, p010, p000);
    AddEdge(mesh, p001, p101);
    AddEdge(mesh, p101, p111);
    AddEdge(mesh, p111, p011);
    AddEdge(mesh, p011, p001);
    AddEdge(mesh, p000, p001);
    AddEdge(mesh, p100, p101);
    AddEdge(mesh, p110, p111);
    AddEdge(mesh, p010, p011);
}

// --- builders --------------------------------------------------------------

bool BuildCrankcase(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"width", 0.84}, {"height", 0.68}, {"depth", 0.60}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float halfWidth = static_cast<float>(values[0]) * 0.5f;
    const float halfHeight = static_cast<float>(values[1]) * 0.5f;
    const float halfDepth = static_cast<float>(values[2]) * 0.5f;
    const float centerY = 0.0f;
    // A ghosted wall, not a bare frame: the case is a lit surface the camera
    // can pass beside, so the shaft inside reads as being *in* something.
    SolidBox(out, -halfWidth, halfWidth, centerY - halfHeight,
             centerY + halfHeight, -halfDepth, halfDepth);

    // Main-bearing rings where the crankshaft passes through the walls.
    for (const float z : {-halfDepth, halfDepth})
    {
        const uint32_t ring = AppendRing(
            out, CircleXY(0.0f, centerY, z, 0.075f, 12));
        AddRingEdges(out, ring, 12);
    }
    NormalizeEdges(out);
    return true;
}

bool BuildCylinder(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"radius", 0.19}, {"base_y", 0.30}, {"deck_y", 1.05}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    const float baseY = static_cast<float>(values[1]);
    const float deckY = static_cast<float>(values[2]);
    if (!(deckY > baseY))
    {
        error = "deck_y must be above base_y";
        return false;
    }

    std::vector<uint32_t> rings;
    for (const float y : {baseY, (baseY + deckY) * 0.5f, deckY})
    {
        const uint32_t ring = AppendRing(out, CircleXZ(0.0f, 0.0f, y, radius));
        AddRingEdges(out, ring, kSegments);
        rings.push_back(ring);
    }
    for (std::size_t i = 0; i + 1 < rings.size(); ++i)
    {
        // No caps: the bore is a glass sleeve around the piston, and a
        // lid would both hide the piston and read as a solid block.
        LinkRings(out, rings[i], rings[i + 1], kSegments);
        AddLongitudinalEdges(out, rings[i], rings[i + 1], kSegments, 4);
    }
    NormalizeEdges(out);
    return true;
}

bool BuildHead(const std::vector<std::pair<std::string, double>>& params,
               MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"half_width", 0.28},
                     {"base_y", 1.05},
                     {"deck_y", 1.32},
                     {"half_depth", 0.24}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float halfWidth = static_cast<float>(values[0]);
    const float baseY = static_cast<float>(values[1]);
    const float deckY = static_cast<float>(values[2]);
    const float halfDepth = static_cast<float>(values[3]);
    if (!(deckY > baseY))
    {
        error = "deck_y must be above base_y";
        return false;
    }
    // Deck and walls are real surfaces so the head reads as a chamber rather
    // than a drawn cage; its translucency is what keeps the valve stems and
    // the plug well visible through it.
    SolidBox(out, -halfWidth, halfWidth, baseY, deckY, -halfDepth, halfDepth);

    // Valve guides at the two seat centres.
    for (const float x : {-0.10f, 0.10f})
    {
        for (const float y : {baseY, deckY})
        {
            const uint32_t ring =
                AppendRing(out, CircleXZ(x, 0.0f, y, 0.055f));
            AddRingEdges(out, ring, 12);
        }
    }
    // Spark-plug well in the middle.
    const uint32_t well =
        AppendRing(out, CircleXZ(0.0f, 0.0f, deckY, 0.035f));
    AddRingEdges(out, well, 12);
    NormalizeEdges(out);
    return true;
}

bool BuildCrankshaft(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"crank_radius", kCrankRadius},
                     {"journal_radius", 0.05},
                     {"web_radius", 0.17},
                     {"flywheel_radius", 0.30}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float crankRadius = static_cast<float>(values[0]);
    const float journal = static_cast<float>(values[1]);
    const float web = static_cast<float>(values[2]);
    const float flywheel = static_cast<float>(values[3]);

    TubeZ(out, 0.0f, 0.0f, -0.34f, 0.34f, journal, 12, true, 3);
    // Webs bridge the main journal and the crank pin.
    TubeZ(out, 0.0f, crankRadius * 0.5f, -0.15f, -0.09f, web, 14, true, 2);
    TubeZ(out, 0.0f, crankRadius * 0.5f, 0.09f, 0.15f, web, 14, true, 2);
    TubeZ(out, 0.0f, crankRadius, -0.17f, 0.17f, 0.045f, 12, true, 3);
    // Flywheel with spokes.
    TubeZ(out, 0.0f, 0.0f, -0.33f, -0.29f, flywheel, 20, false, 5);
    const uint32_t hub =
        AppendRing(out, CircleXY(0.0f, 0.0f, -0.33f, flywheel * 0.30f, 20));
    const uint32_t rim =
        AppendRing(out, CircleXY(0.0f, 0.0f, -0.33f, flywheel, 20));
    for (uint32_t i = 0; i < 20; i += 5)
    {
        AddEdge(out, hub + i, rim + i);
    }
    AddRingEdges(out, hub, 20);
    NormalizeEdges(out);
    return true;
}

bool BuildPiston(const std::vector<std::pair<std::string, double>>& params,
                 MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"radius", 0.16}, {"crown", 0.14}, {"skirt", -0.14}},
                    values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    const float crown = static_cast<float>(values[1]);
    const float skirt = static_cast<float>(values[2]);
    // The skirt height is negative on purpose (it sits below the pin), so the
    // generic positive check does not apply here.
    if (!(radius > 0.0f) || !(crown > skirt) || crown > 10000.0f)
    {
        error = "invalid piston dimensions";
        return false;
    }

    // Outer wall with a closed crown.
    TubeY(out, 0.0f, 0.0f, skirt, crown, radius, false, 2);
    const uint32_t top = AppendRing(
        out, CircleXZ(0.0f, 0.0f, crown, radius));
    const uint32_t center = AddVertex(out, 0.0f, crown, 0.0f);
    for (uint32_t i = 0; i < kSegments; ++i)
    {
        AddTriangle(out, center, top + i, top + (i + 1) % kSegments);
    }

    // Ring grooves: tight rings just under the crown.
    for (const float y : {crown - 0.025f, crown - 0.055f})
    {
        const uint32_t ring =
            AppendRing(out, CircleXZ(0.0f, 0.0f, y, radius + 0.004f));
        AddRingEdges(out, ring, kSegments);
    }

    // Piston pin boss across Z.
    TubeZ(out, 0.0f, 0.0f, -0.10f, 0.10f, 0.040f, 10, true, 2);
    NormalizeEdges(out);
    return true;
}

bool BuildRod(const std::vector<std::pair<std::string, double>>& params,
              MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"length", kRodLength},
                     {"big_end", 0.085},
                     {"small_end", 0.042}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float length = static_cast<float>(values[0]);
    const float bigEnd = static_cast<float>(values[1]);
    const float smallEnd = static_cast<float>(values[2]);

    TubeZ(out, 0.0f, 0.0f, -0.030f, 0.030f, bigEnd, 14, true, 2);
    TubeZ(out, 0.0f, length, -0.025f, 0.025f, smallEnd, 12, true, 2);
    SolidBox(out, -0.028f, 0.028f, bigEnd * 0.7f, length - smallEnd * 0.7f,
             -0.018f, 0.018f);
    // X-brace on the visible face so the beam reads as a forged rod.
    const uint32_t a = AddVertex(out, -0.028f, bigEnd * 0.7f, 0.018f);
    const uint32_t b = AddVertex(out, 0.028f, length - smallEnd * 0.7f, 0.018f);
    const uint32_t c = AddVertex(out, 0.028f, bigEnd * 0.7f, 0.018f);
    const uint32_t d = AddVertex(out, -0.028f, length - smallEnd * 0.7f, 0.018f);
    AddEdge(out, a, b);
    AddEdge(out, c, d);
    NormalizeEdges(out);
    return true;
}

bool BuildValve(const std::vector<std::pair<std::string, double>>& params,
                MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"head_radius", 0.055}, {"stem_length", 0.30},
                     {"stem_radius", 0.014}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float head = static_cast<float>(values[0]);
    const float stemLength = static_cast<float>(values[1]);
    const float stem = static_cast<float>(values[2]);

    TubeY(out, 0.0f, 0.0f, -0.012f, 0.012f, head, true, 3);
    TubeY(out, 0.0f, 0.0f, 0.0f, stemLength, stem, false, 1);
    const uint32_t keeper = AppendRing(
        out, CircleXZ(0.0f, 0.0f, stemLength - 0.03f, stem * 1.25f));
    AddRingEdges(out, keeper, kSegments);
    NormalizeEdges(out);
    return true;
}

bool BuildSparkPlug(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"length", 0.16}, {"radius", 0.028}}, values,
                    error)
        || !Positive(values, error))
    {
        return false;
    }
    const float length = static_cast<float>(values[0]);
    const float radius = static_cast<float>(values[1]);
    TubeY(out, 0.0f, 0.0f, 0.0f, length, radius, true, 2);
    const uint32_t hex =
        AppendRing(out, CircleXZ(0.0f, 0.0f, length * 0.35f, radius * 1.35f));
    AddRingEdges(out, hex, kSegments);
    NormalizeEdges(out);
    return true;
}

// --- document authoring ----------------------------------------------------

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
                 const std::string& parent, JointType type, Vec3 axis,
                 Transform transform, const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Joint, parent, role);
    object.joint.type = type;
    object.joint.axis = axis;
    object.transform = transform;
    return object;
}

Vec3 MakeVec3(float x, float y, float z)
{
    return Vec3{x, y, z};
}

void AddCrankTrack(Document& document)
{
    Animation animation;
    animation.id = "crank_rotation";
    animation.target = "crank_joint";
    animation.property = Property::JointAngleDeg;
    animation.start = 0.0f;
    animation.end = kCycleSeconds;
    animation.interpolation = Interpolation::Linear;
    for (int i = 0; i < kMotionSamples; ++i)
    {
        const float t =
            kCycleSeconds * static_cast<float>(i)
            / static_cast<float>(kMotionSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Number;
        value.number = static_cast<double>(CrankAngleDeg(t));
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

void AddRodTrack(Document& document)
{
    Animation animation;
    animation.id = "rod_swing";
    animation.target = "rod_joint";
    animation.property = Property::JointAngleDeg;
    animation.start = 0.0f;
    animation.end = kCycleSeconds;
    animation.interpolation = Interpolation::Linear;
    for (int i = 0; i < kMotionSamples; ++i)
    {
        const float t =
            kCycleSeconds * static_cast<float>(i)
            / static_cast<float>(kMotionSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Number;
        value.number =
            static_cast<double>(RodLocalAngleDeg(CrankAngleDeg(t)));
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

void AddPistonTrack(Document& document)
{
    Animation animation;
    animation.id = "piston_stroke";
    animation.target = "piston";
    animation.property = Property::Translation;
    animation.start = 0.0f;
    animation.end = kCycleSeconds;
    animation.interpolation = Interpolation::Linear;
    for (int i = 0; i < kMotionSamples; ++i)
    {
        const float t =
            kCycleSeconds * static_cast<float>(i)
            / static_cast<float>(kMotionSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Vec3;
        value.vec = MakeVec3(0.0f, PistonPinHeight(CrankAngleDeg(t)), 0.0f);
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

void AddValveTrack(Document& document, const std::string& id,
                   const std::string& target, float open, float close,
                   float lift)
{
    Animation animation;
    animation.id = id;
    animation.target = target;
    animation.property = Property::JointOffset;
    animation.start = 0.0f;
    animation.end = kCycleSeconds;
    animation.interpolation = Interpolation::Linear;
    const auto add = [&](float t, float value)
    {
        KeyValue key;
        key.type = KeyValue::Type::Number;
        key.number = static_cast<double>(value);
        animation.keyframes.push_back(Keyframe{t, key});
    };
    add(0.0f, 0.0f);
    add(open, 0.0f);
    add(open + 0.18f, lift);
    add(close - 0.18f, lift);
    add(close, 0.0f);
    add(kCycleSeconds, 0.0f);
    document.animations.push_back(std::move(animation));
}

void AddSparkTrack(Document& document)
{
    Animation animation;
    animation.id = "spark_flash";
    animation.target = "spark_flash";
    animation.property = Property::Visibility;
    animation.start = 0.0f;
    animation.end = kCycleSeconds;
    animation.interpolation = Interpolation::Step;
    const auto add = [&](float t, bool visible)
    {
        KeyValue key;
        key.type = KeyValue::Type::Bool;
        key.boolean = visible;
        animation.keyframes.push_back(Keyframe{t, key});
    };
    // The spark is physically instantaneous; it is held for a third of a
    // second so the flash survives the camera cut at top dead centre and is
    // still readable in the power-stroke shot.
    add(0.0f, false);
    add(3.95f, false);
    add(3.96f, true);
    add(4.30f, true);
    add(4.31f, false);
    add(kCycleSeconds, false);
    document.animations.push_back(std::move(animation));
}

Annotation& AddAnnotation(Document& document, const std::string& id,
                          const std::string& text, const std::string& anchor,
                          Vec3 offset, float start, float end, int priority = 2,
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
    annotation.size = 18.0f;
    annotation.maxWidth = 240.0f;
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
                    Vec3 target, float start, float end)
{
    CameraShot shot;
    shot.id = id;
    shot.preset = preset;
    shot.position = position;
    shot.target = target;
    shot.start = start;
    shot.end = end;
    shot.transitionSeconds = 0.45f;
    shot.transitionEasing = Easing::EaseInOut;
    return shot;
}

Document BuildEngineFourStrokeDocument()
{
    Document document;
    document.scene.id = "engine_four_stroke";
    document.scene.title = "四冲程发动机如何工作";
    document.scene.domain = "mechanics.four_stroke_engine";
    document.scene.duration = kCycleSeconds;
    // A cycle repeats: the desktop wraps the turn clock and the runtime's
    // PlaybackClock honours the same flag.
    document.scene.loop = true;

    document.environment.background = "black";
    document.style.lineWidth = 1.2f;
    document.style.glowIntensity = 0.22f;
    document.camera.fovDegrees = 45.0f;
    document.camera.nearPlane = 0.02f;
    document.camera.farPlane = 60.0f;

    AddObject(document, "engine", ObjectType::Group, "", "engine");

    Transform crankcaseTransform;
    AddProcedural(document, "crankcase", "engine", "engine.crankcase", {},
                  crankcaseTransform, "crankcase");

    Transform cylinderTransform;
    AddProcedural(document, "cylinder", "engine", "engine.cylinder", {},
                  cylinderTransform, "cylinder");

    Transform headTransform;
    AddProcedural(document, "cylinder_head", "engine", "engine.head", {},
                  headTransform, "cylinder_head");

    // Crankshaft at the origin; everything else hangs off it.
    Transform crankTransform;
    AddJoint(document, "crank_joint", "engine", JointType::Revolute,
             MakeVec3(0.0f, 0.0f, 1.0f), crankTransform, "crankshaft_joint");
    Transform crankMeshTransform;
    AddProcedural(document, "crankshaft", "crank_joint", "engine.crankshaft",
                  {}, crankMeshTransform, "crankshaft");

    // The rod's origin is the crank pin, so the crank rotation carries the big
    // end around the circle and the rod joint only swings relative to it.
    Transform rodTransform;
    rodTransform.translation = MakeVec3(0.0f, kCrankRadius, 0.0f);
    AddJoint(document, "rod_joint", "crank_joint", JointType::Revolute,
             MakeVec3(0.0f, 0.0f, 1.0f), rodTransform, "connecting_rod_joint");
    Transform rodMeshTransform;
    AddProcedural(document, "connecting_rod", "rod_joint", "engine.rod", {},
                  rodMeshTransform, "connecting_rod");

    // Piston pin at the mesh origin; the track animates the pin height.
    Transform pistonTransform;
    pistonTransform.translation =
        MakeVec3(0.0f, PistonPinHeight(0.0f), 0.0f);
    AddProcedural(document, "piston", "engine", "engine.piston", {},
                  pistonTransform, "piston");

    // Valves: prismatic joints along Y, opening downward into the cylinder.
    struct ValveSpec
    {
        const char* id;
        const char* joint;
        const char* role;
        float x;
    };
    static const ValveSpec kValves[] = {
        {"intake_valve", "intake_valve_joint", "intake_valve", -0.10f},
        {"exhaust_valve", "exhaust_valve_joint", "exhaust_valve", 0.10f},
    };
    for (const ValveSpec& valve : kValves)
    {
        Transform jointTransform;
        jointTransform.translation = MakeVec3(valve.x, 1.05f, 0.0f);
        AddJoint(document, valve.joint, "engine", JointType::Prismatic,
                 MakeVec3(0.0f, 1.0f, 0.0f), jointTransform,
                 std::string(valve.role) + "_joint");
        Transform valveTransform;
        AddProcedural(document, valve.id, valve.joint, "engine.valve", {},
                      valveTransform, valve.role);
    }

    Transform plugTransform;
    plugTransform.translation = MakeVec3(0.0f, 1.32f, 0.0f);
    AddProcedural(document, "spark_plug", "engine", "engine.spark_plug", {},
                  plugTransform, "spark_plug");

    // Ignition flash: hidden by default, shown by a step visibility track for
    // the instant around top dead centre of the power stroke.
    Transform flashTransform;
    flashTransform.translation = MakeVec3(0.0f, 1.02f, 0.0f);
    Object& flash = AddPrimitive(
        document, "spark_flash", "engine", PrimitiveKind::Sphere,
        {{"radius", 0.040}}, flashTransform, "ignition_flash");
    flash.visible = false;

    AddCrankTrack(document);
    AddRodTrack(document);
    AddPistonTrack(document);
    // Intake: open through the first stroke, exhaust through the fourth.
    AddValveTrack(document, "intake_lift", "intake_valve_joint", 0.10f, 1.90f,
                  -0.06f);
    AddValveTrack(document, "exhaust_lift", "exhaust_valve_joint", 6.10f, 7.90f,
                  -0.06f);
    AddSparkTrack(document);

    // The engine title is fixed on screen (P0, no leader); one phase label
    // per stroke (its window is the stroke); one mechanism label over the
    // first two seconds; and P3 component callouts that may be hidden when a
    // detail shot is too crowded.
    AddAnnotation(document, "title_engine", "四冲程发动机工作循环", "engine",
                  MakeVec3(0.0f, 1.7f, 0.0f), 0.0f, 8.0f, 10, "scene_title",
                  "fixed_screen", "none", true, 0.5f, 0.07f);
    // Callouts are world-anchored: the text keeps a stable screen slot and a
    // straight leader points at the part it names, so the mechanism can move
    // underneath without dragging the text. Overlapping callouts hide the
    // lower-priority one until they separate.
    // The head/cylinder procedurals keep their geometry in world coordinates
    // (identity object transform), so their anchors need an explicit offset
    // up to the actual part: y=1.18 is the middle of the head, between the
    // two valve seats.
    AddAnnotation(document, "stroke_intake", "进气冲程：进气门开",
                  "cylinder_head", MakeVec3(0.0f, 1.18f, 0.0f), 0.12f, 1.88f,
                  6, "phase_label", "world_anchored");
    AddAnnotation(document, "stroke_compression",
                  "压缩冲程：两门关闭", "cylinder_head",
                  MakeVec3(0.0f, 1.18f, 0.0f), 2.05f, 3.95f, 6, "phase_label",
                  "world_anchored");
    AddAnnotation(document, "stroke_power",
                  "做功冲程：火花塞点火", "cylinder_head",
                  MakeVec3(0.0f, 1.18f, 0.0f), 4.02f, 5.95f, 6, "phase_label",
                  "world_anchored");
    AddAnnotation(document, "stroke_exhaust",
                  "排气冲程：排气门开", "cylinder_head",
                  MakeVec3(0.0f, 1.18f, 0.0f), 6.05f, 7.88f, 6, "phase_label",
                  "world_anchored");
    // One overview-only mechanism label. The valve summary was dropped: the
    // overview already shows the individual 进气门/排气门 callouts, and the
    // duplicate crowded the head during the intake stroke close-up.
    AddAnnotation(document, "mechanism_crank", "曲轴 720° 一个循环",
                  "crankshaft", MakeVec3(0.0f, 0.0f, 0.0f), 0.0f, 2.0f, 4,
                  "component_label", "world_anchored", "straight");
    // Component callouts keep a stable slot through every stroke. They are
    // P3: when a close-up puts no free space next to the part, they hide
    // rather than cover the mechanism, and reappear once space frees up.
    AddAnnotation(document, "component_piston", "活塞", "piston",
                  MakeVec3(0.0f, 0.0f, 0.0f), 0.20f, 7.80f, 3,
                  "component_label", "world_anchored");
    AddAnnotation(document, "component_rod", "连杆", "connecting_rod",
                  MakeVec3(0.0f, 0.0f, 0.0f), 0.20f, 7.80f, 3,
                  "component_label", "world_anchored");
    AddAnnotation(document, "component_crank", "曲轴臂", "crankshaft",
                  MakeVec3(0.0f, 0.0f, 0.0f), 0.20f, 7.80f, 2,
                  "component_label", "world_anchored");
    AddAnnotation(document, "component_valves", "气门", "cylinder_head",
                  MakeVec3(0.0f, 1.05f, 0.0f), 0.20f, 7.80f, 2,
                  "component_label", "world_anchored");
    AddAnnotation(document, "component_crankcase", "曲轴箱", "crankcase",
                  MakeVec3(0.0f, 0.0f, 0.0f), 0.20f, 7.80f, 2,
                  "component_label", "world_anchored");
    AddAnnotation(document, "component_spark", "火花塞", "spark_plug",
                  MakeVec3(0.0f, 0.16f, 0.0f), 0.20f, 7.80f, 3,
                  "component_label", "world_anchored");
    AddAnnotation(document, "component_intake", "进气门", "intake_valve",
                  MakeVec3(0.0f, 0.0f, 0.0f), 0.20f, 7.80f, 3,
                  "component_label", "world_anchored");
    AddAnnotation(document, "component_exhaust", "排气门", "exhaust_valve",
                  MakeVec3(0.0f, 0.0f, 0.0f), 0.20f, 7.80f, 2,
                  "component_label", "world_anchored");

    CameraShot shots[] = {
        MakeShot("engine_overview", ShotPreset::ThreeQuarter,
                 MakeVec3(2.15f, 1.35f, 2.55f), MakeVec3(0.0f, 0.62f, 0.0f),
                 0.0f, 2.0f),
        MakeShot("crank_detail", ShotPreset::CloseUp,
                 MakeVec3(1.45f, 0.62f, 1.95f), MakeVec3(0.0f, 0.32f, 0.0f),
                 2.0f, 4.0f),
        MakeShot("power_detail", ShotPreset::CloseUp, MakeVec3(0.95f, 1.05f, 2.2f),
                 MakeVec3(0.0f, 0.80f, 0.0f), 4.0f, 6.0f),
        MakeShot("valve_detail", ShotPreset::CloseUp, MakeVec3(0.72f, 1.55f, 1.55f),
                 MakeVec3(0.0f, 1.10f, 0.0f), 6.0f, kCycleSeconds),
    };
    // The power shot cuts on top dead centre, where the spark fires: a short
    // transition gets the camera into place before the flash is over.
    for (CameraShot& shot : shots)
    {
        if (shot.id == "power_detail")
        {
            shot.transitionSeconds = 0.18f;
        }
    }
    for (const CameraShot& shot : shots)
    {
        document.camera.shots.push_back(shot);
        TimelineEvent cut;
        cut.time = shot.start;
        cut.kind = TimelineEventKind::CameraShot;
        cut.target = shot.id;
        document.timeline.push_back(cut);
    }

    // Palette: machined steel, a brass crank, and the two gas paths in
    // distinct colours (intake cool, exhaust warm). Part materials separate by
    // value as well as hue, so the linkage reads without the labels.
    document.style.preset = "scientific_visualization";
    document.style.primaryColor = 0x9FB6C8;
    document.style.secondaryColor = 0x35485A;
    document.style.accentColor = 0xFFD27A;
    document.style.glowIntensity = 0.28f;
    document.style.surfaceOpacity = 0.34f;
    document.style.bloomStrength = 1.05f;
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
    paint("crankcase", 0x587A92);
    paint("cylinder", 0x8FA8BE);
    paint("cylinder_head", 0x9DB2C4);
    paint("crankshaft", 0xC08A32);
    paint("connecting_rod", 0x93A6BA);
    paint("piston", 0xEBC57E);
    paint("intake_valve", 0x9BE8C8);
    paint("exhaust_valve", 0xFF8A6B);
    paint("spark_plug", 0xD8E0E8);
    paint("spark_flash", 0xFFF3A8);

    // Material hierarchy: the case, bore and head are three densities of the
    // same ghosted alloy, so the moving linkage stays visible *through* real
    // surfaces instead of through a drawn cage; the crank, rod and piston are
    // solid machined parts. The two valves keep their gas-path colours as
    // glowing line bodies.
    //
    // TransparentSurface treats `opacity` as the glass alpha directly (the
    // schema exception), so these three numbers are face alphas, not line
    // weights: a light case, a denser bore, a densest deck.
    appearance("crankcase", AppearanceMode::TransparentSurface, 0.14f, 0.02f);
    appearance("cylinder", AppearanceMode::TransparentSurface, 0.24f, 0.04f);
    appearance("cylinder_head", AppearanceMode::TransparentSurface, 0.22f, 0.02f);
    appearance("crankshaft", AppearanceMode::Solid, 0.62f, 0.05f);
    appearance("connecting_rod", AppearanceMode::Solid, 0.66f, 0.02f);
    appearance("piston", AppearanceMode::Solid, 0.58f, 0.04f);
    appearance("intake_valve", AppearanceMode::WireframeGlow, 0.0f, 0.0f);
    appearance("exhaust_valve", AppearanceMode::WireframeGlow, 0.0f, 0.0f);
    appearance("spark_flash", AppearanceMode::Solid, 1.0f, 0.95f);

    Backdrop& backdrop = document.environment.backdrop;
    backdrop.enabled = true;
    backdrop.mode = "grid";
    backdrop.topColor = 0x05070A;
    // A warm floor under the block says "engine bay"; 0x1A0A05 plus haze 0.10
    // turned it into a lit stage that out-read the cylinder wall, so the
    // floor is a near-black warm grey.
    backdrop.bottomColor = 0x100705;
    backdrop.glowColor = 0xFF5A1F;
    backdrop.glowX = 0.50f;
    backdrop.glowY = 0.55f;
    backdrop.glowSize = 0.34f;
    backdrop.glowStrength = 0.04f;
    backdrop.stars = 0.05f;
    backdrop.nebula = 0.04f;
    backdrop.vignette = 0.55f;
    backdrop.grid = 0.12f;
    backdrop.haze = 0.06f;
    backdrop.parallax = 0.06f;

    Effect spark;
    spark.id = "ignition_spark";
    spark.type = EffectType::Particles;
    spark.parent = "spark_plug";
    spark.start = 3.90f;
    spark.end = 4.36f;
    spark.particles.kind = "spark_particles";
    spark.particles.shape = EmitterShape::Point;
    spark.particles.center = MakeVec3(0.0f, -0.30f, 0.0f);
    spark.particles.count = 48;
    spark.particles.lifetime = 0.24f;
    spark.particles.speed = 0.9f;
    spark.particles.spread = 0.9f;
    spark.particles.direction = MakeVec3(0.0f, -1.0f, 0.0f);
    spark.particles.gravity = MakeVec3(0.0f, -2.0f, 0.0f);
    spark.particles.sizeStart = 7.0f;
    spark.particles.sizeEnd = 1.0f;
    spark.particles.colorStart = 0xFFF3A8;
    spark.particles.colorEnd = 0xFF6A1F;
    spark.particles.alpha = 0.9f;
    spark.particles.cell = 1;
    spark.particles.seed = 7;
    document.effects.push_back(spark);

    Effect intake;
    intake.id = "intake_mist";
    intake.type = EffectType::Particles;
    intake.parent = "intake_valve";
    intake.start = 0.12f;
    intake.end = 1.90f;
    intake.particles.kind = "flow_particles";
    intake.particles.shape = EmitterShape::Point;
    intake.particles.center = MakeVec3(0.0f, -0.18f, 0.0f);
    intake.particles.count = 40;
    intake.particles.lifetime = 0.9f;
    intake.particles.speed = 0.55f;
    intake.particles.spread = 0.30f;
    intake.particles.direction = MakeVec3(0.0f, -1.0f, 0.0f);
    intake.particles.sizeStart = 7.0f;
    intake.particles.sizeEnd = 1.0f;
    intake.particles.colorStart = 0x9BE8FF;
    intake.particles.colorEnd = 0x2A7AC0;
    intake.particles.alpha = 0.45f;
    intake.particles.cell = 2;
    intake.particles.seed = 13;
    document.effects.push_back(intake);

    Effect exhaust;
    exhaust.id = "exhaust_puff";
    exhaust.type = EffectType::Particles;
    exhaust.parent = "exhaust_valve";
    exhaust.start = 6.02f;
    exhaust.end = 7.90f;
    exhaust.particles.kind = "exhaust_particles";
    exhaust.particles.shape = EmitterShape::Point;
    exhaust.particles.center = MakeVec3(0.06f, -0.12f, 0.0f);
    exhaust.particles.count = 50;
    exhaust.particles.lifetime = 1.0f;
    exhaust.particles.speed = 1.1f;
    exhaust.particles.spread = 0.35f;
    exhaust.particles.direction = MakeVec3(0.7f, 1.0f, 0.0f);
    exhaust.particles.sizeStart = 9.0f;
    exhaust.particles.sizeEnd = 2.0f;
    exhaust.particles.colorStart = 0xFF9A6B;
    exhaust.particles.colorEnd = 0x4A2A20;
    exhaust.particles.alpha = 0.42f;
    exhaust.particles.cell = 2;
    exhaust.particles.seed = 23;
    document.effects.push_back(exhaust);

    // --- semantic line system ------------------------------------------------
    // The four strokes are carried by flow lines in the two gas-path colours,
    // each active only during its own stroke, plus the piston's travel and the
    // combustion pressure vector.

    Effect intakeFlow;
    intakeFlow.id = "intake_flow";
    intakeFlow.type = EffectType::Lines;
    intakeFlow.parent = "engine";
    intakeFlow.start = 0.12f;
    intakeFlow.end = 1.90f;
    intakeFlow.lines.style = "flow_line";
    intakeFlow.lines.color = 0x7FD8FF;
    intakeFlow.lines.width = 2.0f;
    intakeFlow.lines.glow = 0.60f;
    intakeFlow.lines.alpha = 0.60f;
    intakeFlow.lines.flowSpeed = 2.4f;
    intakeFlow.lines.flowPeriod = 2.0f;
    intakeFlow.lines.points = {MakeVec3(-0.10f, 1.42f, 0.0f),
                               MakeVec3(-0.10f, 1.02f, 0.0f),
                               MakeVec3(-0.10f, 0.52f, 0.0f)};
    document.effects.push_back(intakeFlow);

    Effect exhaustFlow;
    exhaustFlow.id = "exhaust_flow";
    exhaustFlow.type = EffectType::Lines;
    exhaustFlow.parent = "engine";
    exhaustFlow.start = 6.02f;
    exhaustFlow.end = 7.90f;
    exhaustFlow.lines.style = "flow_line";
    exhaustFlow.lines.color = 0xFF9A6B;
    exhaustFlow.lines.width = 2.2f;
    exhaustFlow.lines.glow = 0.65f;
    exhaustFlow.lines.alpha = 0.60f;
    exhaustFlow.lines.flowSpeed = 2.0f;
    exhaustFlow.lines.flowPeriod = 2.2f;
    exhaustFlow.lines.points = {MakeVec3(0.10f, 0.52f, 0.0f),
                                MakeVec3(0.10f, 1.02f, 0.0f),
                                MakeVec3(0.34f, 1.36f, 0.0f)};
    document.effects.push_back(exhaustFlow);

    // Piston travel: the dashed path runs from bottom dead centre to top dead
    // centre beside the bore, so the reciprocating motion is legible even when
    // the camera is on the crank.
    Effect pistonTravel;
    pistonTravel.id = "piston_travel";
    pistonTravel.type = EffectType::Lines;
    pistonTravel.parent = "engine";
    pistonTravel.start = 0.0f;
    pistonTravel.end = kCycleSeconds;
    pistonTravel.lines.style = "motion_path";
    pistonTravel.lines.color = 0xFFD27A;
    pistonTravel.lines.width = 1.5f;
    pistonTravel.lines.glow = 0.40f;
    pistonTravel.lines.alpha = 0.50f;
    pistonTravel.lines.dash = 0.05f;
    pistonTravel.lines.arrow = true;
    pistonTravel.lines.points = {
        MakeVec3(0.30f, PistonPinHeight(180.0f), 0.0f),
        MakeVec3(0.30f, 0.5f * (PistonPinHeight(180.0f)
                                + PistonPinHeight(0.0f)),
                 0.0f),
        MakeVec3(0.30f, PistonPinHeight(0.0f), 0.0f)};
    document.effects.push_back(pistonTravel);

    // Combustion pressure pushes the piston down only during the power stroke,
    // so the vector is windowed exactly to the spark window.
    Effect combustionForce;
    combustionForce.id = "combustion_force";
    combustionForce.type = EffectType::Lines;
    combustionForce.parent = "spark_plug";
    combustionForce.start = 4.02f;
    combustionForce.end = 5.95f;
    combustionForce.lines.style = "force_vector";
    combustionForce.lines.color = 0xFFC06A;
    combustionForce.lines.width = 2.6f;
    combustionForce.lines.glow = 0.75f;
    combustionForce.lines.alpha = 0.85f;
    combustionForce.lines.arrow = true;
    combustionForce.lines.points = {MakeVec3(0.0f, -0.30f, 0.0f),
                                    MakeVec3(0.0f, -0.92f, 0.0f)};
    document.effects.push_back(combustionForce);

    return document;
}

bool Contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

} // namespace

namespace internal
{

void RegisterEngineBuilders(GeometryRegistry& registry)
{
    registry.RegisterProcedural("engine.crankcase", BuildCrankcase);
    registry.RegisterProcedural("engine.cylinder", BuildCylinder);
    registry.RegisterProcedural("engine.head", BuildHead);
    registry.RegisterProcedural("engine.crankshaft", BuildCrankshaft);
    registry.RegisterProcedural("engine.rod", BuildRod);
    registry.RegisterProcedural("engine.piston", BuildPiston);
    registry.RegisterProcedural("engine.valve", BuildValve);
    registry.RegisterProcedural("engine.spark_plug", BuildSparkPlug);
}

std::string BuildEngineFourStrokeJson()
{
    return SerializeDocument(BuildEngineFourStrokeDocument());
}

bool MatchesEngineIntent(const std::string& commandLower)
{
    return Contains(commandLower, "发动机") || Contains(commandLower, "四冲程")
        || Contains(commandLower, "内燃机") || Contains(commandLower, "引擎")
        || Contains(commandLower, "engine") || Contains(commandLower, "piston")
        || Contains(commandLower, "crankshaft") || Contains(commandLower, "four-stroke")
        || Contains(commandLower, "four stroke")
        || Contains(commandLower, "4-stroke")
        || Contains(commandLower, "combustion");
}

} // namespace internal

} // namespace klina::khse
