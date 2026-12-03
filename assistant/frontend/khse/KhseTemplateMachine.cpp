// Mechanical assembly template (spur gear train).
//
// Three spur gears on a back plate, meshed at their pitch circles:
//
//   A (24 teeth) at x = -0.95, B (16 teeth) at x = 0.05, C (8 teeth) at 0.65,
//   all at y = 0.75, axes along +Z.  Distances equal the pitch-radius sums
//   (1.00 m and 0.60 m), so the gears touch where real gears would.
//
// Tooth counts fix the speed ratios: A:B = 3:2, B:C = 2:1, A:C = 6:1.
// Over the 8 s loop A turns +2 revolutions, B -3, C +6 (external gears
// alternate direction), so the cycle closes exactly. The gear geometry is
// procedural: a real tooth profile (root/tip radii, flanks and gaps) extruded
// through the thickness, with hub and keyway edges.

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

constexpr float kMachineDuration = 8.0f;
constexpr int kGearSamples = 61;
constexpr float kGearY = 0.75f;

struct GearSpec
{
    const char* id;
    const char* label;
    float pitchRadius;
    int teeth;
    float thickness;
    float centerX;
    int revolutions; // signed
    float phaseDeg;
};

const GearSpec kGears[] = {
    {"gear_a", "主动轮 · 24 齿", 0.60f, 24, 0.14f, -0.95f, 2, 0.0f},
    {"gear_b", "中间轮 · 16 齿", 0.40f, 16, 0.12f, 0.05f, -3, 11.25f},
    {"gear_c", "从动轮 · 8 齿", 0.20f, 8, 0.10f, 0.65f, 6, 22.5f},
};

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
                      const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Mesh, parent, role);
    object.geometry.procedural = builder;
    object.geometry.params = std::move(params);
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

Vec3 Polar(float radius, float angle)
{
    return Vec3{radius * std::cos(angle), radius * std::sin(angle), 0.0f};
}

// A spur gear lying in the local XY plane, axis +Z. The profile alternates
// between root and tip radius: two tip points per tooth (flank width 20 % of
// the pitch) and three root points approximating the gap arc.
bool BuildGear(const std::vector<std::pair<std::string, double>>& params,
               MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"radius", 0.5}, {"teeth", 16.0}, {"thickness", 0.12}},
                    values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    const float teethValue = static_cast<float>(values[1]);
    const float halfThickness = static_cast<float>(values[2]) * 0.5f;
    const int teeth = static_cast<int>(values[1]);
    if (!(radius > 0.0f) || radius > 100.0f || !(halfThickness > 0.0f)
        || halfThickness > 10.0f
        || teeth < 6 || teeth > 120
        || std::fabs(static_cast<float>(teeth) - teethValue) > 1.0e-4f)
    {
        error = "invalid gear dimensions (radius, integer teeth, thickness)";
        return false;
    }

    const float tipRadius = radius * 1.08f;
    const float rootRadius = radius * 0.90f;
    const float pitchAngle = 2.0f * kPi / static_cast<float>(teeth);

    // Five profile samples per tooth at (fraction of pitch, radius).
    const float kFractions[5] = {0.0f, 0.10f, 0.30f, 0.40f, 0.72f};
    const bool kAtTip[5] = {false, true, true, false, false};

    const uint32_t frontStart = static_cast<uint32_t>(out.vertices.size());
    uint32_t profileCount = 0;
    for (int tooth = 0; tooth < teeth; ++tooth)
    {
        const float base = pitchAngle * static_cast<float>(tooth);
        for (int sample = 0; sample < 5; ++sample)
        {
            const Vec3 point =
                Polar(kAtTip[sample] ? tipRadius : rootRadius,
                      base + pitchAngle * kFractions[sample]);
            out.vertices.push_back(
                Vec3{point.x, point.y, halfThickness});
            ++profileCount;
        }
    }
    const uint32_t backStart = static_cast<uint32_t>(out.vertices.size());
    for (uint32_t i = 0; i < profileCount; ++i)
    {
        const Vec3 front = out.vertices[frontStart + i];
        out.vertices.push_back(Vec3{front.x, front.y, -halfThickness});
    }

    // Side wall between the two extruded profiles.
    for (uint32_t i = 0; i < profileCount; ++i)
    {
        const uint32_t j = (i + 1) % profileCount;
        AddQuad(out, frontStart + i, frontStart + j, backStart + j,
                backStart + i);
    }

    // End caps as triangle fans from the centre.
    const uint32_t frontCenter =
        AddVertex(out, 0.0f, 0.0f, halfThickness);
    const uint32_t backCenter = AddVertex(out, 0.0f, 0.0f, -halfThickness);
    for (uint32_t i = 0; i < profileCount; ++i)
    {
        const uint32_t j = (i + 1) % profileCount;
        AddTriangle(out, frontCenter, frontStart + i, frontStart + j);
        AddTriangle(out, backCenter, backStart + j, backStart + i);
    }

    // Edges: both profile rings, every fourth radial connector, hub rings
    // and four hub spokes.
    for (uint32_t i = 0; i < profileCount; ++i)
    {
        const uint32_t j = (i + 1) % profileCount;
        AddEdge(out, frontStart + i, frontStart + j);
        AddEdge(out, backStart + i, backStart + j);
        if ((i % 4) == 0)
        {
            AddEdge(out, frontStart + i, backStart + i);
        }
    }
    const float hubRadius = radius * 0.24f;
    std::vector<Vec3> hubFront;
    std::vector<Vec3> hubBack;
    for (uint32_t i = 0; i < 24; ++i)
    {
        const Vec3 point = Polar(hubRadius,
                                 2.0f * kPi * static_cast<float>(i) / 24.0f);
        hubFront.push_back(Vec3{point.x, point.y, halfThickness * 1.15f});
        hubBack.push_back(Vec3{point.x, point.y, -halfThickness * 1.15f});
    }
    const uint32_t hubFrontStart = AppendRing(out, hubFront);
    const uint32_t hubBackStart = AppendRing(out, hubBack);
    AddRingEdges(out, hubFrontStart, 24);
    AddRingEdges(out, hubBackStart, 24);
    for (uint32_t i = 0; i < 24; i += 6)
    {
        AddEdge(out, hubFrontStart + i, hubBackStart + i);
    }
    NormalizeEdges(out);
    return true;
}

void AddGearTrack(Document& document, const GearSpec& gear,
                  const std::string& jointId)
{
    Animation animation;
    animation.id = std::string(gear.id) + "_rotation";
    animation.target = jointId;
    animation.property = Property::JointAngleDeg;
    animation.start = 0.0f;
    animation.end = kMachineDuration;
    animation.interpolation = Interpolation::Linear;
    for (int i = 0; i < kGearSamples; ++i)
    {
        const float t = kMachineDuration * static_cast<float>(i)
            / static_cast<float>(kGearSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Number;
        value.number = static_cast<double>(
            gear.phaseDeg
            + 360.0f * static_cast<float>(gear.revolutions) * t
                / kMachineDuration);
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

void AddAnnotation(Document& document, const std::string& id,
                   const std::string& text, const std::string& anchor,
                   Vec3 offset, float start, float end, int priority)
{
    Annotation annotation;
    annotation.id = id;
    annotation.text = text;
    annotation.anchor.object = anchor;
    annotation.anchor.offset = offset;
    annotation.size = 15.0f;
    annotation.maxWidth = 170.0f;
    annotation.priority = priority;
    annotation.start = start;
    annotation.end = end;
    document.annotations.push_back(std::move(annotation));
}

CameraShot MakeShot(const std::string& id, ShotPreset preset, Vec3 position,
                    Vec3 target, float start, float end, float transition)
{
    CameraShot shot;
    shot.id = id;
    shot.preset = preset;
    shot.position = position;
    shot.target = target;
    shot.up = Vec3{0.0f, 1.0f, 0.0f};
    shot.start = start;
    shot.end = end;
    shot.transitionSeconds = transition;
    shot.transitionEasing = Easing::EaseInOut;
    return shot;
}

Document BuildGearTrainDocument()
{
    Document document;
    document.scene.id = "gear_train";
    document.scene.title = "齿轮传动";
    document.scene.domain = "mechanics.gear_train";
    document.scene.duration = kMachineDuration;
    document.scene.loop = true;

    document.environment.background = "black";
    document.style.lineWidth = 1.2f;
    document.style.glowIntensity = 0.22f;
    document.camera.fovDegrees = 45.0f;
    document.camera.nearPlane = 0.02f;
    document.camera.farPlane = 60.0f;

    AddObject(document, "machine", ObjectType::Group, "", "machine");

    Transform plateTransform;
    plateTransform.translation = Vec3{-0.35f, kGearY, -0.62f};
    AddPrimitive(document, "back_plate", "machine", PrimitiveKind::Box,
                 {{"width", 2.9}, {"height", 1.85}, {"depth", 0.06}},
                 plateTransform, "base_plate");

    for (const GearSpec& gear : kGears)
    {
        const std::string jointId = std::string(gear.id) + "_joint";
        Object& joint =
            AddObject(document, jointId, ObjectType::Joint, "machine",
                      "gear_joint");
        joint.joint.type = JointType::Revolute;
        joint.joint.axis = Vec3{0.0f, 0.0f, 1.0f};
        joint.transform.translation =
            Vec3{gear.centerX, kGearY, 0.0f};

        // A static mount at the shaft centre: labels attach here so they do
        // not orbit with the gear, while the leader still points at the shaft.
        Object& mount =
            AddObject(document, std::string(gear.id) + "_mount", ObjectType::Group,
                      "machine", "gear_mount");
        mount.transform.translation = Vec3{gear.centerX, kGearY, 0.0f};

        AddProcedural(document, gear.id, jointId, "machine.gear",
                      {{"radius", static_cast<double>(gear.pitchRadius)},
                       {"teeth", static_cast<double>(gear.teeth)},
                       {"thickness", static_cast<double>(gear.thickness)}},
                      "gear");

        // The shaft turns with its gear; a cylinder is symmetric about its
        // axis, so only its silhouette matters, but it belongs to the joint.
        Transform shaftTransform;
        shaftTransform.rotationEulerDeg = Vec3{90.0f, 0.0f, 0.0f};
        AddPrimitive(document, std::string(gear.id) + "_shaft", jointId,
                     PrimitiveKind::Cylinder,
                     {{"radius", 0.045}, {"height", 0.9}, {"segments", 16.0}},
                     shaftTransform, "shaft");

        AddGearTrack(document, gear, jointId);
    }

    // Labels attach to static mounts, so they do not orbit with their gears.
    // They live in the overview and the side shot; the mesh close-up is about
    // tooth geometry and would have nowhere to put a caption.
    for (int pass = 0; pass < 2; ++pass)
    {
        const char* suffix = pass == 0 ? "" : "_side";
        const float start = pass == 0 ? 0.2f : 5.5f;
        const float end = pass == 0 ? 2.5f : 7.8f;
        for (const GearSpec& gear : kGears)
        {
            AddAnnotation(document, std::string("label_") + gear.id + suffix,
                          gear.label,
                          std::string(gear.id) + "_mount",
                          Vec3{0.0f, gear.pitchRadius * 1.08f + 0.30f, 0.0f},
                          start, end, 4);
        }
        AddAnnotation(document, std::string("label_ratio") + suffix,
                      "传动比 2 : 3 : 6", "machine",
                      Vec3{-0.35f, kGearY + 1.30f, 0.0f}, start, end, 3);
    }

    document.camera.shots.push_back(
        MakeShot("gears_overview", ShotPreset::ThreeQuarter,
                 Vec3{2.7f, 2.15f, 3.5f}, Vec3{-0.1f, kGearY, 0.0f}, 0.0f,
                 2.6f, 0.5f));
    document.camera.shots.push_back(
        MakeShot("mesh_detail", ShotPreset::CloseUp, Vec3{0.7f, 1.35f, 2.6f},
                 Vec3{0.05f, kGearY, 0.0f}, 2.6f, 5.3f, 0.4f));
    // Not a pure edge-on side: 30 degrees of yaw keeps all three gears
    // distinguishable while showing the shafts and the plate behind them.
    document.camera.shots.push_back(
        MakeShot("train_side", ShotPreset::SideFollow, Vec3{3.0f, 1.6f, 2.0f},
                 Vec3{-0.2f, kGearY, 0.0f}, 5.3f, kMachineDuration, 0.5f));
    for (const CameraShot& shot : document.camera.shots)
    {
        TimelineEvent cut;
        cut.time = shot.start;
        cut.kind = TimelineEventKind::CameraShot;
        cut.target = shot.id;
        document.timeline.push_back(cut);
    }

    // Palette: brass driving gear, teal idler, coral output gear.
    document.style.primaryColor = 0x9FB6C8;
    document.style.secondaryColor = 0x24403E;
    document.style.accentColor = 0xFFE0A8;
    document.style.glowIntensity = 0.28f;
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
    paint("back_plate", 0x1E3A3A);
    paint("gear_a", 0xFFC24D);
    paint("gear_b", 0x5FE0C0);
    paint("gear_c", 0xFF7A6B);
    for (const GearSpec& gear : kGears)
    {
        paint((std::string(gear.id) + "_shaft").c_str(), 0x9FB6C8);
    }

    Backdrop& backdrop = document.environment.backdrop;
    backdrop.enabled = true;
    backdrop.mode = "gradient";
    backdrop.topColor = 0x03080A;
    backdrop.bottomColor = 0x071410;
    backdrop.glowColor = 0x2FD6A8;
    backdrop.glowX = 0.50f;
    backdrop.glowY = 0.58f;
    backdrop.glowSize = 0.40f;
    backdrop.glowStrength = 0.055f;
    backdrop.stars = 0.10f;
    backdrop.nebula = 0.06f;
    backdrop.vignette = 0.50f;

    Effect mist;
    mist.id = "oil_mist";
    mist.type = EffectType::Particles;
    mist.parent = "machine";
    mist.start = 0.0f;
    mist.end = kMachineDuration;
    mist.particles.shape = EmitterShape::Box;
    mist.particles.center = Vec3{-0.35f, 0.95f, 0.25f};
    mist.particles.size = Vec3{1.4f, 0.5f, 0.3f};
    mist.particles.count = 36;
    mist.particles.lifetime = 2.4f;
    mist.particles.speed = 0.12f;
    mist.particles.spread = 0.6f;
    mist.particles.direction = Vec3{0.0f, 1.0f, 0.0f};
    mist.particles.sizeStart = 5.0f;
    mist.particles.sizeEnd = 1.0f;
    mist.particles.colorStart = 0x2FD6A8;
    mist.particles.colorEnd = 0x0E4A40;
    mist.particles.alpha = 0.22f;
    mist.particles.cell = 2;
    mist.particles.seed = 41;
    document.effects.push_back(mist);

    // Rotation halo around the driving gear. The travelling highlight makes
    // the direction of power flow readable even when the gear teeth are too
    // fine to resolve at overview scale.
    Effect halo;
    halo.id = "drive_halo";
    halo.type = EffectType::Lines;
    halo.parent = "machine";
    halo.start = 0.0f;
    halo.end = kMachineDuration;
    halo.lines.color = 0xFFC24D;
    halo.lines.width = 2.0f;
    halo.lines.glow = 0.8f;
    halo.lines.closed = true;
    halo.lines.flowSpeed = 1.6f;
    halo.lines.flowPeriod = 0.8f;
    const float haloRadius = 0.60f * 1.08f + 0.10f;
    for (int i = 0; i < 32; ++i)
    {
        const float angle = 2.0f * kPi * static_cast<float>(i) / 32.0f;
        halo.lines.points.push_back(
            Vec3{-0.95f + haloRadius * std::cos(angle),
                 kGearY + haloRadius * std::sin(angle), 0.16f});
    }
    document.effects.push_back(halo);

    return document;
}

bool Contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

} // namespace

namespace internal
{

void RegisterMachineBuilders(GeometryRegistry& registry)
{
    registry.RegisterProcedural("machine.gear", BuildGear);
}

std::string BuildGearTrainJson()
{
    return SerializeDocument(BuildGearTrainDocument());
}

bool MatchesMachineIntent(const std::string& commandLower)
{
    return Contains(commandLower, "齿轮") || Contains(commandLower, "传动")
        || Contains(commandLower, "减速器") || Contains(commandLower, "变速箱")
        || Contains(commandLower, "机械装配") || Contains(commandLower, "gear")
        || Contains(commandLower, "gearbox") || Contains(commandLower, "gear train");
}

} // namespace internal

} // namespace klina::khse
