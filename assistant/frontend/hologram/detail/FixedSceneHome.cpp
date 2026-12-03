#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "frontend/hologram/detail/FixedScene.h"
#include "frontend/hologram/detail/FixedSceneLabels.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/hologram/detail/NumberFormat.h"
#include "frontend/hologram/detail/Scene3D.h"

namespace klina::hologram::detail
{

void PushGlyphAt(FrameGeometry& out,
                 const std::string& name,
                 const glm::vec2& center,
                 float radius,
                 const glm::vec4& color,
                 float width);

namespace
{

// The device state is drawn, not written: the label names the device and may
// carry its one audited number, while on/off, brightness, temperature and
// curtain position each have their own glyph.
enum class DeviceGlyph
{
    Generic,
    Light,
    Climate,
    Humidifier,
    Tv,
    Speaker,
    Curtain,
};

bool IsCurtainKind(const std::string& kind)
{
    return kind == "curtain" || kind == "curtains" || kind == "blind"
        || kind == "blinds" || kind == "shade" || kind == "shades"
        || kind == "drape" || kind == "drapes";
}

DeviceGlyph GlyphForKind(const std::string& kind)
{
    if (kind == "light" || kind == "lamp" || kind == "bulb"
        || kind == "lighting")
    {
        return DeviceGlyph::Light;
    }
    if (kind == "ac" || kind == "heater" || kind == "climate"
        || kind == "thermostat" || kind == "temperature")
    {
        return DeviceGlyph::Climate;
    }
    if (kind == "humidifier" || kind == "dehumidifier"
        || kind == "humidify")
    {
        return DeviceGlyph::Humidifier;
    }
    if (kind == "tv" || kind == "television" || kind == "display"
        || kind == "screen" || kind == "monitor")
    {
        return DeviceGlyph::Tv;
    }
    if (kind == "speaker" || kind == "audio" || kind == "sound"
        || kind == "music")
    {
        return DeviceGlyph::Speaker;
    }
    if (IsCurtainKind(kind))
    {
        return DeviceGlyph::Curtain;
    }
    return DeviceGlyph::Generic;
}

const char* IconForGlyph(DeviceGlyph glyph)
{
    switch (glyph)
    {
    case DeviceGlyph::Light:
        return "sun";
    case DeviceGlyph::Climate:
        return "settings";
    case DeviceGlyph::Humidifier:
        return "cloud";
    case DeviceGlyph::Tv:
        return "play";
    case DeviceGlyph::Speaker:
        return "mic";
    case DeviceGlyph::Curtain:
        return "pause";
    case DeviceGlyph::Generic:
        break;
    }
    return "home";
}

glm::vec2 BezierPoint(const glm::vec2& start,
                      const glm::vec2& control,
                      const glm::vec2& end,
                      float t)
{
    const float u = 1.0f - t;
    return u * u * start + 2.0f * u * t * control + t * t * end;
}

// The stage the old schematic used: ground at 80% height (moved to 57% by the
// cinematic camera), shallow perspective, slow push-in on the turn clock.
StageProjector MakeMotiveStage(int width, int height, float yaw,
                               float scaleFactor)
{
    StageProjector stage;
    stage.ground = glm::vec2(static_cast<float>(width) * 0.5f,
                             static_cast<float>(height) * 0.80f);
    stage.scale = static_cast<float>(std::min(width, height)) * scaleFactor;
    stage.cosYaw = std::cos(yaw);
    stage.sinYaw = std::sin(yaw);
    stage.depthScale = 0.56f;
    return stage;
}

struct BadgeNode3D
{
    glm::vec3 world{0.0f};
    float radius = 0.18f;
    float spin = 0.0f;
    int deviceIndex = -1;
    bool on = false;
    float sweepAngle = 0.0f;
    float temperatureLevel = -1.0f;
    float bladeGap = 0.0f;
    bool ember = false;
    float opacity = 1.0f;
    glm::vec3 color{1.0f};
    glm::vec3 rimColor{1.0f};
};

struct Conduit3D
{
    glm::vec3 start{0.0f};
    glm::vec3 control{0.0f};
    glm::vec3 end{0.0f};
    int deviceIndex = -1;
    float beatTime = 0.0f;
    float period = 2.4f;
    float revealStart = 0.0f;
    float revealEnd = 0.0f;
    float width = 1.0f;
};
namespace
{

constexpr float kCinematicPi = 3.14159265358979f;
constexpr float kCinematicGoldenAngle = 2.39996322972865f;

struct CinematicPalette
{
    glm::vec3 core{1.0f};
    glm::vec3 halo{1.0f};
    glm::vec3 ember{1.0f};
    glm::vec3 accent{1.0f};
};

CinematicPalette CinematicPaletteFor(const Palette& palette,
                                     const glm::vec3& accent)
{
    CinematicPalette cin;
    cin.accent = accent;
    cin.core = glm::mix(accent, palette.sparkleCore, 0.55f);
    // Azure leans on its cool streamer pair; deep orange keeps the warm ember.
    cin.halo = glm::mix(palette.particleCool, palette.sparkleCore, 0.35f);
    cin.ember = palette.particleCool;
    return cin;
}

struct CinematicCamera
{
    StageProjector stage;
    Camera3D camera;
};

CinematicCamera MakeCinematicCamera(int width, int height, float sceneTime)
{
    CinematicCamera out;
    out.stage = MakeMotiveStage(width, height, 0.22f, 0.30f);
    out.stage.ground = glm::vec2(static_cast<float>(width) * 0.5f,
                                 static_cast<float>(height) * 0.57f);
    out.stage.depthScale = 0.44f;
    out.stage.linearDepth = true;

    // Waypoint move on the turn clock: hold, push in, settle. The orbit stays
    // shallow so the frame reads as an instrument, not a carousel.
    const float push = std::clamp(sceneTime / 5.0f, 0.0f, 1.0f);
    const float eased = push * push * (3.0f - 2.0f * push);
    out.stage.scale *= glm::mix(1.04f, 1.38f, eased);
    const float yaw = 0.22f + 0.06f * std::sin(sceneTime * 0.45f)
        + 0.05f * eased;
    out.stage.cosYaw = std::cos(yaw);
    out.stage.sinYaw = std::sin(yaw);
    out.camera = MakeStageCamera3D(out.stage, width, height);
    return out;
}

glm::vec2 ProjectWorld(const StageProjector& stage, const glm::vec3& world)
{
    return stage(world.x, world.y, world.z).screen;
}

float ScreenRadius(const StageProjector& stage, const glm::vec3& world,
                   float radius)
{
    return radius * stage.scale
        * stage(world.x, world.y, world.z).s;
}

// One continuous ribbon across a sampled polyline. Consecutive quads share
// their edge vertices instead of each emitting their own perpendicular end
// caps, so the additive blend does not double the alpha at every joint. That
// doubling is what bloom turns into a string of shards along dim rings.
void PushBand(FrameGeometry& out,
              const std::vector<glm::vec2>& points,
              const glm::vec4& color,
              float width)
{
    const std::size_t count = points.size();
    if (count < 2 || color.a <= 0.0f)
    {
        return;
    }
    const float half = std::max(width, 1.0f) * 0.5f;
    std::vector<glm::vec2> normals(count, glm::vec2(0.0f, 1.0f));
    for (std::size_t i = 0; i < count; ++i)
    {
        glm::vec2 incoming(0.0f);
        glm::vec2 outgoing(0.0f);
        if (i > 0)
        {
            const glm::vec2 d = points[i] - points[i - 1];
            const float length = glm::length(d);
            if (length > 1.0e-4f)
            {
                incoming = glm::vec2(-d.y, d.x) / length;
            }
        }
        if (i + 1 < count)
        {
            const glm::vec2 d = points[i + 1] - points[i];
            const float length = glm::length(d);
            if (length > 1.0e-4f)
            {
                outgoing = glm::vec2(-d.y, d.x) / length;
            }
        }
        glm::vec2 normal = incoming + outgoing;
        const float length = glm::length(normal);
        normals[i] = length > 1.0e-4f
            ? normal / length
            : (i > 0 ? incoming : outgoing);
    }
    for (std::size_t i = 0; i + 1 < count; ++i)
    {
        const glm::vec2 outerA = points[i] + normals[i] * half;
        const glm::vec2 innerA = points[i] - normals[i] * half;
        const glm::vec2 outerB = points[i + 1] + normals[i + 1] * half;
        const glm::vec2 innerB = points[i + 1] - normals[i + 1] * half;
        PushTriangle(out.lines, outerA, innerA, outerB, color);
        PushTriangle(out.lines, innerA, innerB, outerB, color);
    }
}

// A circle in the badge plane (world XY). Projected per sample, so it inherits
// the camera perspective and matches the 3D badge underneath.
void PushBadgeArc(FrameGeometry& out,
                  const StageProjector& stage,
                  const glm::vec3& center,
                  float radius,
                  float start,
                  float span,
                  const glm::vec4& color,
                  float width,
                  int segments)
{
    if (segments < 2 || std::fabs(span) < 1.0e-4f || color.a <= 0.0f)
    {
        return;
    }
    std::vector<glm::vec2> points;
    points.reserve(static_cast<std::size_t>(segments) + 1);
    for (int s = 0; s <= segments; ++s)
    {
        const float angle = start + span * static_cast<float>(s)
            / static_cast<float>(segments);
        points.push_back(ProjectWorld(
            stage,
            {center.x + std::cos(angle) * radius,
             center.y + std::sin(angle) * radius,
             center.z}));
    }
    PushBand(out, points, color, width);
}

void PushBadgeCircle(FrameGeometry& out,
                     const StageProjector& stage,
                     const glm::vec3& center,
                     float radius,
                     const glm::vec4& color,
                     float width,
                     int segments)
{
    PushBadgeArc(out, stage, center, radius, 0.0f, kTau, color, width,
                 segments);
}

// Flat additive triangle with per-vertex colours. Used by the soft badge
// bands: fading the inner and outer edge to zero gives one continuous
// luminous gradient. Stacking thin concentric hairlines instead makes a
// striped band whose bloom scallops into a torn edge on bright arcs.
void PushGradientTriangle(FrameGeometry& out,
                          const glm::vec2& a,
                          const glm::vec4& colorA,
                          const glm::vec2& b,
                          const glm::vec4& colorB,
                          const glm::vec2& c,
                          const glm::vec4& colorC)
{
    out.lines.push_back({a, colorA, 0.0f, 0.0f, glm::vec2(0.0f)});
    out.lines.push_back({b, colorB, 0.0f, 0.0f, glm::vec2(0.0f)});
    out.lines.push_back({c, colorC, 0.0f, 0.0f, glm::vec2(0.0f)});
}

// One smooth annular band in the badge plane: inner edge transparent, middle
// lit, outer edge transparent. `thickness` is a screen-space width converted
// to world units at the badge's perspective scale, so the band keeps the same
// pixel weight at every depth.
void PushSoftBadgeBand(FrameGeometry& out,
                       const StageProjector& stage,
                       const glm::vec3& center,
                       float radius,
                       float start,
                       float span,
                       const glm::vec3& color,
                       float strength,
                       float thickness,
                       int segments)
{
    if (strength <= 0.001f || thickness <= 0.0f || segments < 2
        || std::fabs(span) < 1.0e-4f)
    {
        return;
    }
    const float pixelToWorld =
        1.0f / std::max(1.0f, stage.scale * stage(center.x, center.y,
                                                  center.z).s);
    const float half = std::max(1.0f, thickness) * 0.5f * pixelToWorld;
    const glm::vec4 peak = C(color, strength);
    const glm::vec4 edge = C(color, 0.0f);
    std::vector<glm::vec2> inner;
    std::vector<glm::vec2> middle;
    std::vector<glm::vec2> outer;
    inner.reserve(static_cast<std::size_t>(segments) + 1);
    middle.reserve(static_cast<std::size_t>(segments) + 1);
    outer.reserve(static_cast<std::size_t>(segments) + 1);
    for (int s = 0; s <= segments; ++s)
    {
        const float angle = start + span * static_cast<float>(s)
            / static_cast<float>(segments);
        const float cos = std::cos(angle);
        const float sin = std::sin(angle);
        const auto project = [&](float r)
        {
            return ProjectWorld(
                stage,
                {center.x + cos * r, center.y + sin * r, center.z});
        };
        inner.push_back(project(radius - half));
        middle.push_back(project(radius));
        outer.push_back(project(radius + half));
    }
    for (int s = 0; s < segments; ++s)
    {
        const int n = s + 1;
        PushGradientTriangle(out, inner[s], edge, middle[s], peak,
                             inner[n], edge);
        PushGradientTriangle(out, inner[n], edge, middle[s], peak,
                             middle[n], peak);
        PushGradientTriangle(out, middle[s], peak, outer[s], edge,
                             middle[n], peak);
        PushGradientTriangle(out, middle[n], peak, outer[s], edge,
                             outer[n], edge);
    }
}

void PushSoftBadgeRing(FrameGeometry& out,
                       const StageProjector& stage,
                       const glm::vec3& center,
                       float radius,
                       const glm::vec3& color,
                       float strength,
                       float thickness,
                       float dpr,
                       int segments)
{
    (void)dpr;
    PushSoftBadgeBand(out, stage, center, radius, 0.0f, kTau, color,
                      strength, thickness, segments);
}

void PushSoftBadgeArc(FrameGeometry& out,
                      const StageProjector& stage,
                      const glm::vec3& center,
                      float radius,
                      float start,
                      float span,
                      const glm::vec3& color,
                      float strength,
                      float thickness,
                      float dpr,
                      int segments)
{
    (void)dpr;
    PushSoftBadgeBand(out, stage, center, radius, start, span, color,
                      strength, thickness, segments);
}

// A circle on the world XZ ground plane, used for the projector pool.
void PushGroundCircle(FrameGeometry& out,
                      const StageProjector& stage,
                      float radius,
                      const glm::vec4& color,
                      float width,
                      int segments)
{
    std::vector<glm::vec2> points;
    points.reserve(static_cast<std::size_t>(segments) + 1);
    for (int s = 0; s <= segments; ++s)
    {
        const float angle = kTau * static_cast<float>(s)
            / static_cast<float>(segments);
        points.push_back(stage(std::cos(angle) * radius, 0.0f,
                               std::sin(angle) * radius).screen);
    }
    PushBand(out, points, color, width);
}

// The 3D badge body: one shared procedural mesh, per-node material and spin.
void PushBadgeMesh(Frame3D& scene3d,
                   const Camera3D& camera,
                   const BadgeNode3D& badge)
{
    MeshInstance3D instance;
    instance.camera = camera;
    instance.mesh = DeviceBadgeResource3D();
    instance.model = glm::translate(glm::mat4(1.0f), badge.world)
        * glm::rotate(glm::mat4(1.0f), badge.spin, glm::vec3(0.0f, 0.0f, 1.0f))
        * glm::scale(glm::mat4(1.0f), glm::vec3(badge.radius));
    instance.normalMatrix = glm::mat3(camera.view)
        * glm::mat3(glm::transpose(glm::inverse(instance.model)));

    HologramMaterial3D material;
    material.color = Lrgb(badge.color) * (badge.on ? 0.78f : 0.28f);
    material.rimColor = Lrgb(badge.rimColor);
    material.opacity = badge.opacity;
    material.rimStrength = badge.on ? 2.20f : 0.95f;
    material.rimPower = badge.on ? 1.8f : 3.0f;
    material.diffuse = 0.03f;
    // A faint fill only: the badge is a glass plate whose rim carries the
    // light. A strong ambient turns the disc into an opaque brown coin.
    material.ambient = badge.on ? 0.13f : 0.07f;
    material.scanline = 0.34f;
    material.glow = badge.on ? 1.35f : 0.42f;
    instance.material = material;
    // The home scene is the one non-wireframe frame: its bodies keep a lit
    // surface, and the authored opacity is that surface's alpha.
    instance.surfaceOpacity = badge.opacity;
    scene3d.meshes.push_back(std::move(instance));
}

// The hub core: a small luminous sphere under the rotating rings.
void PushHubCoreMesh(Frame3D& scene3d,
                     const Camera3D& camera,
                     const BadgeNode3D& hub,
                     const Palette& palette)
{
    MeshInstance3D instance;
    instance.camera = camera;
    instance.mesh = UnitSphereResource3D();
    instance.model = glm::translate(glm::mat4(1.0f), hub.world)
        * glm::scale(glm::mat4(1.0f),
                     glm::vec3(hub.radius * 0.32f));
    instance.normalMatrix = glm::mat3(camera.view)
        * glm::mat3(glm::transpose(glm::inverse(instance.model)));

    HologramMaterial3D material;
    material.color = Lrgb(glm::mix(hub.color, palette.sparkleCore, 0.55f))
        * 0.85f;
    material.rimColor = Lrgb(palette.sparkleCore);
    material.opacity = hub.opacity;
    material.rimStrength = 1.7f;
    material.rimPower = 1.9f;
    material.diffuse = 0.10f;
    material.ambient = 0.35f;
    material.scanline = 0.22f;
    material.glow = 1.0f;
    instance.material = material;
    instance.surfaceOpacity = hub.opacity;
    scene3d.meshes.push_back(std::move(instance));
}

// Star dust at several depths: the parallax is what sells the volume while the
// camera orbits. Twinkle is a pure function of the turn clock.
void PushCinematicDust(FrameGeometry& out,
                       const StageProjector& stage,
                       float mix,
                       float sceneTime,
                       float dpr,
                       const Palette& palette,
                       const CinematicPalette& cin)
{
    for (int i = 0; i < 96; ++i)
    {
        const float x = RndDet(i * 7 + 1, -2.7f, 2.7f);
        const float y = RndDet(i * 7 + 2, -0.25f, 1.55f);
        const float z = RndDet(i * 7 + 3, -1.6f, 1.9f);
        if (x * x + z * z < 0.24f)
        {
            continue;
        }
        const StageProjector::Point projected = stage(x, y, z);
        const float twinkle = 0.5f + 0.5f
            * std::sin(sceneTime * 0.85f + static_cast<float>(i) * 1.73f);
        const glm::vec3 tint = (i % 3 == 0) ? cin.halo : palette.star;
        PushStarSprite(out.starSprites, projected.screen,
                       C(tint, mix * (0.09f + 0.17f * twinkle)),
                       (3.0f + 3.8f * RndDet(i * 7 + 4, 0.0f, 1.0f))
                           * dpr * projected.s,
                       0.0f);
    }
}

void PushCinematicAmbience(FrameGeometry& out,
                           const StageProjector& stage,
                           float mix,
                           float sceneTime,
                           float dpr,
                           int width,
                           int height,
                           const Palette& palette,
                           const CinematicPalette& cin)
{
    const glm::vec2 hub = stage(0.0f, 0.0f, 0.0f).screen;

    // Backdrop pressure: a very wide, very dim pool behind the deck so the
    // frame is not a black sheet with rings floating on it.
    PushGlowEllipse(out.glows, hub, stage.scale * 1.90f,
                    stage.scale * 0.64f,
                    C(palette.ambientDeep, mix * 0.055f));

    // Ground reflection: a wide pool plus three concentric world rings.
    PushGlowEllipse(out.glows, hub, stage.scale * 1.00f,
                    stage.scale * 0.37f,
                    C(palette.ambientInner, mix * 0.11f));
    PushGlowEllipse(out.glows, hub, stage.scale * 0.48f,
                    stage.scale * 0.18f,
                    C(cin.halo, mix * 0.09f));
    for (int ring = 0; ring < 3; ++ring)
    {
        const float radius = 0.72f + 0.46f * static_cast<float>(ring);
        PushGroundCircle(out, stage, radius,
                         C(cin.accent,
                           mix * (0.18f - 0.035f * static_cast<float>(ring))),
                         1.0f * dpr, 64);
    }

    // Deck rays: twelve spokes, alternating long and short, at ground level.
    for (int k = 0; k < 12; ++k)
    {
        const float angle = kTau * static_cast<float>(k) / 12.0f + 0.17f;
        const float reach = (k % 2 == 0) ? 1.78f : 1.24f;
        const glm::vec2 foot =
            stage(std::cos(angle) * reach, 0.0f,
                  std::sin(angle) * reach).screen;
        PushLine(out.lines, hub, foot,
                 C(cin.accent, mix * (k % 2 == 0 ? 0.055f : 0.032f)),
                 0.8f * dpr);
    }

    // Projector seams: four faint edges from the hub to the outer ring.
    for (int k = 0; k < 4; ++k)
    {
        const float angle = kTau * static_cast<float>(k) / 4.0f + 0.4f;
        const glm::vec2 foot =
            stage(std::cos(angle) * 1.72f, 0.0f,
                  std::sin(angle) * 1.72f).screen;
        PushLine(out.lines, hub, foot, C(cin.halo, mix * 0.10f),
                 1.1f * dpr);
    }

    PushCinematicDust(out, stage, mix, sceneTime, dpr, palette, cin);

    // Two slow scanning washes, opposite directions, so the deck feels alive
    // even when no badge is changing state.
    const float sweep = std::fmod(sceneTime * 0.11f, 1.0f);
    const float y = static_cast<float>(height) * (0.06f + 0.86f * sweep);
    PushLine(out.lines, {0.0f, y}, {static_cast<float>(width), y},
             C(cin.halo, mix * 0.055f), 1.2f * dpr);
    const float sweep2 = 1.0f - std::fmod(sceneTime * 0.07f + 0.31f, 1.0f);
    const float y2 = static_cast<float>(height) * (0.08f + 0.84f * sweep2);
    PushLine(out.lines, {0.0f, y2}, {static_cast<float>(width), y2},
             C(cin.core, mix * 0.028f), 1.0f * dpr);
}

// Draw-on conduit plus one travelling pulse. The pulse parameter is 0 right
// after absorption at the device and 1 just before the next arrival, so a
// pulse is at the device exactly on its voice beat.
void PushConduit(FrameGeometry& out,
                 const StageProjector& stage,
                 const Conduit3D& conduit,
                 bool on,
                 float sceneTime,
                 float mix,
                 float dpr,
                 const Palette& palette,
                 const CinematicPalette& cin)
{
    const float duration =
        std::max(0.05f, conduit.revealEnd - conduit.revealStart);
    const float reveal = std::clamp(
        (sceneTime - conduit.revealStart) / duration, 0.0f, 1.0f);
    if (reveal <= 0.001f)
    {
        return;
    }

    const int segments = 30;
    const int visible = std::max(
        1, static_cast<int>(std::ceil(reveal * static_cast<float>(segments))));
    const float baseAlpha = mix * (on ? 0.46f : 0.18f);
    const glm::vec3 lineColor =
        glm::mix(cin.accent, palette.packet, on ? 0.55f : 0.20f);
    const float width = std::max(1.2f * dpr, 0.017f * stage.scale);

    std::vector<glm::vec2> path;
    path.reserve(static_cast<std::size_t>(segments) + 1);
    path.push_back(ProjectWorld(stage, conduit.start));
    for (int s = 1; s <= visible; ++s)
    {
        const float t = reveal * static_cast<float>(s)
            / static_cast<float>(segments);
        const glm::vec3 world = DeviceConduitPoint(
            conduit.start, conduit.control, conduit.end, t);
        path.push_back(ProjectWorld(stage, world));
    }
    // One jointless ribbon per stroke: separate per-segment quads overlap at
    // every bend, and additive bloom turns those overlaps into bead chains.
    PushBand(out, path, C(lineColor, baseAlpha), width);
    PushBand(out, path, C(cin.halo, baseAlpha * 0.55f),
             width * 3.8f);

    if (!on)
    {
        return;
    }
    const float headVisibility =
        std::clamp((reveal - 0.35f) / 0.65f, 0.0f, 1.0f);
    if (headVisibility <= 0.001f)
    {
        return;
    }

    const float u = DeviceConduitPulseParameter(
        sceneTime, conduit.beatTime, conduit.period);
    const glm::vec3 head = DeviceConduitPoint(
        conduit.start, conduit.control, conduit.end, u);
    const glm::vec2 headScreen = ProjectWorld(stage, head);
    const float headGlow = std::max(7.0f * dpr, 0.090f * stage.scale);

    PushGlow(out.glows, headScreen, headGlow,
             C(cin.core, mix * 0.48f * headVisibility));
    PushGlow(out.glows, headScreen, headGlow * 0.45f,
             C(palette.sparkleCore, mix * 0.30f * headVisibility));
    PushStarSprite(out.starSprites, headScreen,
                   C(palette.sparkleCore, mix * 1.0f * headVisibility),
                   std::max(10.0f * dpr, 0.13f * stage.scale), 1.0f);

    // Fading comet tail, eight samples behind the head.
    glm::vec2 previousScreen = headScreen;
    for (int k = 1; k <= 8; ++k)
    {
        const float uk = u - 0.026f * static_cast<float>(k);
        if (uk < 0.0f)
        {
            break;
        }
        const glm::vec3 world = DeviceConduitPoint(
            conduit.start, conduit.control, conduit.end, uk);
        const glm::vec2 point = ProjectWorld(stage, world);
        const float fade = 1.0f - static_cast<float>(k) / 9.0f;
        PushLine(out.lines, previousScreen, point,
                 C(cin.core, mix * 0.58f * fade * headVisibility),
                 std::max(1.1f * dpr, 0.011f * stage.scale));
        if (k % 2 == 0)
        {
            PushStarSprite(out.starSprites, point,
                           C(cin.halo, mix * 0.42f * fade
                                            * headVisibility),
                           std::max(3.5f * dpr, 0.055f * stage.scale), 2.0f);
        }
        previousScreen = point;
    }
}

// The per-device ignition: two shockwave rings, a spark burst and a badge
// blossom. It starts on the device's voice beat and is over in about a second.
void PushIgnition(FrameGeometry& out,
                  const StageProjector& stage,
                  const BadgeNode3D& badge,
                  float sceneTime,
                  float mix,
                  float dpr,
                  const Palette& palette,
                  const CinematicPalette& cin)
{
    if (badge.deviceIndex < 0)
    {
        return;
    }
    const float start = DeviceIgnitionStart(
        static_cast<std::size_t>(badge.deviceIndex));
    const float elapsed = sceneTime - start;
    if (elapsed < 0.0f || elapsed > kCinematicIgnitionDuration)
    {
        return;
    }
    const float screenR = ScreenRadius(stage, badge.world, badge.radius);

    for (int ring = 0; ring < 2; ++ring)
    {
        const float local = elapsed - 0.09f * static_cast<float>(ring);
        if (local <= 0.0f)
        {
            continue;
        }
        const float p = std::clamp(local / 0.80f, 0.0f, 1.0f);
        if (p >= 1.0f)
        {
            continue;
        }
        const float eased = 1.0f - (1.0f - p) * (1.0f - p);
        const float radius = badge.radius * (0.85f + 2.6f * eased);
        const float alpha = mix * (0.55f - 0.18f * static_cast<float>(ring))
            * (1.0f - p) * (1.0f - p);
        // Soft concentric layers instead of one wide additive ring: overlapping
        // joint quads would otherwise bead into a string of shards.
        PushSoftBadgeRing(out, stage, badge.world, radius, cin.halo,
                          alpha * 0.70f,
                          std::max(2.0f * dpr, screenR * 0.11f), dpr, 96);
        PushBadgeCircle(out, stage, badge.world, radius,
                        C(cin.core, alpha),
                        std::max(1.0f * dpr, screenR * 0.032f), 128);
    }

    if (elapsed < 0.9f)
    {
        const float p = elapsed / 0.9f;
        const float eased = 1.0f - (1.0f - p) * (1.0f - p);
        const float fade = (1.0f - p) * (1.0f - p);
        for (int k = 0; k < 10; ++k)
        {
            const float angle = kCinematicGoldenAngle
                    * static_cast<float>(k)
                + static_cast<float>(badge.deviceIndex) * 0.7f;
            const float distance = badge.radius * (0.25f + 1.5f * eased);
            const glm::vec3 world{
                badge.world.x + std::cos(angle) * distance,
                badge.world.y + std::sin(angle) * distance,
                badge.world.z};
            const StageProjector::Point projected =
                stage(world.x, world.y, world.z);
            PushStarSprite(out.starSprites, projected.screen,
                           C(palette.sparkleCore, mix * 0.85f * fade),
                           std::max(4.0f * dpr, screenR * 0.20f)
                               * (1.0f - 0.4f * p),
                           1.0f);
            if (k % 2 == 0)
            {
                PushGlow(out.glows, projected.screen, screenR * 0.13f,
                         C(cin.halo, mix * 0.16f * fade));
            }
        }
    }

    if (elapsed < 0.45f)
    {
        const float p = elapsed / 0.45f;
        const glm::vec2 center = ProjectWorld(stage, badge.world);
        PushGlow(out.glows, center, screenR * (1.0f + 1.4f * p),
                 C(palette.sparkleCore, mix * 0.30f * (1.0f - p)));
        PushStarSprite(out.starSprites, center,
                       C(palette.sparkleCore, mix * 0.90f * (1.0f - p)),
                       std::max(8.0f * dpr, screenR * 0.50f), 1.0f);
    }
}

// The state encodings. These are thick luminous arcs, not hairline rings, so
// the badge reads at a glance and the bloom has something to pick up.
void PushBadgeStatus(FrameGeometry& out,
                     const StageProjector& stage,
                     const BadgeNode3D& badge,
                     DeviceGlyph glyph,
                     float sceneTime,
                     float mix,
                     float dpr,
                     const Palette& palette,
                     const CinematicPalette& cin,
                     float nodeMix)
{
    (void)mix;
    const float R = badge.radius;
    const glm::vec2 center = ProjectWorld(stage, badge.world);
    const float screenR = ScreenRadius(stage, badge.world, R);
    const float width = std::max(1.0f * dpr, screenR * 0.10f);
    const float active = badge.on ? 1.0f : 0.55f;

    // Luminous rim: a thick gradient ring on top of the 3D fresnel edge, so
    // the badge reads at a glance and feeds the bloom with a real ring.
    PushSoftBadgeRing(out, stage, badge.world, R * 1.01f, cin.halo,
                      nodeMix * (badge.on ? 0.26f : 0.13f),
                      screenR * 0.16f, dpr, 72);
    PushBadgeCircle(out, stage, badge.world, R * 1.01f,
                    C(badge.on ? cin.core : cin.ember,
                      nodeMix * (badge.on ? 0.55f : 0.30f)),
                    std::max(1.0f * dpr, screenR * 0.018f), 96);
    PushBadgeCircle(out, stage, badge.world, R * 1.13f,
                    C(cin.accent, nodeMix * (badge.on ? 0.20f : 0.12f)),
                    0.7f * dpr, 96);

    if (badge.on)
    {
        const float breath = 0.5f + 0.5f
            * std::sin(sceneTime * 2.2f
                       + static_cast<float>(badge.deviceIndex) * 1.1f);
        PushGlow(out.glows, center, screenR * (1.22f + 0.26f * breath),
                 C(cin.core, nodeMix * (0.16f + 0.10f * breath)));
        PushGlow(out.glows, center, screenR * 0.54f,
                 C(palette.sparkleCore, nodeMix * 0.24f));
        PushSprite(out.sprites, center,
                   C(palette.sparkleCore, nodeMix * 0.62f),
                   std::max(1.6f * dpr, screenR * 0.09f));
    }
    else
    {
        // Off is an ember, not a hole: three coal points breathe slowly.
        PushBadgeCircle(out, stage, badge.world, R * 0.58f,
                        C(cin.ember, nodeMix * 0.16f),
                        0.8f * dpr, 32);
        for (int k = 0; k < 3; ++k)
        {
            const float angle = kTau * static_cast<float>(k) / 3.0f
                + sceneTime * 0.20f;
            const float rr = R * (0.34f + 0.10f * static_cast<float>(k));
            const glm::vec3 world{
                badge.world.x + std::cos(angle) * rr,
                badge.world.y + std::sin(angle) * rr,
                badge.world.z};
            const StageProjector::Point projected =
                stage(world.x, world.y, world.z);
            const float pulse = 0.5f + 0.5f
                * std::sin(sceneTime * 0.8f + static_cast<float>(k) * 2.1f
                           + static_cast<float>(badge.deviceIndex));
            PushGlow(out.glows, projected.screen,
                     std::max(3.0f * dpr, screenR * 0.22f),
                     C(cin.ember, nodeMix * (0.08f + 0.10f * pulse)));
            PushSprite(out.sprites, projected.screen,
                       C(cin.ember, nodeMix * (0.18f + 0.16f * pulse)),
                       std::max(1.1f * dpr, screenR * 0.06f));
        }
    }

    if (badge.sweepAngle > 0.001f)
    {
        const float sweep = std::min(badge.sweepAngle, kTau);
        const float start = -kCinematicPi * 0.5f;
        PushSoftBadgeArc(out, stage, badge.world, R * 1.34f, start, sweep,
                         cin.halo, nodeMix * 0.38f * active,
                         width * 3.4f, dpr, 96);
        // The core stroke has to be at least a couple of half-resolution
        // bloom pixels wide; a hairline crosses the bright threshold as a
        // dotted line and the bloom pass turns it into a torn flame edge.
        PushBadgeArc(out, stage, badge.world, R * 1.34f, start, sweep,
                     C(cin.core, nodeMix * 1.0f * active),
                     2.4f * dpr, 96);
        const float tipAngle = start + sweep;
        const glm::vec2 tip = ProjectWorld(
            stage,
            {badge.world.x + std::cos(tipAngle) * R * 1.34f,
             badge.world.y + std::sin(tipAngle) * R * 1.34f,
             badge.world.z});
        PushGlow(out.glows, tip, screenR * 0.26f,
                 C(palette.sparkleCore, nodeMix * 0.35f * active));
        PushSprite(out.sprites, tip,
                   C(palette.sparkleCore, nodeMix * 0.90f * active),
                   std::max(1.4f * dpr, screenR * 0.065f));
    }

    if (badge.temperatureLevel >= 0.0f)
    {
        const float level = std::clamp(badge.temperatureLevel, 0.0f, 1.0f);
        const glm::vec3 cool(110.0f, 180.0f, 255.0f);
        const glm::vec3 warm(255.0f, 150.0f, 70.0f);
        const glm::vec3 thermo = glm::mix(cool, warm, level);
        PushBadgeCircle(out, stage, badge.world, R * 1.30f,
                        C(cin.accent, nodeMix * 0.32f),
                        1.0f * dpr, 96);
        const float start = -kCinematicPi * 0.5f;
        const float span = kTau * level;
        PushSoftBadgeArc(out, stage, badge.world, R * 1.30f, start, span,
                         thermo, nodeMix * 0.40f * active,
                         width * 3.4f, dpr, 96);
        PushBadgeArc(out, stage, badge.world, R * 1.30f, start, span,
                     C(thermo, nodeMix * 1.0f * active),
                     2.4f * dpr, 96);
        const float tipAngle = start + span;
        const glm::vec2 tip = ProjectWorld(
            stage,
            {badge.world.x + std::cos(tipAngle) * R * 1.30f,
             badge.world.y + std::sin(tipAngle) * R * 1.30f,
             badge.world.z});
        PushGlow(out.glows, tip, screenR * 0.30f,
                 C(thermo, nodeMix * 0.48f * active));
        PushSprite(out.sprites, tip,
                   C(thermo, nodeMix * 1.0f * active),
                   std::max(1.6f * dpr, screenR * 0.075f));
        for (int tick = 0; tick <= 8; ++tick)
        {
            const float angle = start
                + kTau * static_cast<float>(tick) / 8.0f;
            const glm::vec2 inner = ProjectWorld(
                stage,
                {badge.world.x + std::cos(angle) * R * 1.36f,
                 badge.world.y + std::sin(angle) * R * 1.36f,
                 badge.world.z});
            const glm::vec2 outer = ProjectWorld(
                stage,
                {badge.world.x + std::cos(angle) * R
                        * (tick % 2 == 0 ? 1.50f : 1.44f),
                 badge.world.y + std::sin(angle) * R
                        * (tick % 2 == 0 ? 1.50f : 1.44f),
                 badge.world.z});
            PushLine(out.lines, inner, outer,
                     C(cin.accent, nodeMix * 0.30f * active),
                     0.7f * dpr);
        }
    }

    if (badge.bladeGap > 0.0f)
    {
        // Eight aperture blades. Open pulls the inner edge outward and leaves
        // a clean hole; closed lets the blades reach the centre.
        const float gap = std::clamp(badge.bladeGap, 0.0f, 1.0f);
        const float inner = R * (0.18f + 0.55f * gap);
        const float bladeWidth = width * 1.5f * active;
        for (int k = 0; k < 8; ++k)
        {
            const float angle = kTau * static_cast<float>(k) / 8.0f
                + sceneTime * 0.15f;
            // Each blade leans along the tangent, so the set reads as a
            // camera iris rather than a wagon wheel.
            const float outerAngle = angle + 0.30f;
            const float trailingAngle = angle + 0.62f;
            const glm::vec2 innerPoint = ProjectWorld(
                stage,
                {badge.world.x + std::cos(angle) * inner,
                 badge.world.y + std::sin(angle) * inner,
                 badge.world.z});
            const glm::vec2 outerPoint = ProjectWorld(
                stage,
                {badge.world.x + std::cos(outerAngle) * R * 0.98f,
                 badge.world.y + std::sin(outerAngle) * R * 0.98f,
                 badge.world.z});
            const glm::vec2 trailingPoint = ProjectWorld(
                stage,
                {badge.world.x + std::cos(trailingAngle) * R * 0.98f,
                 badge.world.y + std::sin(trailingAngle) * R * 0.98f,
                 badge.world.z});
            PushLine(out.lines, innerPoint, outerPoint,
                     C(cin.core, nodeMix * 0.85f * active),
                     bladeWidth);
            PushLine(out.lines, outerPoint, trailingPoint,
                     C(cin.core, nodeMix * 0.45f * active),
                     bladeWidth * 0.65f);
            PushSprite(out.sprites, innerPoint,
                       C(cin.halo, nodeMix * 0.55f * active),
                       std::max(1.2f * dpr, screenR * 0.045f));
        }
        PushBadgeCircle(out, stage, badge.world, inner,
                        C(cin.halo, nodeMix * 0.32f * active),
                        1.0f * dpr, 64);
    }

    if (badge.on && glyph == DeviceGlyph::Generic
        && badge.sweepAngle <= 0.001f && badge.temperatureLevel < 0.0f
        && badge.bladeGap <= 0.0f)
    {
        const float spin = sceneTime * 0.55f;
        for (int arc = 0; arc < 2; ++arc)
        {
            PushBadgeArc(out, stage, badge.world, R * 1.28f,
                         spin + kCinematicPi * static_cast<float>(arc),
                         1.7f, C(cin.core, nodeMix * 0.55f),
                         1.2f * dpr, 32);
        }
    }
}

void PushHubOverlay(FrameGeometry& out,
                    const StageProjector& stage,
                    const BadgeNode3D& hub,
                    float sceneTime,
                    float mix,
                    float dpr,
                    const Palette& palette,
                    const CinematicPalette& cin)
{
    const glm::vec2 center = ProjectWorld(stage, hub.world);
    const float screenR = ScreenRadius(stage, hub.world, hub.radius);
    PushGlow(out.glows, center, screenR * 2.0f,
             C(cin.core, mix * 0.28f));
    PushGlow(out.glows, center, screenR * 0.85f,
             C(palette.sparkleCore, mix * 0.30f));
    PushBadgeCircle(out, stage, hub.world, hub.radius * 1.92f,
                    C(cin.accent, mix * 0.13f), 0.9f * dpr, 64);

    // Mini-orb language: three counter-rotating broken rings.
    for (int ring = 0; ring < 3; ++ring)
    {
        const float radius = hub.radius * (1.10f + 0.20f
                                           * static_cast<float>(ring));
        const float speed = (ring % 2 == 0 ? 1.0f : -0.7f)
            * (0.22f + 0.06f * static_cast<float>(ring));
        const float base = sceneTime * speed
            + static_cast<float>(ring) * 0.9f;
        for (int arc = 0; arc < 3; ++arc)
        {
            PushBadgeArc(out, stage, hub.world, radius,
                         base + kTau * static_cast<float>(arc) / 3.0f, 1.35f,
                         C(ring == 0 ? cin.core : cin.halo,
                           mix * (0.62f - 0.10f * static_cast<float>(ring))),
                         std::max(1.4f * dpr, screenR * 0.03f), 48);
        }
    }

    const float pulse = 0.5f + 0.5f * std::sin(sceneTime * 1.6f);
    PushStarSprite(out.starSprites, center,
                   C(palette.sparkleCore, mix * (0.55f + 0.25f * pulse)),
                   std::max(5.0f * dpr, screenR * 0.30f), 1.0f);
    PushGlyphAt(out, "home", center, screenR * 0.42f,
                C(cin.core, mix * 0.88f),
                std::max(1.1f * dpr, screenR * 0.05f));
}

} // namespace
} // namespace

void PushDeviceConstellationScene2D(FrameGeometry& out,
                                    const FixedSceneSpec& spec,
                                    float mix,
                                    float time,
                                    float sceneTime,
                                    int width,
                                    int height,
                                    float dpr,
                                    const Palette& palette,
                                    const glm::vec3& accent,
                                    const TextAtlas& atlas);

void PushDeviceConstellationScene(FrameGeometry& out,
                                  const FixedSceneSpec& spec,
                                  float mix,
                                  float time,
                                  float sceneTime,
                                  int width,
                                  int height,
                                  float dpr,
                                  const Palette& palette,
                                  const glm::vec3& accent,
                                  const TextAtlas& atlas)
{
    (void)time;
    // An empty audit is not a blank stage: the hub and its orbital rings still
    // frame "the home" without inventing a single device.
    if (out.scene3d == nullptr)
    {
        // Pure-2D fallback: the phase-10 ring constellation, unchanged, so a
        // headless geometry caller still sees the same picture it used to.
        PushDeviceConstellationScene2D(out, spec, mix, time, sceneTime,
                                       width, height, dpr, palette, accent,
                                       atlas);
        return;
    }

    const CinematicPalette cin = CinematicPaletteFor(palette, accent);
    const CinematicCamera view = MakeCinematicCamera(width, height, sceneTime);
    const StageProjector& stage = view.stage;

    const std::size_t count = std::min(spec.devices.size(),
                                       kMaxCinematicConduits);
    const glm::vec3 hubWorld{0.0f, 0.12f, 0.0f};

    BadgeNode3D hub;
    hub.world = hubWorld;
    hub.radius = 0.30f;
    hub.deviceIndex = -1;
    hub.on = true;
    hub.spin = sceneTime * 0.10f;
    hub.opacity = mix * 0.80f;
    hub.color = cin.core;
    hub.rimColor = palette.sparkleCore;

    std::vector<BadgeNode3D> badges;
    std::vector<Conduit3D> conduits;
    badges.reserve(count + 1);
    conduits.reserve(count);
    badges.push_back(hub);

    for (std::size_t i = 0; i < count; ++i)
    {
        const FixedSceneDevice& device = spec.devices[i];
        const DeviceGlyph glyph = GlyphForKind(device.kind);
        const std::size_t index = i;

        BadgeNode3D badge;
        badge.world = DeviceConstellationNodeWorld(index);
        badge.radius = 0.19f
            + 0.014f * static_cast<float>(index % 3u);
        badge.deviceIndex = static_cast<int>(index);
        badge.on = device.on;
        badge.spin = sceneTime * (device.on ? 0.18f : 0.06f)
                * ((index % 2u) == 0u ? 1.0f : -1.0f)
            + 0.2f * static_cast<float>(index);
        badge.ember = !device.on;
        const float reveal = std::clamp(
            (sceneTime - DeviceIgnitionStart(index))
                / kCinematicRevealDuration,
            0.0f, 1.0f);
        badge.opacity = mix * reveal * (device.on ? 0.80f : 0.30f);
        badge.color = device.on ? cin.core : cin.ember;
        badge.rimColor = device.on
            ? glm::mix(accent, palette.sparkleCore, 0.72f)
            : glm::mix(cin.ember, palette.sparkleCore, 0.30f);

        const bool hasValue = device.hasValue;
        const bool percent = hasValue
            && device.unit.find('%') != std::string::npos;
        const bool celsius = hasValue
            && (device.unit.find("°C") != std::string::npos
                || device.unit.find("℃") != std::string::npos
                || device.unit.find("度") != std::string::npos);
        if (percent)
        {
            const float level = std::clamp(
                static_cast<float>(device.value) / 100.0f, 0.0f, 1.0f);
            badge.sweepAngle = level * kTau;
        }
        if (celsius)
        {
            badge.temperatureLevel = std::clamp(
                (static_cast<float>(device.value) - 10.0f) / 22.0f,
                0.0f, 1.0f);
        }
        if (glyph == DeviceGlyph::Curtain)
        {
            badge.bladeGap = device.on ? 0.72f : 0.16f;
        }
        badges.push_back(badge);

        Conduit3D conduit;
        conduit.start = hubWorld;
        conduit.end = badge.world;
        const glm::vec3 middle = (conduit.start + conduit.end) * 0.5f;
        const glm::vec3 lateral{
            -(conduit.end.z - conduit.start.z), 0.0f,
            conduit.end.x - conduit.start.x};
        const float lateralLength = glm::length(lateral);
        conduit.control = middle
            + glm::vec3(0.0f,
                        0.52f + 0.10f
                            * std::sin(static_cast<float>(index) * 1.7f),
                        0.0f)
            + (lateralLength > 1.0e-5f
                   ? lateral / lateralLength * 0.09f
                   : glm::vec3(0.0f));
        conduit.deviceIndex = static_cast<int>(index);
        conduit.beatTime = DeviceRevealComplete(index);
        conduit.period = kCinematicConduitPeriod;
        conduit.revealStart = DeviceIgnitionStart(index) - 0.12f;
        conduit.revealEnd = DeviceIgnitionStart(index) + 0.40f;
        conduit.width = 1.0f;
        conduits.push_back(conduit);
    }

    Frame3D& scene3d = *out.scene3d;

    // Baked 3D bodies, back to front. Only revealed badges emit a mesh.
    struct Visible
    {
        float depth;
        std::size_t badge;
    };
    std::vector<Visible> visible;
    visible.reserve(badges.size());
    for (std::size_t i = 0; i < badges.size(); ++i)
    {
        if (i > 0)
        {
            const float reveal = std::clamp(
                (sceneTime - DeviceIgnitionStart(i - 1))
                    / kCinematicRevealDuration,
                0.0f, 1.0f);
            if (reveal <= 0.001f)
            {
                continue;
            }
        }
        visible.push_back(
            {stage(badges[i].world.x, badges[i].world.y, badges[i].world.z)
                 .depth,
             i});
    }
    std::stable_sort(visible.begin(), visible.end(),
                     [](const Visible& a, const Visible& b)
                     { return a.depth > b.depth; });
    for (const Visible& item : visible)
    {
        const BadgeNode3D& badge = badges[item.badge];
        if (item.badge == 0)
        {
            PushHubCoreMesh(scene3d, view.camera, badge, palette);
            PushBadgeMesh(scene3d, view.camera, badge);
        }
        else
        {
            PushBadgeMesh(scene3d, view.camera, badge);
        }
    }

    PushCinematicAmbience(out, stage, mix, sceneTime, dpr, width, height,
                          palette, cin);

    FixedLabelPlacer placer(width, height, dpr);
    SeedFixedLabelPlacer(placer, out);
    for (const BadgeNode3D& badge : badges)
    {
        const float screenR = ScreenRadius(stage, badge.world, badge.radius);
        placer.ReserveCircle(ProjectWorld(stage, badge.world), screenR * 1.15f);
    }

    // Overlays, back to front so nearer badges win the additive stack.
    for (const Visible& item : visible)
    {
        const BadgeNode3D& badge = badges[item.badge];
        if (item.badge == 0)
        {
            PushHubOverlay(out, stage, badge, sceneTime, mix, dpr, palette,
                           cin);
            if (!spec.room.empty())
            {
                const float screenR =
                    ScreenRadius(stage, badge.world, badge.radius);
                const glm::vec2 anchor = ProjectWorld(stage, badge.world)
                    + glm::vec2(0.0f, -screenR - 18.0f * dpr);
                PushFixedLabel(out, atlas, placer, spec.room, anchor,
                               FixedLabelSide::Above, 0.4f, mix * 0.85f,
                               palette, accent);
            }
            continue;
        }

        const std::size_t index = static_cast<std::size_t>(item.badge - 1);
        const FixedSceneDevice& device = spec.devices[index];
        const DeviceGlyph glyph = GlyphForKind(device.kind);
        const float reveal = std::clamp(
            (sceneTime - DeviceIgnitionStart(index))
                / kCinematicRevealDuration,
            0.0f, 1.0f);
        const float nodeMix = mix * reveal;

        // Receiving glow: the badge flares as the energy pulse on its conduit
        // reaches it, which is exactly the voice beat for this device.
        const float pulseU = DeviceConduitPulseParameter(
            sceneTime, conduits[index].beatTime, conduits[index].period);
        const float edge = std::min(pulseU, 1.0f - pulseU);
        const float arrival = std::exp(-(edge / 0.055f) * (edge / 0.055f));
        if (device.on && arrival > 0.01f)
        {
            const glm::vec2 arrivalCenter =
                ProjectWorld(stage, badge.world);
            const float arrivalR =
                ScreenRadius(stage, badge.world, badge.radius);
            PushGlow(out.glows, arrivalCenter,
                     arrivalR * (1.35f + 0.25f * arrival),
                     C(cin.core, nodeMix * (0.06f + 0.28f * arrival)));
            PushStarSprite(out.starSprites, arrivalCenter,
                           C(palette.sparkleCore, nodeMix * 0.35f * arrival),
                           std::max(4.0f * dpr, arrivalR * 0.18f), 1.0f);
        }

        PushConduit(out, stage, conduits[index], device.on, sceneTime, mix,
                    dpr, palette, cin);
        PushIgnition(out, stage, badge, sceneTime, mix, dpr, palette, cin);
        PushBadgeStatus(out, stage, badge, glyph, sceneTime, mix, dpr, palette,
                        cin, nodeMix);

        const float screenR = ScreenRadius(stage, badge.world, badge.radius);
        const glm::vec2 center = ProjectWorld(stage, badge.world);
        PushGlyphAt(out, IconForGlyph(glyph), center, screenR * 0.42f,
                    C(device.on ? cin.core : cin.ember,
                      nodeMix * (device.on ? 0.92f : 0.40f)),
                    std::max(1.1f * dpr, screenR * 0.05f));

        std::string label = device.name;
        if (device.hasValue)
        {
            label += " ";
            label += FormatCompact(device.value);
            label += device.unit;
        }
        const glm::vec2 hubScreen = ProjectWorld(stage, hubWorld);
        glm::vec2 radial = center - hubScreen;
        const float radialLength = glm::length(radial);
        const glm::vec2 direction = radialLength > 0.001f
            ? radial / radialLength
            : glm::vec2(0.0f, -1.0f);
        const glm::vec2 anchor = center
            + direction * (screenR * 1.55f + 12.0f * dpr);
        // The slot follows the badge's bearing from the hub, so text sits
        // outward from the ring and never on top of the constellation.
        const FixedLabelSide side =
            std::fabs(direction.x) > std::fabs(direction.y)
            ? (direction.x > 0.0f ? FixedLabelSide::Right
                                  : FixedLabelSide::Left)
            : (direction.y > 0.0f ? FixedLabelSide::Below
                                  : FixedLabelSide::Above);
        PushFixedLabel(out, atlas, placer, label, anchor, side, 0.4f,
                       nodeMix, palette, accent);
    }

}

// Flat constellation fallback. Kept for callers without a true-3D sink; the
// renderer always takes the cinematic path above.

void PushDeviceConstellationScene2D(FrameGeometry& out,
                                  const FixedSceneSpec& spec,
                                  float mix,
                                  float time,
                                  float sceneTime,
                                  int width,
                                  int height,
                                  float dpr,
                                  const Palette& palette,
                                  const glm::vec3& accent,
                                  const TextAtlas& atlas)
{
    // Like the 3D path, an empty device list still draws the hub and the
    // orbital frame; only the badges are absent.
    const float unit = static_cast<float>(std::min(width, height));
    const glm::vec2 center(static_cast<float>(width) * 0.5f,
                           static_cast<float>(height) * 0.5f
                               + unit * 0.035f);
    const float orbitX = unit * 0.30f;
    const float orbitY = unit * 0.23f;
    const float nodeRing = std::max(15.0f * dpr, unit * 0.030f);
    const float hubRadius = std::max(12.0f * dpr, unit * 0.022f);
    const glm::vec3 core = glm::mix(accent, palette.sparkleCore, 0.45f);
    const std::size_t count = spec.devices.size();

    // A faint orbital field frames the constellation. It is not a floor or a
    // room; it only gives the nodes a shared frame.
    PushScreenEllipseArc(out, center, orbitX * 1.10f, orbitY * 1.14f,
                         0.0f, kTau, C(accent, mix * 0.10f), 0.8f * dpr, 96);
    PushScreenEllipseArc(out, center, orbitX * 0.58f, orbitY * 0.58f,
                         0.0f, kTau, C(accent, mix * 0.07f), 0.7f * dpr, 64);
    {
        // A free-running reference marker, independent of the reveal timeline.
        const float markerAngle = time * 0.25f;
        PushSprite(out.sprites,
                   center + glm::vec2(std::cos(markerAngle) * orbitX * 1.10f,
                                      std::sin(markerAngle) * orbitY * 1.14f),
                   C(palette.sparkleCore, mix * 0.30f), 1.5f * dpr);
    }

    // Hub: a home glyph marks "the whole home" without drawing one.
    PushScreenEllipseArc(out, center, hubRadius * 1.32f, hubRadius * 1.32f,
                         0.0f, kTau, C(accent, mix * 0.34f), 1.0f * dpr, 40);
    PushGlyphAt(out, "home", center, hubRadius, C(accent, mix * 0.55f),
                1.0f * dpr);
    if (!spec.room.empty())
    {
        FixedLabelPlacer placer(width, height, dpr);
        SeedFixedLabelPlacer(placer, out);
        PushFixedLabel(out, atlas, placer, spec.room,
                       center + glm::vec2(0.0f, hubRadius + 14.0f * dpr),
                       FixedLabelSide::Below, 0.35f, mix * 0.65f, palette,
                       accent);
    }

    FixedLabelPlacer placer(width, height, dpr);
    SeedFixedLabelPlacer(placer, out);
    for (std::size_t i = 0; i < count; ++i)
    {
        const FixedSceneDevice& device = spec.devices[i];
        const float index = static_cast<float>(i);
        // Deterministic voice sync: nodes appear in audit order, one stagger
        // apart, and reach full presence one reveal duration later. sceneTime
        // is seconds since the turn started, the same clock speech begins on.
        const float reveal = std::clamp(
            (sceneTime - DeviceIgnitionStart(i)) / kCinematicRevealDuration,
            0.0f, 1.0f);
        if (reveal <= 0.001f)
        {
            continue;
        }
        const float nodeMix = mix * reveal;
        const float t = count == 1
            ? 0.5f
            : static_cast<float>(i) / static_cast<float>(count - 1);
        const float angle = count == 1
            ? -1.5707963f
            : (-3.1415926f + 0.22f) + t * (3.1415926f - 0.44f);
        const glm::vec2 node = center
            + glm::vec2(std::cos(angle) * orbitX,
                        std::sin(angle) * orbitY);
        const glm::vec2 radial = node - center;
        const float radialLength = glm::length(radial);
        const glm::vec2 radialDir = radialLength > 0.001f
            ? radial / radialLength
            : glm::vec2(0.0f, -1.0f);
        const glm::vec2 control = center + radial * 0.55f
            + glm::vec2(-radialDir.y, radialDir.x) * unit * 0.035f;

        // Connector and a deterministic packet when the device is on.
        const int segments = 18;
        glm::vec2 previous = BezierPoint(center, control, node, 0.0f);
        for (int s = 1; s <= segments; ++s)
        {
            const float u = static_cast<float>(s)
                / static_cast<float>(segments);
            const glm::vec2 point =
                BezierPoint(center, control, node, u);
            PushLine(out.lines, previous, point,
                     C(accent, nodeMix * (device.on ? 0.26f : 0.12f)),
                     (device.on ? 1.0f : 0.7f) * dpr);
            previous = point;
        }
        if (device.on)
        {
            const float packet = std::fmod(
                sceneTime * 0.55f + index * 0.21f, 1.0f);
            const glm::vec2 at =
                BezierPoint(center, control, node, packet);
            PushGlow(out.glows, at, 5.0f * dpr,
                     C(core, nodeMix * 0.22f));
            PushSprite(out.sprites, at, C(palette.sparkleCore, nodeMix * 0.75f),
                       1.7f * dpr);
        }

        // Node ring: off is a hollow ring, on is a bloom plus a lit core.
        if (device.on)
        {
            PushGlow(out.glows, node, nodeRing * 1.9f,
                     C(core, nodeMix * 0.28f));
            PushGlowEllipse(out.glows, node, nodeRing * 0.95f,
                            nodeRing * 0.95f,
                            C(palette.sparkleCore, nodeMix * 0.16f));
        }
        PushScreenEllipseArc(out, node, nodeRing, nodeRing, 0.0f, kTau,
                             C(accent, nodeMix * (device.on ? 0.62f : 0.20f)),
                             (device.on ? 1.3f : 0.9f) * dpr, 48);
        if (i == 0)
        {
            // The first audited device is the answer's focus; one outer arc
            // marks it without moving any node.
            PushScreenEllipseArc(out, node, nodeRing * 1.32f,
                                 nodeRing * 1.32f, -0.6f, 1.2f,
                                 C(core, nodeMix * 0.55f), 1.4f * dpr, 24);
        }

        const DeviceGlyph glyph = GlyphForKind(device.kind);
        PushGlyphAt(out, IconForGlyph(glyph), node,
                    nodeRing * 0.56f,
                    C(device.on ? core : accent,
                      nodeMix * (device.on ? 0.88f : 0.30f)),
                    std::max(1.2f * dpr, nodeRing * 0.055f));

        const bool hasValue = device.hasValue;
        const bool percent = hasValue
            && device.unit.find('%') != std::string::npos;
        const bool celsius = hasValue
            && (device.unit.find("°C") != std::string::npos
                || device.unit.find("℃") != std::string::npos
                || device.unit.find("度") != std::string::npos);
        if (percent)
        {
            // Brightness is ring fill: 0..100 % maps to 0..2pi, starting up.
            const float level = std::clamp(
                static_cast<float>(device.value) / 100.0f, 0.0f, 1.0f);
            PushScreenEllipseArc(out, node, nodeRing * 1.20f,
                                 nodeRing * 1.20f, -1.5707963f,
                                 kTau * level,
                                 C(core, nodeMix * (device.on ? 0.92f : 0.25f)),
                                 2.6f * dpr, 48);
        }
        if (celsius)
        {
            // Temperature is a colour sweep plus a numeric dial: cool blue at
            // 10 C to warm orange at 32 C. The spoken value is not re-derived.
            const float level = std::clamp(
                (static_cast<float>(device.value) - 10.0f) / 22.0f,
                0.0f, 1.0f);
            const glm::vec3 cool(110.0f, 180.0f, 255.0f);
            const glm::vec3 warm(255.0f, 150.0f, 70.0f);
            const glm::vec3 thermo = glm::mix(cool, warm, level);
            PushScreenEllipseArc(out, node, nodeRing * 1.32f,
                                 nodeRing * 1.32f, 0.0f, kTau,
                                 C(thermo, nodeMix * 0.58f), 2.0f * dpr, 40);
            for (int tick = 0; tick <= 8; ++tick)
            {
                const float tickAngle = -2.3561945f
                    + static_cast<float>(tick) * 0.5890486f;
                const glm::vec2 dir(std::cos(tickAngle), std::sin(tickAngle));
                PushLine(out.lines,
                         node + dir * nodeRing * 1.38f,
                         node + dir * nodeRing * (tick % 2 == 0 ? 1.50f : 1.45f),
                         C(accent, nodeMix * 0.36f), 0.7f * dpr);
            }
            const float needleAngle = -2.3561945f + level * 4.7123890f;
            const glm::vec2 needle(std::cos(needleAngle),
                                   std::sin(needleAngle));
            PushLine(out.lines, node, node + needle * nodeRing * 1.42f,
                     C(thermo, nodeMix * 0.90f), 1.8f * dpr);
            PushSprite(out.sprites, node + needle * nodeRing * 1.42f,
                       C(thermo, nodeMix * 0.90f), 1.8f * dpr);
        }
        if (glyph == DeviceGlyph::Curtain)
        {
            // Aperture motif: two facing arcs. Open (on) leaves a wide gap;
            // closed panels almost meet.
            const float gap = (device.on ? 0.42f : 0.16f) * nodeRing;
            PushScreenEllipseArc(out, node + glm::vec2(-gap, 0.0f),
                                 nodeRing * 0.56f, nodeRing * 0.56f,
                                 -1.5707963f, 3.1415926f,
                                 C(core, nodeMix * 0.55f), 1.1f * dpr, 20);
            PushScreenEllipseArc(out, node + glm::vec2(gap, 0.0f),
                                 nodeRing * 0.56f, nodeRing * 0.56f,
                                 1.5707963f, 3.1415926f,
                                 C(core, nodeMix * 0.55f), 1.1f * dpr, 20);
        }

        std::string label = device.name;
        if (hasValue)
        {
            label += " ";
            label += FormatCompact(device.value);
            label += device.unit;
        }
        PushFixedLabel(out, atlas, placer, label,
                       node + glm::vec2(0.0f, nodeRing + 12.0f * dpr),
                       FixedLabelSide::Below, 0.4f, nodeMix, palette,
                       accent);
    }
}

} // namespace klina::hologram::detail
