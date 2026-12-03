// Atom structure template.
//
// A real three-dimensional model, not the old ambient "science" backdrop:
//   * a nucleus built from twelve nucleons in three staggered rings,
//   * three electron shells, each an edge-only ring in its own tilted frame,
//   * five electrons riding revolute joints about the ring normals.
//
// The shell frames are ordinary groups with Euler rotations; the joint axis is
// the frame's local +Y, which is exactly the ring normal, so the electrons stay
// on their rings no matter how the frame is tilted. Every shell makes a whole
// number of revolutions in the 12 s loop (3 / 2 / 1), so the cycle closes.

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

constexpr float kAtomDuration = 12.0f;
constexpr int kElectronSamples = 49;

struct ShellSpec
{
    const char* id;
    float radius;
    int revolutions;
    Vec3 tiltEulerDeg;
    int electronCount;
    float electronPhaseDeg;
};

const ShellSpec kShells[] = {
    {"shell_k", 1.05f, 3, Vec3{20.0f, 0.0f, 15.0f}, 2, 0.0f},
    {"shell_l", 1.65f, 2, Vec3{-25.0f, 30.0f, 0.0f}, 2, 90.0f},
    {"shell_m", 2.25f, 1, Vec3{65.0f, -15.0f, 10.0f}, 1, 0.0f},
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

Object& AddGroup(Document& document, const std::string& id,
                 const std::string& parent, Transform transform,
                 const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Group, parent, role);
    object.transform = transform;
    return object;
}

Object& AddRevoluteY(Document& document, const std::string& id,
                     const std::string& parent, const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Joint, parent, role);
    object.joint.type = JointType::Revolute;
    object.joint.axis = Vec3{0.0f, 1.0f, 0.0f};
    return object;
}

bool BuildNucleus(const std::vector<std::pair<std::string, double>>& params,
                  MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params,
                    {{"nucleon_radius", 0.11}, {"ring_radius", 0.18}},
                    values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    const float ringRadius = static_cast<float>(values[1]);
    // Three staggered rings of four nucleons: a compact, roughly spherical
    // cluster without needing packing math.
    const float heights[3] = {-ringRadius, 0.0f, ringRadius};
    const float phase[3] = {0.0f, kPi * 0.25f, 0.0f};
    for (int ring = 0; ring < 3; ++ring)
    {
        for (int i = 0; i < 4; ++i)
        {
            const float a = phase[ring] + 2.0f * kPi * static_cast<float>(i)
                / 4.0f;
            AddUvSphere(out,
                        Vec3{ringRadius * std::cos(a), heights[ring],
                             ringRadius * std::sin(a)},
                        radius, 12, 6, 2, 4);
        }
    }
    // Nuclear envelope traces: two edge-only circles around the cluster.
    AddCircleEdgesXZ(out, Vec3{0.0f, 0.0f, 0.0f}, ringRadius + radius * 1.7f,
                     48);
    std::vector<Vec3> vertical;
    for (uint32_t i = 0; i < 48; ++i)
    {
        const float a = 2.0f * kPi * static_cast<float>(i) / 48.0f;
        vertical.push_back(Vec3{0.0f,
                                (ringRadius + radius * 1.7f) * std::cos(a),
                                (ringRadius + radius * 1.7f) * std::sin(a)});
    }
    const uint32_t verticalRing = AppendRing(out, vertical);
    AddRingEdges(out, verticalRing, 48);
    NormalizeEdges(out);
    return true;
}

bool BuildShellRing(const std::vector<std::pair<std::string, double>>& params,
                    MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"radius", 1.0}}, values, error)
        || !Positive(values, error))
    {
        return false;
    }
    AddCircleEdgesXZ(out, Vec3{0.0f, 0.0f, 0.0f},
                     static_cast<float>(values[0]), 96);
    NormalizeEdges(out);
    return true;
}

void AddSpinTrack(Document& document, const std::string& id,
                  const std::string& target, int revolutions)
{
    Animation animation;
    animation.id = id;
    animation.target = target;
    animation.property = Property::JointAngleDeg;
    animation.start = 0.0f;
    animation.end = kAtomDuration;
    animation.interpolation = Interpolation::Linear;
    for (int i = 0; i < kElectronSamples; ++i)
    {
        const float t = kAtomDuration * static_cast<float>(i)
            / static_cast<float>(kElectronSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Number;
        value.number =
            static_cast<double>(360.0f * static_cast<float>(revolutions) * t
                                / kAtomDuration);
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

void AddAnnotation(Document& document, const std::string& id,
                   const std::string& text, const std::string& anchor,
                   Vec3 offset, Vec3 pointOffset, bool hasPoint, float start,
                   float end, int priority)
{
    Annotation annotation;
    annotation.id = id;
    annotation.text = text;
    annotation.anchor.object = anchor;
    annotation.anchor.offset = offset;
    annotation.anchor.point = pointOffset;
    annotation.anchor.hasPoint = hasPoint;
    annotation.size = 14.0f;
    annotation.maxWidth = 150.0f;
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

Document BuildAtomDocument()
{
    Document document;
    document.scene.id = "atom_structure";
    document.scene.title = "原子结构";
    document.scene.domain = "physics.atom_structure";
    document.scene.duration = kAtomDuration;
    document.scene.loop = true;

    document.environment.background = "black";
    // The shells are the only structure in this scene and they are one pixel
    // wide at 1280: 1.2 read as grey hairlines once the ground stopped being
    // pure black, so they carry their colour at 1.45 instead.
    document.style.lineWidth = 1.45f;
    document.style.glowIntensity = 0.22f;
    document.camera.fovDegrees = 45.0f;
    document.camera.nearPlane = 0.02f;
    document.camera.farPlane = 60.0f;

    AddObject(document, "atom", ObjectType::Group, "", "atom");

    AddProcedural(document, "nucleus", "atom", "atom.nucleus",
                  {{"nucleon_radius", 0.11}, {"ring_radius", 0.18}}, "nucleus");

    int electronIndex = 0;
    for (const ShellSpec& shell : kShells)
    {
        Transform frameTransform;
        frameTransform.rotationEulerDeg = shell.tiltEulerDeg;
        const std::string frameId = std::string(shell.id) + "_frame";
        AddGroup(document, frameId, "atom", frameTransform, "shell_frame");

        Transform ringTransform;
        (void)ringTransform;
        AddProcedural(document, shell.id, frameId, "atom.shell",
                      {{"radius", static_cast<double>(shell.radius)}},
                      "shell");

        const std::string jointId = std::string(shell.id) + "_electrons";
        AddRevoluteY(document, jointId, frameId, "electron_joint");

        for (int i = 0; i < shell.electronCount; ++i)
        {
            const float a = kDegToRad
                * (shell.electronPhaseDeg
                   + 360.0f * static_cast<float>(i)
                       / static_cast<float>(shell.electronCount));
            Transform electronTransform;
            electronTransform.translation =
                Vec3{shell.radius * std::cos(a), 0.0f,
                     shell.radius * std::sin(a)};
            AddPrimitive(document, "electron_" + std::to_string(electronIndex),
                         jointId, PrimitiveKind::Sphere,
                         {{"radius", 0.07}, {"segments", 12.0},
                          {"rings", 6.0}},
                         electronTransform, "electron");
            ++electronIndex;
        }
        AddSpinTrack(document, std::string(shell.id) + "_spin", jointId,
                     shell.revolutions);
    }

    // Shell labels sit on a point of their own ring (local angle 0): the
    // leader then ends on the ring being named instead of in empty space
    // along the ring normal.
    AddAnnotation(document, "label_nucleus", "原子核 12 核子", "atom",
                  Vec3{0.0f, 0.95f, 0.0f}, Vec3{}, false, 0.2f, 11.8f, 3);
    AddAnnotation(document, "label_shell_k", "K 层 2 电子", "shell_k",
                  Vec3{1.02f, 0.0f, 0.0f}, Vec3{}, false, 0.2f, 11.8f, 4);
    AddAnnotation(document, "label_shell_l", "L 层 2 电子", "shell_l",
                  Vec3{1.62f, 0.0f, 0.0f}, Vec3{}, false, 0.2f, 11.8f, 4);
    AddAnnotation(document, "label_shell_m", "M 层 1 电子", "shell_m",
                  Vec3{2.22f, 0.0f, 0.0f}, Vec3{}, false, 0.2f, 11.8f, 4);

    // Far enough out that the 2.25 m M shell stays inside the frame in both
    // the overview and the oblique shot.
    document.camera.shots.push_back(
        MakeShot("atom_overview", ShotPreset::ThreeQuarter,
                 Vec3{4.2f, 3.2f, 5.4f}, Vec3{0.0f, 0.0f, 0.0f}, 0.0f, 4.0f,
                 0.6f));
    document.camera.shots.push_back(
        MakeShot("nucleus_detail", ShotPreset::CloseUp, Vec3{0.95f, 0.8f, 1.6f},
                 Vec3{0.0f, 0.0f, 0.0f}, 4.0f, 8.0f, 0.5f));
    document.camera.shots.push_back(
        MakeShot("shell_oblique", ShotPreset::ThreeQuarter,
                 Vec3{3.1f, 3.7f, 3.5f}, Vec3{0.0f, 0.0f, 0.0f}, 8.0f,
                 kAtomDuration, 0.6f));
    for (const CameraShot& shot : document.camera.shots)
    {
        TimelineEvent cut;
        cut.time = shot.start;
        cut.kind = TimelineEventKind::CameraShot;
        cut.target = shot.id;
        document.timeline.push_back(cut);
    }

    // Palette: a warm nucleus against violet shells and mint electrons.
    document.style.primaryColor = 0x8FA0FF;
    document.style.secondaryColor = 0x3A2E6A;
    document.style.accentColor = 0xC9B8FF;
    document.style.glowIntensity = 0.34f;
    const auto paint = [&document](const std::string& id, unsigned int color)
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
    paint("nucleus", 0xFF8A5C);
    paint("shell_k_frame", 0x5A74C4);
    paint("shell_l_frame", 0x6A5CC4);
    paint("shell_m_frame", 0x46889A);
    paint("shell_k", 0x7FA6FF);
    paint("shell_l", 0xBFA6FF);
    paint("shell_m", 0x8FFFE0);
    for (int i = 0; i < electronIndex; ++i)
    {
        paint("electron_" + std::to_string(i), 0x9CFFE0);
    }

    Backdrop& backdrop = document.environment.backdrop;
    backdrop.enabled = true;
    backdrop.mode = "nebula";
    backdrop.topColor = 0x03020A;
    backdrop.bottomColor = 0x080510;
    backdrop.glowColor = 0x7A5CFF;
    backdrop.glowX = 0.50f;
    backdrop.glowY = 0.50f;
    backdrop.glowSize = 0.46f;
    // A violet floor is enough to say "this is not the void"; at 0.06/0.12 it
    // lifted the centre of the frame and the shell hairlines lost half their
    // contrast against it.
    backdrop.glowStrength = 0.03f;
    backdrop.stars = 0.14f;
    backdrop.nebula = 0.05f;
    backdrop.vignette = 0.56f;

    Effect aura;
    aura.id = "nucleus_aura";
    aura.type = EffectType::Particles;
    aura.parent = "nucleus";
    aura.start = 0.0f;
    aura.end = kAtomDuration;
    aura.particles.shape = EmitterShape::Sphere;
    aura.particles.radius = 0.50f;
    aura.particles.count = 70;
    aura.particles.lifetime = 1.8f;
    aura.particles.speed = 0.08f;
    aura.particles.spread = 0.9f;
    aura.particles.sizeStart = 7.0f;
    aura.particles.sizeEnd = 1.5f;
    aura.particles.colorStart = 0xFF9A6B;
    aura.particles.colorEnd = 0x7A3AFF;
    aura.particles.alpha = 0.42f;
    aura.particles.cell = 2;
    aura.particles.seed = 5;
    document.effects.push_back(aura);

    for (int i = 0; i < electronIndex; ++i)
    {
        Effect trail;
        trail.id = "electron_trail_" + std::to_string(i);
        trail.type = EffectType::Particles;
        trail.parent = "electron_" + std::to_string(i);
        trail.start = 0.0f;
        trail.end = kAtomDuration;
        trail.particles.shape = EmitterShape::Sphere;
        trail.particles.radius = 0.06f;
        trail.particles.count = 12;
        trail.particles.lifetime = 0.55f;
        trail.particles.speed = 0.15f;
        trail.particles.spread = 0.85f;
        trail.particles.sizeStart = 4.5f;
        trail.particles.sizeEnd = 1.0f;
        trail.particles.colorStart = 0xB8FFF0;
        trail.particles.colorEnd = 0x2A8AC0;
        trail.particles.alpha = 0.45f;
        trail.particles.cell = 2;
        trail.particles.seed = 101 + i;
        document.effects.push_back(trail);
    }

    return document;
}

bool Contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

} // namespace

namespace internal
{

void RegisterAtomBuilders(GeometryRegistry& registry)
{
    registry.RegisterProcedural("atom.nucleus", BuildNucleus);
    registry.RegisterProcedural("atom.shell", BuildShellRing);
}

std::string BuildAtomStructureJson()
{
    return SerializeDocument(BuildAtomDocument());
}

bool MatchesAtomIntent(const std::string& commandLower)
{
    return Contains(commandLower, "原子") || Contains(commandLower, "电子")
        || Contains(commandLower, "质子") || Contains(commandLower, "中子")
        || Contains(commandLower, "atom") || Contains(commandLower, "electron")
        || Contains(commandLower, "nucleus") || Contains(commandLower, "proton");
}

} // namespace internal

} // namespace klina::khse
