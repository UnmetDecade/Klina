#pragma once

// Internal building blocks of the hologram renderer.
//
// The public surface is HologramRenderer.h; everything in detail/ is shared
// between the renderer's implementation files and is not product API.
//
// Layering (each file only depends on SceneJson/SceneText and Palette):
//   Geometry.cpp       value types, deterministic math, draw primitives
//   DotText.cpp        5x7 dot-matrix text fallback
//   Hud.cpp            corner indicators and presentation signals
//   OrbScene.cpp       procedural data for the orb, built once at startup
//   OrbFrame.cpp       per-frame orb geometry from that data
//   SceneStage.cpp     shared world stage camera and floor
//   Scene3D.cpp        true-3D frame helpers and the geometry camera
//   Mesh.cpp           .obj loading used by shipped assets
//   TextAtlas.cpp      CJK text atlas, wrapping and layout
//   Sha256.cpp / AssetRegistry.cpp  content packs and integrity
//   Renderer.cpp       GL pipeline, bloom and the public entry points
//
// Scenes are published display bundles hosted by the web display backend; the
// renderer only draws the orb, the native home-device stage and the HUD.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "frontend/hologram/HologramRenderer.h"
#include "frontend/hologram/detail/AssetRegistry.h"
#include "frontend/hologram/detail/Scene3D.h"
#include "frontend/hologram/detail/TextAtlas.h"

namespace klina::hologram::detail
{

constexpr float kTau = 6.28318530717959f;

struct Vec3
{
    float x;
    float y;
    float z;
};

struct Star
{
    float x;
    float y;
    float r;
    float a;
    float p;
};

struct Particle
{
    Vec3 p;
    float sz;
    float phase;
    float speed;
    float kind;
};

struct Circuit
{
    std::vector<Vec3> pts;
    float phase;
    float w;
    float bright;
};

struct Arc
{
    float lat;
    float start;
    float span;
    float rad;
    float phase;
    float w;
};

struct Fragment
{
    Vec3 p;
    float w;
    float h;
    float rot;
    float phase;
    float type;
};

// One vertex shared by points, ribbons and glow quads. The unused fields stay
// zero, which keeps a single layout (and a single vertex shader) for all three.
struct UiVertex
{
    glm::vec2 position;
    glm::vec4 color;
    float size;
    float edge;
    glm::vec2 local;
    // Positive view-space distance for a depth-aware particle. Zero marks
    // everything else (HUD strokes, text quads, mesh tints): those must keep
    // their alpha even when additive 3D content sits behind them. The fragment
    // shaders only sample the 3D depth texture for vertices with a positive
    // value, so a plain 2D canvas never pays for soft particles.
    float viewDepth = 0.0f;
};

struct Scene
{
    std::vector<Star> stars;
    std::vector<Particle> particles;
    std::vector<Circuit> circuits;
    std::vector<Arc> arcs;
    std::vector<Fragment> fragments;
};

// Screen-space region that attached labels must avoid. Renderers that emit
// solid volumes or orbit rings register their projection here before any label
// in the same frame is placed; otherwise a "38.4万km" tag can land straight on
// the Moon it is measuring.
struct LabelObstacle
{
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
};

// One solid body projected into the frame, recorded by the renderers that draw
// it. The vertex buffers cannot say "these two spheres cover each other", and
// one frame cannot say whether anything moves; the frame-time audit reads these
// records to answer both. Centres and radii are in the same logical-pixel space
// as LabelObstacle.
struct BodyRecord
{
    std::string name;   // attached label text; empty when the body is unlabelled
    glm::vec2 center{0.0f};
    float radius = 0.0f;
    // View-space depth and the authored radius in the same units as the body's
    // `at`. Two discs can overlap on screen while their spheres are metres
    // apart along the view axis; that is correct occlusion, not bodies piling
    // up, and the audit needs both numbers to tell the two apart.
    float depth = 0.0f;
    float worldRadius = 0.0f;
    bool star = false;  // a light source, not a lit planet
    // A planet-like surface: textured, procedural or an explicit surface. The
    // motion check only applies to scenes that mean to show celestial bodies;
    // a static diagram of untextured spheres is allowed to hold still.
    bool celestial = false;
};

struct FrameGeometry
{
    std::vector<UiVertex> sprites;
    // Textured point sprites from the particle atlas. `local.x` selects the
    // atlas cell; they are kept apart from `sprites` so the renderer can draw
    // them with one sampler instead of splitting the procedural point batch.
    std::vector<UiVertex> starSprites;
    std::vector<UiVertex> lines;
    std::vector<UiVertex> softLines;
    std::vector<UiVertex> glows;
    std::vector<TextVertex> texts;
    // Screen-space keep-outs for LabelPlacer, filled by renderers that draw
    // solid 3D bodies or orbit rings. They survive AppendGeometry so a label in
    // a later layer still avoids an earlier layer's volume.
    std::vector<LabelObstacle> labelObstacles;
    // Reserved rectangles of labels already placed in this frame. Layers draw
    // into separate FrameGeometry buffers, so without this a later layer's
    // label pass would happily cover an earlier layer's tag (Earth's name and
    // its distance value, for example). Merged by AppendGeometry.
    std::vector<LabelObstacle> labelBoxes;
    // Text of each placed label, in the same order as labelBoxes. The frame is
    // not rendered from this; the deterministic geometry-QC pass reads it to
    // check that every numeric readout carries a unit. Kept parallel to
    // labelBoxes and merged with the geometry.
    std::vector<std::string> labelTexts;
    // Every string that reached PushText, including HUD panel text that is not
    // an attached label (chart titles, bar values, axis names). Used as the
    // drawn-text evidence for preview checks; not a layout keep-out list.
    std::vector<std::string> textLabels;
    // Solid bodies drawn in this frame, for the geometric audit. See BodyRecord.
    std::vector<BodyRecord> bodies;

    // Sink for the true-3D channel. Renderers that own volume push here as
    // well as (or instead of) the 2D buffers above. Null means "this frame has
    // no 3D target"; every writer guards on it, so headless geometry does not
    // need a GL context.
    Frame3D* scene3d = nullptr;

    void Clear()
    {
        sprites.clear();
        starSprites.clear();
        lines.clear();
        softLines.clear();
        glows.clear();
        texts.clear();
        labelObstacles.clear();
        labelBoxes.clear();
        labelTexts.clear();
        textLabels.clear();
        bodies.clear();
    }
};

// Deterministic counterpart of Math.random() so every run and screenshot is
// reproducible.
inline double Rand(double seed)
{
    const double x = std::sin(seed * 127.1 + 311.7) * 43758.5453123;
    return x - std::floor(x);
}

inline float R(double seed)
{
    return static_cast<float>(Rand(seed));
}

inline float RndDet(int i, float a, float b)
{
    const double x = std::sin(i * 127.1 + 9.2) * 43758.5453;
    const double f = x - std::floor(x);
    return a + static_cast<float>(f) * (b - a);
}

struct Rng
{
    double seed;

    explicit Rng(double start)
        : seed(start)
    {
    }

    float Next()
    {
        seed += 1.0;
        return R(seed);
    }

    float Range(float a, float b)
    {
        return a + (b - a) * Next();
    }
};

// Canvas composites in sRGB while the scene target is linear. Additively
// blending linear color * pow(a, 2.2) and then applying the 1/2.2 gamma in the
// output pass reproduces the canvas result of adding color * a (the gamma and
// the exponent cancel), so the alpha is converted here as well as the color.
inline glm::vec4 Color(float r, float g, float b, float a)
{
    return glm::vec4(std::pow(r / 255.0f, 2.2f),
                     std::pow(g / 255.0f, 2.2f),
                     std::pow(b / 255.0f, 2.2f),
                     std::pow(std::max(a, 0.0f), 2.2f));
}

// Palette colors are authored in sRGB bytes like every literal they replaced.
inline glm::vec4 C(const glm::vec3& srgb, float a)
{
    return Color(srgb.r, srgb.g, srgb.b, a);
}

inline glm::vec3 Lrgb(const glm::vec3& srgb)
{
    return glm::vec3(Color(srgb.r, srgb.g, srgb.b, 1.0f));
}

// Same hand-written projection as the HTML: two rotations followed by a soft
// perspective divide. Output is in framebuffer pixels with a top-left origin,
// matching the canvas convention.
struct Projected
{
    glm::vec2 screen;
    float z;
    float s;
};

struct Projector
{
    float cosY;
    float sinY;
    float cosX;
    float sinX;
    float rollCos = 1.0f;
    float rollSin = 0.0f;
    glm::vec2 center;
    float radius;

    Projected operator()(const Vec3& p, float scale = 1.0f) const
    {
        const float x = p.x * cosY - p.z * sinY;
        const float z = p.x * sinY + p.z * cosY;
        const float y = p.y * cosX - z * sinX;
        const float zz = p.y * sinX + z * cosX;
        const float perspective = 3.4f / (3.4f - zz * 0.55f);

        const float ox = x * radius * scale * perspective;
        const float oy = y * radius * scale * perspective;

        // A slow camera roll makes the whole hologram feel like a tilted
        // cinematic object rather than a flat UI widget.
        return {{center.x + ox * rollCos - oy * rollSin,
                 center.y + ox * rollSin + oy * rollCos},
                zz,
                perspective};
    }
};

// A fixed, slightly tilted camera for the diorama. It is deliberately separate
// from the spherical projector: a city should stay upright while the orb spins.
struct StageProjector
{
    glm::vec2 ground;
    float scale;
    float cosYaw;
    float sinYaw;
    // How much of the stage's depth is visible. The default is the low,
    // near-horizontal camera the city diorama uses; the answer motives raise
    // it so floor plans and stacked plates read as surfaces instead of edges.
    float depthScale = 0.26f;
    // Geometry layers share their world with the true-3D channel. The soft
    // positive part below was added to remove a kink at rz = 0 for the 2D-only
    // dioramas; a 3D perspective camera cannot reproduce it, so geometry
    // stages use the linear depth and the two projections stay identical.
    bool linearDepth = false;

    struct Point
    {
        glm::vec2 screen;
        float depth;
        // Projection scale at this point: 1.0 on the camera's reference
        // plane, larger toward the viewer. Particles and HUD ticks multiply
        // their world radius by it so near objects really are larger.
        float s;
    };

    Point operator()(float x, float y, float z) const
    {
        const float rx = x * cosYaw - z * sinYaw;
        const float rz = x * sinYaw + z * cosYaw;
        // Smooth positive part instead of max(rz, 0). A hard clamp puts a
        // corner in the perspective at rz = 0, which is exactly the left and
        // right extremes of every floor ring, so the rings showed a visible
        // kink there. The softened version has a continuous derivative and is
        // within a hundredth of the old scale for everything off the horizon.
        constexpr float kSoftDepth = 0.18f;
        const float softDepth =
            0.5f * (rz + std::sqrt(rz * rz + kSoftDepth * kSoftDepth))
            - 0.5f * kSoftDepth;
        const float depth = linearDepth ? rz : softDepth;
        const float perspective = 1.0f / (1.0f + depth * 0.22f);
        return {{ground.x + rx * scale * perspective,
                 ground.y - (y * 0.94f + rz * depthScale) * scale * perspective},
                rz,
                perspective};
    }
};

// --- One 3D world for every answer scene --------------------------------
// The weather diorama and the content primitives share the same XZ ground
// plane and the same perspective divide. Only the pitch and the framing
// distance differ, so a chart, a timeline and a city read as objects in one
// world rather than as different applications. `groundFraction` is where
// world (0,0,0) lands on screen; `depthScale` is the camera pitch (bigger
// sees more floor).
//
// `yawRate` is only for ambient decoration. Answer content (charts,
// instruments, timelines, maps, plots, the room/file motifs) passes 0 and
// keeps the authored yaw: a chart is read, not orbited, and because the old
// rate was multiplied by the frame clock its framing depended on app uptime —
// the same answer could land edge-on after a few minutes. The weather
// diorama and the particle backdrops may still drift, since they are scenery
// rather than data.
StageProjector MakeWorldStage(int width,
                              int height,
                              float time,
                              float yawOffset,
                              float scaleFactor,
                              float groundFraction = 0.82f,
                              float depthScale = 0.46f,
                              float yawRate = 0.035f);

// Lit ground reference: a soft pool of light, concentric perspective rings,
// a ticked bezel, radial spokes and one slow sweeping arc. Every ring is a
// real circle in the world's XZ plane, so the ellipse comes from the camera.
void PushWorldFloor(FrameGeometry& out,
                    const StageProjector& stage,
                    float mix,
                    float time,
                    float dpr,
                    const Palette& palette,
                    const glm::vec3& accent,
                    float extent);

// --- Primitive assembly ----------------------------------------------------
// Content root for runtime assets (models, fonts): KLINA_ASSETS_DIR wins, then
// KLINA_CONTENT_DIR, then the in-tree default.
std::string ContentRoot();
void TransformGeometry(FrameGeometry& geometry,
                       const glm::vec2& origin,
                       const glm::vec2& target,
                       float scale);
void AppendGeometry(FrameGeometry& target, FrameGeometry& source);
void PushSprite(std::vector<UiVertex>& sprites,
                const glm::vec2& position,
                const glm::vec4& color,
                float size,
                float viewDepth = 0.0f);
// Textured point sprite from the particle atlas. `cell` selects the atlas
// column (0 twinkle, 1 flare, 2 soft glow). The vertex colour tints the white
// sprite, so one atlas serves every palette. If the atlas fails to load the
// renderer falls back to the procedural round point sprite.
void PushStarSprite(std::vector<UiVertex>& starSprites,
                    const glm::vec2& position,
                    const glm::vec4& color,
                    float size,
                    float cell,
                    float viewDepth = 0.0f);
void PushLine(std::vector<UiVertex>& lines,
              const glm::vec2& a,
              const glm::vec2& b,
              const glm::vec4& color,
              float width,
              float viewDepth = 0.0f);
// 5x7 dot-matrix headline for ASCII runs the font atlas cannot cover.
void PushDotText(FrameGeometry& out,
                 const std::string& text,
                 const glm::vec2& origin,
                 float pixel,
                 const glm::vec4& color);
// Flat additive triangle, used to give a mesh face a faint surface tint. It
// shares the line buffer because both are drawn as GL_TRIANGLES.
void PushTriangle(std::vector<UiVertex>& lines,
                  const glm::vec2& a,
                  const glm::vec2& b,
                  const glm::vec2& c,
                  const glm::vec4& color);
// Screen-space elliptical arc, used for instrument rings and glyphs.
void PushScreenEllipseArc(FrameGeometry& out,
                          const glm::vec2& center,
                          float radiusX,
                          float radiusY,
                          float start,
                          float span,
                          const glm::vec4& color,
                          float width,
                          int segments);
void PushGlowEllipse(std::vector<UiVertex>& glows,
                     const glm::vec2& center,
                     float radiusX,
                     float radiusY,
                     const glm::vec4& color,
                     float viewDepth = 0.0f);
void PushGlow(std::vector<UiVertex>& glows,
              const glm::vec2& center,
              float radius,
              const glm::vec4& color,
              float viewDepth = 0.0f);
void PushShadowedLine(std::vector<UiVertex>& lines,
                      std::vector<UiVertex>& softLines,
                      const glm::vec2& a,
                      const glm::vec2& b,
                      const glm::vec4& color,
                      float width,
                      const glm::vec3& shadowRgb,
                      float shadowAlpha,
                      float blur,
                      float dpr);

// --- Celestial style: the JARVIS body ---------------------------------------
// One quantified recipe for every planet, moon and star in the product. The
// numbers are measured from the approved solar-system reference
// (docs/screenshots/scenes/v13_routing_turn05_solar_ambient_t2.5.png) and are
// expressed as multiples of the body's projected disc radius, so the same
// recipe reads identically at 720p and 1440p. A body drawn any other way (a
// textured mesh at system scale, an orbit stroke thicker than its planets)
// breaks the style; renderers that draw celestial bodies call
// PushCelestialOrb instead of composing their own layers.
//
//   layer              size      alpha   role
//   halo               3.40 r    0.10    the body's reach in the dark
//   inner glow         1.42 r    0.26    near-field bloom
//   core sprite        0.92 r    0.94    the lit disc (diameter; whitened 16%)
//   rim ring           0.94 r    0.42    identity hue, keeps a red Mars red
//   lit edge arc       0.98 r    0.20    52% of the rim, sunward side
//   ring (Saturn)      2.15 r    0.30    outer ring, 0.62 vertical squash
//   ring inner         1.78 r    0.16
// A star replaces the disc with a corona: 3.60/1.90/1.05 r glows, a 0.62 r
// diameter core, twelve rays and two slow arcs.
inline constexpr float kCelestialHaloRadius = 3.40f;
inline constexpr float kCelestialHaloAlpha = 0.10f;
inline constexpr float kCelestialInnerRadius = 1.42f;
inline constexpr float kCelestialInnerAlpha = 0.26f;
inline constexpr float kCelestialCoreDiameter = 0.92f;
inline constexpr float kCelestialCoreAlpha = 0.94f;
inline constexpr float kCelestialCoreWhiten = 0.16f;
inline constexpr float kCelestialRimRadius = 0.94f;
inline constexpr float kCelestialRimAlpha = 0.42f;
inline constexpr float kCelestialRimWidth = 1.2f;   // x dpr
inline constexpr float kCelestialRingRadius = 2.15f;
inline constexpr float kCelestialRingSquash = 0.62f;
inline constexpr float kCelestialRingAlpha = 0.30f;
// Below this projected radius a body is an orb, not a mesh. 0.055 of the
// frame's short side is ~79 px at 1440p: a wide solar-system shot keeps every
// planet as the golden's luminous orb, while a hero body in a close-up (a
// planet filling a third of the frame or more) still gets its textured sphere.
// The reference look is the orb, so the mesh is the exception, not the default.
inline constexpr float kCelestialOrbCutoff = 0.055f;
// A body never shrinks below this fraction of the frame's short side. An orb
// smaller than ~12 px is a pixel, not a planet: the eye loses it and the
// scene's identity goes with it. A star gets a larger floor because it is the
// light the scene is built around (~37 px at 1440p).
inline constexpr float kCelestialMinBodyRadius = 0.008f;
inline constexpr float kCelestialMinStarRadius = 0.026f;
// Orbits and rings are the ground the bodies stand on. They are drawn at this
// fraction of the content brightness - a hairline, never a stroke that
// competes with a planet (the approved reference sits near 0.11 alpha).
inline constexpr float kOrbitBrightness = 0.10f;

// Identity palette for the eight planets plus the Moon and Sun, matched
// against a texture name ("planets:earth"), a label ("火星") or an asset name.
// `known` is false when the text names no body the palette knows, in which
// case the caller's own colour stands. Saturn carries `ring`.
struct CelestialLook
{
    glm::vec3 color{1.0f};
    bool known = false;
    bool ring = false;
    bool star = false;   // the Sun: drawn with the corona recipe
};
CelestialLook MatchCelestialBody(const std::string& text);

struct CelestialOrb
{
    glm::vec2 center{0.0f};
    float radius = 1.0f;     // projected disc radius, framebuffer pixels
    glm::vec3 color{1.0f};   // sRGB identity hue
    bool star = false;
    bool ring = false;
    float depth = 0.0f;      // view depth, so the 2D pass sorts the halo
    float time = 0.0f;       // scene seconds; turns the corona and rings
};

void PushCelestialOrb(FrameGeometry& out,
                      const CelestialOrb& orb,
                      const Palette& palette,
                      const glm::vec3& accent,
                      float mix,
                      float dpr);

// --- HUD -------------------------------------------------------------------
void PushBeacon(FrameGeometry& out,
                float time,
                float listenMix,
                int widthPx,
                int heightPx,
                float dpr,
                const Palette& palette);
void PushVoiceSynapse(FrameGeometry& out,
                      float time,
                      float mix,
                      int widthPx,
                      int heightPx,
                      float dpr,
                      const Palette& palette);
void PushPresentationSignal(FrameGeometry& out,
                            float time,
                            float activityMix,
                            float errorMix,
                            const glm::vec2& center,
                            float radius,
                            float dpr,
                            const Palette& palette);

// --- Mesh assets -----------------------------------------------------------
// A triangle mesh read from an .obj file. The 2D hologram treatment shades
// with flat facets, so `normal` stays the geometric face normal; the per-corner
// normal indices and smoothing group are kept for the true-3D channel, which
// honours authored normals and hard edges. `vt` texture coordinates are kept
// for the true-3D asset channel; the 2D fallback still ignores them.
struct MeshTriangle
{
    int a = 0;
    int b = 0;
    int c = 0;
    glm::vec3 normal{0.0f};
    // Authored `vn` index per corner, -1 when the face omitted one.
    int normalIndex[3] = {-1, -1, -1};
    // Authored `vt` index per corner, -1 when the face omitted one.
    int texCoordIndex[3] = {-1, -1, -1};
    // OBJ `s` group; 0 means smoothing off (flat).
    int smoothGroup = 0;
};

struct MeshEdge
{
    int a = 0;
    int b = 0;
    int faceA = -1;
    int faceB = -1;
};

struct Mesh
{
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals; // authored `vn`, parallel to normalIndex
    std::vector<glm::vec2> texCoords; // authored `vt`
    std::vector<MeshTriangle> triangles;
    std::vector<MeshEdge> edges;
    bool hasAuthoredNormals = false;
    // True only when every triangle corner carries a valid `vt` index; a
    // partially annotated file falls back to deterministic planar UVs.
    bool hasTexCoords = false;
    bool hasSmoothingGroups = false;
    bool loaded = false;
};

// Where a mesh sits in the stage's space. Meshes are authored Y-up with their
// base at y = 0, so placement is scale, then yaw, then offset.
struct MeshPlacement
{
    glm::vec3 offset{0.0f};
    float yaw = 0.0f;
    float scale = 1.0f;
};

struct MeshStyle
{
    glm::vec3 accent{0.55f, 0.78f, 1.0f};
    float mix = 1.0f;
    float dpr = 1.0f;
    float fill = 0.26f;      // face tint alpha, before gamma conversion
    float edge = 0.80f;      // structural edge alpha
    float edgeWidth = 1.0f;  // pixels before dpr
    float highlight = 0.0f;  // 0..1, brightens a powered device
};

// Parses any .obj by absolute path under the shared asset budget. No caching:
// AssetRegistry owns the shared cache, while --asset-check wants an
// independent parse. On failure the returned Mesh is unloaded (no partial
// geometry is exposed) and `error`, when given, receives a structured reason.
Mesh LoadObjMesh(const std::string& path,
                 const AssetLimits& limits = AssetLimits{},
                 std::string* error = nullptr);
// Converts parsed OBJ data into a render-ready indexed mesh for the true-3D
// channel. Normal selection, in priority order: authored `vn`; otherwise OBJ
// `s` smoothing groups; otherwise 60-degree adjacency clusters. Vertices are
// duplicated wherever corners disagree, so hard edges survive. `flatShading`
// forces one geometric normal per triangle corner (the old faceted look).
// Exact position-triple duplicates (doubled shells such as the astronaut's
// head) are collapsed to their first occurrence: the channel is unculled and
// blends additively, so a duplicated coplanar face would shade twice. The 2D
// mesh keeps every face. Deterministic: the same Mesh always yields identical
// vertices and indices.
//
// `withTexCoords` asks for usable UVs on the result. Authored `vt` is used
// when every corner has one; otherwise each vertex gets a deterministic
// axis-planar projection chosen from its dominant normal axis. Untextured
// draws leave the flag false, so their output is byte-identical to the
// pre-texture builder.
std::shared_ptr<const MeshResource3D> BuildRenderMesh3D(
    const Mesh& mesh,
    bool flatShading = false,
    bool withTexCoords = false);
// Legacy entry point kept while built-in scenes migrate. It resolves
// "kenney:<name>" through AssetRegistry, so the same file and cache back both
// paths. A missing asset yields an empty mesh.
const Mesh& LoadMesh(const std::string& name);
void PushHologramMesh(FrameGeometry& out,
                      const StageProjector& stage,
                      const Mesh& mesh,
                      const MeshPlacement& placement,
                      const MeshStyle& style);

// --- Orb world -------------------------------------------------------------
void BuildStars(std::vector<Star>& stars, int width, int height);
void BuildScene(Scene& scene);
void PushStars(const Scene& scene,
               const Palette& palette,
               float time,
               float dpr,
               FrameGeometry& out);
void BuildFrame(const Scene& scene,
                const Projector& project,
                const Palette& palette,
                float time,
                float speed,
                float pulse,
                float thinkMix,
                float speakMix,
                float audioLevel,
                const glm::vec2& center,
                float radius,
                float dpr,
                const HologramEffects& effects,
                FrameGeometry& out);

// --- Output ----------------------------------------------------------------
void SaveBmp(const std::string& path, int width, int height,
             const std::vector<unsigned char>& rgb);

} // namespace klina::hologram::detail
