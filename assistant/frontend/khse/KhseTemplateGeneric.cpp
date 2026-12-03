// Generic 3D construction strategy.
//
// Anything that does not match a domain template still becomes a real 3D
// scene. The command and the reply are split into clauses; each clause becomes
// a labelled node linked to a central core. This is a *concept graph*, not an
// illustration: nodes are spheres, links are cylinders, the whole assembly
// rotates, and the camera moves through it. It is the honest fallback when no
// domain model applies — no 2D panels, no texture collage.
//
// Layout is deterministic from the clause count:
//   1 clause   -> one node straight above the core
//   2..4       -> a ring around the core
//   5..8       -> two stacked, staggered rings, so nodes never project onto
//                 each other and every label has room above its node
//
// The root group turns exactly once per 16 s loop.

#include <algorithm>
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

constexpr float kGenericDuration = 16.0f;
constexpr int kGenericSamples = 49;
constexpr std::size_t kMaxClauses = 8;
constexpr std::size_t kMaxClauseCodepoints = 18;

// UTF-8 helpers. We never decode a codepoint value; we only need lengths and
// lead bytes, which is enough for clipping and separator detection.
std::size_t Utf8CodepointLength(unsigned char lead)
{
    if (lead < 0x80)
    {
        return 1;
    }
    if ((lead & 0xE0) == 0xC0)
    {
        return 2;
    }
    if ((lead & 0xF0) == 0xE0)
    {
        return 3;
    }
    if ((lead & 0xF8) == 0xF0)
    {
        return 4;
    }
    return 1;
}

std::size_t Utf8CodepointCount(const std::string& text)
{
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size();)
    {
        i += Utf8CodepointLength(static_cast<unsigned char>(text[i]));
        ++count;
    }
    return count;
}

std::string ClipCodepoints(const std::string& text, std::size_t maxCodepoints)
{
    std::size_t index = 0;
    std::size_t seen = 0;
    while (index < text.size() && seen < maxCodepoints)
    {
        index += Utf8CodepointLength(static_cast<unsigned char>(text[index]));
        ++seen;
    }
    if (index >= text.size())
    {
        return text;
    }
    // "…" is U+2026, present in the bundled CJK atlas.
    return text.substr(0, index) + "\xE2\x80\xA6";
}

bool IsAsciiSeparator(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ','
        || c == '.' || c == '!' || c == '?' || c == ';' || c == ':';
}

// Punctuation a Chinese request is likely to use. Compared as byte prefixes so
// we never split a multi-byte character.
bool MatchCjkSeparator(const std::string& text, std::size_t at,
                       std::size_t& length)
{
    static const char* kSeparators[] = {
        "\xE3\x80\x82", // 。
        "\xEF\xBC\x8C", // ，
        "\xE3\x80\x81", // 、
        "\xEF\xBC\x81", // ！
        "\xEF\xBC\x9F", // ？
        "\xEF\xBC\x9B", // ；
        "\xEF\xBC\x9A", // ：
    };
    for (const char* separator : kSeparators)
    {
        const std::string bytes = separator;
        if (text.compare(at, bytes.size(), bytes) == 0)
        {
            length = bytes.size();
            return true;
        }
    }
    return false;
}

std::string TrimAscii(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end
           && (text[begin] == ' ' || text[begin] == '\t'
               || text[begin] == '\n' || text[begin] == '\r'))
    {
        ++begin;
    }
    while (end > begin
           && (text[end - 1] == ' ' || text[end - 1] == '\t'
               || text[end - 1] == '\n' || text[end - 1] == '\r'))
    {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::vector<std::string> SplitClauses(const std::string& text)
{
    std::vector<std::string> clauses;
    std::string current;
    const auto flush = [&]()
    {
        const std::string trimmed = TrimAscii(current);
        current.clear();
        if (Utf8CodepointCount(trimmed) < 2
            || clauses.size() >= kMaxClauses)
        {
            return;
        }
        const std::string clipped =
            ClipCodepoints(trimmed, kMaxClauseCodepoints);
        if (std::find(clauses.begin(), clauses.end(), clipped)
            == clauses.end())
        {
            clauses.push_back(clipped);
        }
    };
    for (std::size_t i = 0; i < text.size();)
    {
        const unsigned char byte = static_cast<unsigned char>(text[i]);
        std::size_t separatorLength = 0;
        if (byte < 0x80 && IsAsciiSeparator(byte))
        {
            flush();
            ++i;
            continue;
        }
        if (MatchCjkSeparator(text, i, separatorLength))
        {
            flush();
            i += separatorLength;
            continue;
        }
        const std::size_t length = Utf8CodepointLength(byte);
        current.append(text, i, length);
        i += length;
    }
    flush();
    return clauses;
}

// The graph describes the *answer*. The command is only pressed into service
// when the reply is too short to fill a graph (a one-line reply leaves a
// single node, which says nothing) — this keeps a question like
// "光合作用是怎么进行的" from being drawn as if it were a concept.
std::vector<std::string> ExtractClauses(const std::string& command,
                                        const std::string& reply)
{
    std::vector<std::string> clauses = SplitClauses(reply);
    if (clauses.size() < 3)
    {
        for (const std::string& clause : SplitClauses(command))
        {
            if (clauses.size() >= kMaxClauses)
            {
                break;
            }
            if (std::find(clauses.begin(), clauses.end(), clause)
                == clauses.end())
            {
                clauses.push_back(clause);
            }
        }
    }
    if (clauses.empty())
    {
        clauses.push_back("核心概念");
    }
    return clauses;
}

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

Object& AddNode(Document& document, const std::string& id, Vec3 position,
                const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Primitive, "concept",
                               role);
    object.geometry.primitive = PrimitiveKind::Sphere;
    object.geometry.params = {{"radius", 0.16}, {"segments", 14.0},
                              {"rings", 7.0}};
    object.transform.translation = position;
    return object;
}

// A cylinder from the core to `target`: the primitive is built along +Y, so
// Euler (a, yaw, 0) with the documented Rz*Ry*Rx order maps +Y onto the
// direction (sin a sin yaw, cos a, sin a cos yaw).
//
// The rod starts at the core's surface and stops at the node's, instead of
// running centre to centre. A full-length rod leaves all six near ends
// crossing at the core; with the far-side wire pass that centre becomes a
// starburst of lines no part of the diagram owns.
void AddLink(Document& document, const std::string& id, Vec3 target)
{
    constexpr float kCoreRadius = 0.42f;
    constexpr float kNodeRadius = 0.16f;
    constexpr float kClearance = 0.02f;
    const float centerDistance = std::sqrt(target.x * target.x
                                           + target.y * target.y
                                           + target.z * target.z);
    const float start = kCoreRadius + kClearance;
    const float end = centerDistance - kNodeRadius - kClearance;
    if (!(end > start + 1.0e-3f))
    {
        return;
    }
    const Vec3 direction{target.x / centerDistance,
                         target.y / centerDistance,
                         target.z / centerDistance};
    const float length = end - start;
    const float cosine =
        std::max(-1.0f, std::min(1.0f, direction.y));
    const float a = std::acos(cosine);
    const float yaw = std::atan2(direction.x, direction.z);
    Transform transform;
    const float middle = (start + end) * 0.5f;
    transform.translation = Vec3{direction.x * middle, direction.y * middle,
                                 direction.z * middle};
    transform.rotationEulerDeg = Vec3{a * kRadToDeg, yaw * kRadToDeg, 0.0f};
    Object& link =
        AddObject(document, id, ObjectType::Primitive, "concept", "link");
    link.geometry.primitive = PrimitiveKind::Cylinder;
    link.geometry.params = {{"radius", 0.022}, {"height", double(length)},
                            {"segments", 10.0}};
    link.transform = transform;
}

bool BuildCore(const std::vector<std::pair<std::string, double>>& params,
               MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"radius", 0.42}}, values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    // Same wire globe as the sun: a smooth cage the eye can read, not a knot
    // of four meridians.
    AddUvSphere(out, Vec3{0.0f, 0.0f, 0.0f}, radius, 32, 16, 2, 4);
    // Two equator traces make the core read as a constructed frame rather
    // than a plain ball.
    AddCircleEdgesXZ(out, Vec3{0.0f, 0.0f, 0.0f}, radius * 1.12f, 48);
    std::vector<Vec3> vertical;
    for (uint32_t i = 0; i < 48; ++i)
    {
        const float a = 2.0f * kPi * static_cast<float>(i) / 48.0f;
        vertical.push_back(Vec3{0.0f, radius * 1.12f * std::cos(a),
                                radius * 1.12f * std::sin(a)});
    }
    const uint32_t ring = AppendRing(out, vertical);
    AddRingEdges(out, ring, 48);
    NormalizeEdges(out);
    return true;
}

CameraShot MakeShot(const std::string& id, ShotPreset preset, Vec3 position,
                    Vec3 target, float start, float end)
{
    CameraShot shot;
    shot.id = id;
    shot.preset = preset;
    shot.position = position;
    shot.target = target;
    shot.up = Vec3{0.0f, 1.0f, 0.0f};
    shot.start = start;
    shot.end = end;
    shot.transitionSeconds = 0.7f;
    shot.transitionEasing = Easing::EaseInOut;
    return shot;
}

Document BuildGenericDocument(const std::string& command,
                              const std::string& reply)
{
    const std::vector<std::string> clauses = ExtractClauses(command, reply);
    const std::size_t count = clauses.size();

    std::vector<Vec3> positions;
    positions.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        if (count == 1)
        {
            positions.push_back(Vec3{0.0f, 1.35f, 0.0f});
        }
        else if (count <= 4)
        {
            const float angle = kPi * 0.5f
                + 2.0f * kPi * static_cast<float>(i) / static_cast<float>(count);
            positions.push_back(Vec3{2.0f * std::cos(angle), 0.85f,
                                     2.0f * std::sin(angle)});
        }
        else
        {
            // Two rings: a lower, wider one and an upper, narrower one,
            // rotated half a step against each other. The tiers are 1.5 m
            // apart, so even a 45-degree view cannot stack two nodes.
            const std::size_t lowerCount = (count + 1) / 2;
            if (i < lowerCount)
            {
                const float angle =
                    kPi * 0.5f
                    + 2.0f * kPi * static_cast<float>(i)
                        / static_cast<float>(lowerCount);
                positions.push_back(
                    Vec3{1.9f * std::cos(angle), 0.65f,
                         1.9f * std::sin(angle)});
            }
            else
            {
                const std::size_t upperIndex = i - lowerCount;
                const std::size_t upperCount = count - lowerCount;
                const float angle =
                    kPi * 0.5f + kPi / static_cast<float>(lowerCount)
                    + 2.0f * kPi * static_cast<float>(upperIndex)
                        / static_cast<float>(upperCount);
                positions.push_back(
                    Vec3{1.4f * std::cos(angle), 2.15f,
                         1.4f * std::sin(angle)});
            }
        }
    }

    Document document;
    document.scene.id = "generic_concept";
    document.scene.title = "概念结构";
    document.scene.domain = "generic.concept";
    document.scene.duration = kGenericDuration;
    document.scene.loop = true;

    document.environment.background = "black";
    document.style.lineWidth = 1.2f;
    document.style.glowIntensity = 0.20f;
    document.camera.fovDegrees = 45.0f;
    document.camera.nearPlane = 0.02f;
    document.camera.farPlane = 80.0f;

    AddObject(document, "concept", ObjectType::Group, "", "concept_root");
    AddProcedural(document, "core", "concept", "generic.core",
                  {{"radius", 0.42}}, "core");

    for (std::size_t i = 0; i < count; ++i)
    {
        const std::string nodeId = "node_" + std::to_string(i);
        AddNode(document, nodeId, positions[i], "concept_node");
        AddLink(document, "link_" + std::to_string(i), positions[i]);

        Annotation annotation;
        annotation.id = "label_" + nodeId;
        annotation.text = clauses[i];
        annotation.anchor.object = nodeId;
        annotation.anchor.offset = Vec3{0.0f, 0.55f, 0.0f};
        annotation.size = 14.0f;
        // Wide enough for a 16-character CJK clause without a mid-word wrap.
        annotation.maxWidth = 230.0f;
        annotation.priority = 4;
        annotation.start = 0.2f;
        annotation.end = kGenericDuration - 0.2f;
        document.annotations.push_back(std::move(annotation));
    }
    Annotation coreLabel;
    coreLabel.id = "label_core";
    coreLabel.text = "核心概念";
    coreLabel.anchor.object = "core";
    coreLabel.anchor.offset = Vec3{0.0f, 0.92f, 0.0f};
    coreLabel.size = 15.0f;
    coreLabel.maxWidth = 180.0f;
    coreLabel.priority = 3;
    coreLabel.start = 0.2f;
    coreLabel.end = kGenericDuration - 0.2f;
    document.annotations.push_back(std::move(coreLabel));

    Animation spin;
    spin.id = "concept_spin";
    spin.target = "concept";
    spin.property = Property::RotationEulerDeg;
    spin.start = 0.0f;
    spin.end = kGenericDuration;
    spin.interpolation = Interpolation::Linear;
    for (int i = 0; i < kGenericSamples; ++i)
    {
        const float t = kGenericDuration * static_cast<float>(i)
            / static_cast<float>(kGenericSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Vec3;
        value.vec = Vec3{0.0f, 360.0f * t / kGenericDuration, 0.0f};
        spin.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(spin));

    document.camera.shots.push_back(
        MakeShot("concept_overview", ShotPreset::ThreeQuarter,
                 Vec3{4.8f, 3.3f, 5.4f}, Vec3{0.0f, 1.4f, 0.0f}, 0.0f, 8.0f));
    document.camera.shots.push_back(
        MakeShot("concept_orbit", ShotPreset::OrbitDetail,
                 Vec3{3.6f, 2.6f, 3.8f}, Vec3{0.0f, 1.4f, 0.0f}, 8.0f,
                 kGenericDuration));
    for (const CameraShot& shot : document.camera.shots)
    {
        TimelineEvent cut;
        cut.time = shot.start;
        cut.kind = TimelineEventKind::CameraShot;
        cut.target = shot.id;
        document.timeline.push_back(cut);
    }

    // Palette: the default blue family. Identity here carries no semantics -
    // a core, its nodes and the links between them - so the scene stays on
    // blue and pale blue and lets brightness rank the parts.
    document.style.primaryColor = 0x39D8FF;
    document.style.secondaryColor = 0x1E6A8C;
    document.style.accentColor = 0xB7F3FF;
    document.style.glowIntensity = 0.30f;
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
    paint("core", 0x8FE8FF);
    for (std::size_t i = 0; i < count; ++i)
    {
        paint("node_" + std::to_string(i), 0xB7F3FF);
        paint("link_" + std::to_string(i), 0x3E86AC);
    }

    Backdrop& backdrop = document.environment.backdrop;
    backdrop.enabled = true;
    backdrop.mode = "nebula";
    backdrop.topColor = 0x05070C;
    backdrop.bottomColor = 0x0A0E16;
    backdrop.glowColor = 0x2C6E8E;
    backdrop.glowX = 0.50f;
    backdrop.glowY = 0.50f;
    // A dim blue rim on the void: at 0.030/0.06 over a 0.44 radius it became a
    // lit stage and the concept spokes sat inside the wash instead of on it.
    backdrop.glowSize = 0.38f;
    backdrop.glowStrength = 0.014f;
    backdrop.stars = 0.12f;
    backdrop.nebula = 0.03f;
    backdrop.vignette = 0.50f;

    Effect aura;
    aura.id = "core_aura";
    aura.type = EffectType::Particles;
    aura.parent = "core";
    aura.start = 0.0f;
    aura.end = kGenericDuration;
    aura.particles.shape = EmitterShape::Sphere;
    aura.particles.radius = 0.52f;
    aura.particles.count = 80;
    aura.particles.lifetime = 1.6f;
    aura.particles.speed = 0.10f;
    aura.particles.spread = 0.9f;
    aura.particles.sizeStart = 8.0f;
    aura.particles.sizeEnd = 2.0f;
    aura.particles.colorStart = 0xB8F0FF;
    aura.particles.colorEnd = 0x2A6E92;
    aura.particles.alpha = 0.42f;
    aura.particles.cell = 2;
    aura.particles.seed = 3;
    document.effects.push_back(aura);

    Effect ring;
    ring.id = "core_ring";
    ring.type = EffectType::Lines;
    ring.parent = "concept";
    ring.start = 0.0f;
    ring.end = kGenericDuration;
    ring.lines.color = 0x9CDCF4;
    ring.lines.width = 2.0f;
    ring.lines.glow = 0.8f;
    ring.lines.closed = true;
    ring.lines.flowSpeed = 2.0f;
    ring.lines.flowPeriod = 1.2f;
    for (int i = 0; i < 36; ++i)
    {
        const float angle = 2.0f * kPi * static_cast<float>(i) / 36.0f;
        ring.lines.points.push_back(
            Vec3{1.15f * std::cos(angle), 0.0f,
                 1.15f * std::sin(angle)});
    }
    document.effects.push_back(ring);

    for (std::size_t i = 0; i < count; ++i)
    {
        Effect pulse;
        pulse.id = "node_pulse_" + std::to_string(i);
        pulse.type = EffectType::Particles;
        pulse.parent = "node_" + std::to_string(i);
        pulse.start = 0.0f;
        pulse.end = kGenericDuration;
        pulse.particles.shape = EmitterShape::Sphere;
        pulse.particles.radius = 0.20f;
        pulse.particles.count = 10;
        pulse.particles.lifetime = 1.0f;
        pulse.particles.speed = 0.12f;
        pulse.particles.spread = 0.9f;
        pulse.particles.sizeStart = 4.0f;
        pulse.particles.sizeEnd = 1.0f;
        pulse.particles.colorStart = 0xDCF4FF;
        pulse.particles.colorEnd = 0x3A7A96;
        pulse.particles.alpha = 0.35f;
        pulse.particles.cell = 2;
        pulse.particles.seed = 61 + static_cast<int>(i);
        document.effects.push_back(pulse);
    }

    return document;
}

} // namespace

namespace internal
{

void RegisterGenericBuilders(GeometryRegistry& registry)
{
    registry.RegisterProcedural("generic.core", BuildCore);
}

std::string BuildGenericConceptJson(const std::string& command,
                                    const std::string& reply)
{
    return SerializeDocument(BuildGenericDocument(command, reply));
}

} // namespace internal

} // namespace klina::khse
