#pragma once

// True-3D channel, parallel to FrameGeometry.
//
// FrameGeometry is the screen-space 2D canvas: every vertex already has a
// pixel position, and the scene is composited additively with no depth buffer.
// Frame3D is the other half of the renderer: world-space mesh instances and
// signed-distance volumes with their own camera, rendered through the engine's
// Camera/Shader/Mesh path into the same HDR target, with the depth buffer on.
//
// The 2D channel is unchanged and still overlays the 3D pass. A scene layer
// writes to FrameGeometry::scene3d when it has real volume and to FrameGeometry
// when it has a screen-space primitive; both sinks can be filled in one draw.
//
// The camera deliberately reproduces StageProjector exactly (after its
// linear-depth mode is enabled for geometry layers), so a 3D sphere lands on
// the same pixel as the 2D orbit point that shares its world coordinate.

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "engine/Renderer/Vertex.h"

namespace klina::hologram::detail
{

struct StageProjector;

struct Camera3D
{
    // World -> view. Includes the yaw, the StageProjector's vertical shear and
    // the engine Camera's look-at, so lighting can use view-space positions.
    glm::mat4 view{1.0f};
    // World -> clip, with the NDC correction that makes the projection match
    // the 2D StageProjector pixel for pixel.
    glm::mat4 viewProjection{1.0f};
    glm::vec3 eyeWorld{0.0f};
    // Clip planes of the projection that produced viewProjection. The depth
    // texture is window-space depth; the DOF/soft-particle shaders need these
    // exact values to linearize it back into view distance.
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
};

// Builds the true perspective camera that matches `stage` exactly. The stage
// must have linearDepth enabled; geometry layers do.
Camera3D MakeStageCamera3D(const StageProjector& stage, int width, int height);

// The neutral stage camera for ribbon primitives that carry no document
// camera of their own.
Camera3D MakeGeometryCamera3D(int width, int height);

// Which structural wireframe a mesh resource describes. The KHSE wireframe
// renderer turns this into silhouette/feature/structural polylines instead of
// drawing triangle edges, so a sphere reads as a globe of rings rather than a
// dense triangulation. `None` means the resource has no wire profile and is
// only usable for depth occlusion.
enum class WireShape
{
    None,
    Sphere,
    Box,
    Cylinder,
    Cone,
    // Draw the resource's explicit `edges` instead of a
    // shape-derived feature set. Used for procedural/asset meshes and the
    // torus/capsule primitives, whose topology the analytic shapes do not
    // describe.
    Edges,
};

// Immutable CPU mesh. Shared between frames; the renderer uploads one GPU Mesh
// per resource and reuses it for every instance.
struct MeshResource3D
{
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    WireShape wireShape = WireShape::None;
    // Optional explicit structural edges (index pairs into `vertices`). Only
    // read when wireShape is Edges; empty for the shape-derived resources.
    std::vector<std::pair<uint32_t, uint32_t>> edges;
};

// Unit sphere generated once per process (32 longitudes x 16 latitude bands,
// 561 vertices, 1024 triangles). Deterministic: no randomness, no clock.
const std::shared_ptr<const MeshResource3D>& UnitSphereResource3D();

// Unit cube [-1,1]^3 used as the SDF bounding volume.
const std::shared_ptr<const MeshResource3D>& UnitCubeResource3D();

// Unit box [-1,1]^3 with one flat normal per face (24 vertices). Unlike
// UnitCubeResource3D, whose corner normals exist only to seed an SDF march,
// this is a lit solid: charts and the integral recipe scale it into bars and
// rectangles that shade like bodies instead of flat screen-space prisms.
const std::shared_ptr<const MeshResource3D>& UnitBoxResource3D();

// Unit cylinder along +Y: radius 1, y in [-1, 1], flat caps (28 segments).
// Mechanisms are built from it — shafts, connecting rods, pistons, wheels,
// engine nacelles — so a new prototype costs one matrix per part, not a new
// mesh upload. Built once, deterministically.
const std::shared_ptr<const MeshResource3D>& UnitCylinderResource3D();

// The cinematic device badge. A unit-radius disc in the XY plane
// facing the stage camera, an outer torus edge, an inner guide ring and a
// broken tick ring. Built once, deterministically, and drawn per device with
// the hologram material; the state encodings (brightness arc, temperature
// ring, curtain aperture) are projected 2D overlays on top of it.
const std::shared_ptr<const MeshResource3D>& DeviceBadgeResource3D();

// The holographic material. Colors are linear RGB, matching the HDR target;
// opacity is the additive weight applied by the blender.
struct HologramMaterial3D
{
    glm::vec3 color{0.55f, 0.72f, 1.0f};
    glm::vec3 rimColor{0.82f, 0.92f, 1.0f};
    float opacity = 1.0f;
    float rimStrength = 0.95f;
    float rimPower = 2.2f;
    float diffuse = 0.34f;
    float ambient = 0.07f;
    float scanline = 0.32f;
    float glow = 0.6f;
    // Self-luminous add-on (a star, a beacon core). 0 keeps every existing
    // material shader-identical; values near 1 make the surface read as light
    // and feed the HDR bloom.
    float emissive = 0.0f;
    // Approximate specular response, not a PBR parameter set. 0 keeps every
    // existing material shader-identical; a machined part uses ~0.25 with a
    // tighter shininess, a matte planet ~0.03.
    float specular = 0.0f;
    float shininess = 24.0f;
    // Cheap cool fill from the shadow side. One key light leaves a solid body
    // a flat silhouette; a fill term at a fraction of the key restores the
    // unlit side without a second shadow-casting light. 0 keeps every
    // existing material shader-identical.
    float fillStrength = 0.0f;
};

struct MeshInstance3D
{
    Camera3D camera;
    std::shared_ptr<const MeshResource3D> mesh;
    glm::mat4 model{1.0f};
    glm::mat3 normalMatrix{1.0f};
    HologramMaterial3D material;
    // Optional albedo texture resolved from a texture pack. Empty means the
    // instance is untextured and the shader takes its pre-texture path.
    // `textureScale` multiplies authored UVs (atlas-space coordinates are
    // common); a missing/unreadable file at draw time also falls back to
    // untextured rather than failing the frame.
    std::string texturePath;
    float textureScale = 1.0f;
    // How much the palette material colour multiplies the sampled texture.
    // 1 keeps the historical hologram behaviour (texture * palette colour);
    // 0 leaves the map's own colours intact, for planets whose albedo is the
    // point. Vertices without a texture ignore this value entirely.
    float textureTint = 1.0f;
    // 0 = off. Otherwise a procedural albedo generated from the local UV in
    // the fragment shader, used for bodies without a catalogue albedo:
    // 1 rock (Mars, a moon), 2 gas giant (Jupiter's bands and storm), 3 ice
    // giant, 4 cloud deck (Venus), 5 star (granulation and limb darkening,
    // drawn as a source instead of a lit surface). Deterministic, no assets.
    int proceduralPlanet = 0;
    // KHSE per-instance wire density (0.4..1.6). 1.0 keeps the historical
    // look; BuildWireframePass3D multiplies the frame-wide density by this.
    float wireDensity = 1.0f;
    // Per-instance stroke width in logical pixels (0 = historical 1.25). The
    // scene uses it for a semantic hierarchy: a hero body, a casing and a
    // decorative orbit ring must not all carry the same stroke.
    float wireWidth = 0.0f;
    // Structural edges. In a wireframe frame (KHSE) every mesh is lines only:
    // its triangles exist solely as a depth occluder, and `drawEdges` says
    // whether the wire pass gives it a cage. `surfaceOpacity` is the alpha of
    // the lit surface pass, which only non-wireframe frames (the home scene's
    // badge bodies) ever run; `material.opacity` stays the edge weight.
    bool drawEdges = true;
    float surfaceOpacity = 1.0f;
    // Structural stroke colour. An unset instance strokes with the material
    // colour, which is right for a pure hologram line; a lit body needs its
    // outline to contrast with its own face, so a face-capable KHSE part sets
    // a darker tint here and keeps `material.color` for the surface.
    bool hasEdgeColor = false;
    glm::vec3 edgeColor{0.0f};
    // Depth-only occluder: writes the prepass depth that culls hidden edges
    // but never paints a face. KHSE wire-only parts use this; a surface part
    // writes depth by drawing itself in the prepass.
    bool depthOnly = false;
};


struct LineVertex3D
{
    glm::vec3 position{0.0f}; // world space
    glm::vec4 color{1.0f};    // linear RGB, alpha = additive weight
};

struct LineBatch3D
{
    Camera3D camera;
    std::vector<LineVertex3D> vertices; // GL_TRIANGLES, 6 per quad
    // Scene-adaptive depth treatment. The defaults are the historical stage
    // constants; a KHSE scene replaces them with a window around its real
    // subject so near parts of the body stay crisp while the far face recedes.
    // `fogStrength` tints toward the fog colour, `depthFade` additionally
    // attenuates alpha so additive far lines cannot pile up into a white
    // haze (fog alone only shifts hue, which additive blending keeps bright).
    float fogNear = 3.6f;
    float fogFar = 8.8f;
    float fogStrength = 0.22f;
    float depthFade = 0.0f;

    bool Empty() const { return vertices.empty(); }
};

// One frame's ribbon buffer ceiling. Curve and sphere sampling is already
// bounded by the KHSE compile budgets; this keeps a pathological document from
// growing the per-frame upload without limit. Geometry past the ceiling is
// dropped, which is deterministic because the append order is.
inline constexpr std::size_t kMaxLine3DVertices = 98304u;

// A screen-space particle produced by a KHSE effect. The renderer converts it
// to the existing textured point-sprite path, so particle effects get the same
// atlas, additive blending and soft-depth fade as the star field.
struct ParticleSprite3D
{
    glm::vec2 position{0.0f}; // framebuffer pixels, top-left origin
    glm::vec4 color{1.0f};    // linear RGB, alpha = additive weight
    float sizePx = 4.0f;
    float cell = 0.0f; // particle atlas column
    float viewDepth = 0.0f;
};

// Scene backdrop: a full-screen field drawn before the 3D channel. Colours are
// linear RGB (the document's sRGB is converted by the adapter); the glow centre
// is normalized with a top-left origin.
struct Backdrop3D
{
    bool enabled = false;
    std::string mode = "solid";
    glm::vec3 topColor{0.0f};
    glm::vec3 bottomColor{0.0f};
    glm::vec3 glowColor{0.0f};
    glm::vec2 glowCenter{0.5f, 0.5f};
    float glowSize = 0.62f;
    float glowStrength = 0.0f;
    float stars = 0.0f;
    float nebula = 0.0f;
    float vignette = 0.0f;
    float parallax = 0.0f;
    float grid = 0.0f;
    float haze = 0.0f;
};

// Scene-level post-process multipliers. 1 keeps the renderer's tuned
// defaults; values come from visual_style.bloom / dof.
struct PostProcess3D
{
    float bloomStrength = 1.0f;
    float dofStrength = 1.0f;
};

// How the mesh colour pass composites filled surfaces. Additive preserves the
// historical hologram look; Alpha is used by mixed KHSE scenes where a solid
// body must genuinely occlude what is behind it instead of adding light to it.
enum class SurfaceBlend3D
{
    Additive = 0,
    Alpha,
};

struct Frame3D
{
    std::vector<MeshInstance3D> meshes;
    LineBatch3D lines;
    std::vector<ParticleSprite3D> particles;
    Backdrop3D backdrop;
    PostProcess3D post;

    // KHSE wireframe mode. When set, the colour pass draws the line batch
    // (structural edges + annotations); meshes with `depthOnly` still feed the
    // depth prepass, so edges behind the body are correctly hidden, while
    // meshes with `surfaceOpacity` paint a lit face even in this mode. Scenes
    // opt in per frame.
    bool wireframe = false;
    // Additive by default (historical). Mixed solid/wire scenes set Alpha.
    SurfaceBlend3D surfaceBlend = SurfaceBlend3D::Additive;
    // View-space direction the key light comes from. The historical value sits
    // almost on the view axis, which flattens a body seen from the side; a
    // scene that wants form raises the light towards the top of the frame.
    glm::vec3 keyLight{-0.45f, 0.50f, 0.74f};
    // Linear key-light colour and multiplier. White at 1 keeps every scene
    // that does not author lighting byte-identical.
    glm::vec3 keyLightColor{1.0f};
    float keyLightIntensity = 1.0f;

    void Clear()
    {
        meshes.clear();
        lines.vertices.clear();
        particles.clear();
        backdrop = Backdrop3D{};
        post = PostProcess3D{};
        wireframe = false;
        surfaceBlend = SurfaceBlend3D::Additive;
        keyLight = glm::vec3(-0.45f, 0.50f, 0.74f);
        keyLightColor = glm::vec3(1.0f);
        keyLightIntensity = 1.0f;
    }

    bool Empty() const
    {
        return meshes.empty() && lines.vertices.empty() && particles.empty();
    }
};

// Expands `points` (a world-space polyline with per-vertex linear colour) into
// camera-facing ribbons and appends it to `frame.lines`. `widthPx` is measured
// in device pixels (multiply by dpr at the call site); `glow` (0..1) adds two
// wider, fainter passes; `closed` joins the last point back to the first.
// Deterministic: the expansion depends only on the camera, viewport and
// points. Budgeted: never allocates past kMaxLine3DVertices.
void PushWorldLine3D(Frame3D& frame,
                     const Camera3D& camera,
                     int width,
                     int height,
                     const std::vector<LineVertex3D>& points,
                     float widthPx,
                     float glow = 0.0f,
                     bool closed = false);

// KHSE wireframe: appends the structural edge set of a unit-space primitive
// transformed by `model`. Edges are generated from the resource's `wireShape`
// (sphere -> latitude/longitude rings plus a camera-facing silhouette ring,
// box -> 12 edges, cylinder -> rims plus generatrices), not from triangle
// edges, so the result is a readable hologram wireframe rather than a dense
// triangulation. The mesh itself must still be pushed as a depth-only occluder
// so hidden edges are removed by the depth prepass. `density` (0.4..1.6) scales
// the ring counts; `dpr` converts the device-pixel line width.
void PushWireInstance3D(Frame3D& frame,
                        const Camera3D& camera,
                        int width,
                        int height,
                        const MeshResource3D& mesh,
                        const glm::mat4& model,
                        const glm::vec3& srgb,
                        float mix,
                        float dpr,
                        float density = 1.0f);

// KHSE wireframe pass. When `frame.wireframe` is set, emits the structural
// edge set of every mesh instance using that instance's material colour and
// opacity. Call once after all scene layers have populated the frame and
// before the renderer draws it. The meshes remain for depth occlusion only.
void BuildWireframePass3D(Frame3D& frame,
                          int width,
                          int height,
                          float dpr,
                          float density = 1.0f);

// Appends one lit box to the true-3D channel. `halfExtents` are world-space
// half sizes; `yawRadians` rotates the box around +Y. Uses the shared
// UnitBoxResource3D, so dozens of bars cost no extra GPU uploads.
void PushLitBox3D(Frame3D& frame,
                  const Camera3D& camera,
                  const glm::vec3& center,
                  const glm::vec3& halfExtents,
                  float yawRadians,
                  const HologramMaterial3D& material);

// Depth fog for the true-3D channel. Distances are view-space units from the
// camera. The shaders mix toward `uFogColor` by fogStrength * smoothstep; the
// values are deliberately gentle so planets keep their albedo.
inline constexpr float kStageFogNear = 3.6f;
inline constexpr float kStageFogFar = 8.8f;
inline constexpr float kStageFogStrength = 0.22f;

// --- Deterministic celestial helpers ---------------------------------------
// Plain arithmetic shared by the renderer and the preview tool. No clock,
// no random source: the same arguments always produce the same result.

// Rotation of a body's albedo around its tilted polar axis. `spin` is seconds
// per revolution; zero (or negative) means no rotation. The result is wrapped
// to [0, 2pi) so long sessions do not lose float precision.
float BodySpinRadians(float time, float spin);

// Degrees to radians for the axial tilt. The renderer tilts around +Z; the
// spin then happens around the tilted local +Y.
float BodyTiltRadians(float tiltDegrees);

// T(world) * Rz(tilt) * Ry(spin) * S(radius). A zero spin/tilt reduces exactly
// to the plain translate*scale matrix, so untextured bodies stay
// byte-identical.
glm::mat4 BodyModelMatrix(const glm::vec3& world,
                          float radius,
                          float spinRadians,
                          float tiltRadians);

// The tint rule mirrored by the fragment shader:
//   albedo = texel * mix(vec3(1), color, tint)
// tint=1 is the old texture*palette result; tint=0 is the raw map colour.
glm::vec3 TintedAlbedo(const glm::vec3& texel,
                       const glm::vec3& color,
                       float tint);

// CPU reference for the rock branch of the procedural albedo: a pure function
// of the UV (no clock), so a fixed scene time stays reproducible. The draw
// path evaluates the same idea in the fragment shader; this copy keeps
// headless determinism without a GL context.
glm::vec3 ProceduralPlanetAlbedo(float u, float v);

struct OrbitPoint
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

// Position of an orbit traveller at scene time. The orbit is the same ellipse
// the polyline construct samples (radius in x, `eccentricity`, `inclination`
// degrees), and `time` is scene time in seconds; `period` is seconds per
// revolution. Deterministic: pure arithmetic.
OrbitPoint OrbitTravelerPoint(double radius,
                              double eccentricity,
                              double inclinationDegrees,
                              double period,
                              double time);

// --- Cinematic constellation maths -----------------------------------------
// Pure functions shared by the scene builder and the offline preview. The
// golden-angle layout depends only on the audit index, so the same answer
// always places the same device at the same world point.

inline constexpr std::size_t kMaxCinematicBadges = 9u; // 8 devices + hub
inline constexpr std::size_t kMaxCinematicConduits = 8u;
inline constexpr float kCinematicConduitPeriod = 2.4f;
// The voice cadence the device constellation uses: audit device i is
// mentioned at i * stagger, its badge finishes revealing one revealDuration
// later, and its ignition burst is over shortly after that.
inline constexpr float kCinematicDeviceStagger = 0.28f;
inline constexpr float kCinematicRevealDuration = 0.55f;
inline constexpr float kCinematicIgnitionDuration = 1.15f;

// World position of audit ordered device `index`. A golden-angle spiral on a
// tilted XZ ellipse: x/z from the angle, y lifted by a second incommensurate
// sine so the badges sit at different depths. Deterministic, no count needed.
glm::vec3 DeviceConstellationNodeWorld(std::size_t index);

// Turn-clock instant at which audit-ordered device `index` is mentioned and
// its ignition burst starts. Monotonic in `index`; no audio source required.
float DeviceIgnitionStart(std::size_t index);
// Instant at which the same device's badge has fully faded in and the energy
// pulse on its conduit is absorbed. Exactly one reveal duration after the
// mention, so the pulse arrival is locked to the voice beat.
float DeviceRevealComplete(std::size_t index);

// End of the authored device cadence: the instant the last audit badge is
// fully revealed. The animation maps a spoken-progress fraction onto it.
float DeviceCadenceEnd();

// Voice-locked staging clock for the constellation. With speech, progress
// 0..1 maps linearly onto the authored cadence 0..DeviceCadenceEnd(), so the
// devices ignite as they are mentioned instead of on the turn clock. Without
// speech the caller keeps sceneTime, which is the same authored cadence.
float DeviceVoiceCadenceTime(float speechProgress);

// Quadratic Bezier point on a conduit.
glm::vec3 DeviceConduitPoint(const glm::vec3& start,
                             const glm::vec3& control,
                             const glm::vec3& end,
                             float t);

// Pulse position along the conduit in [0, 1). 0 right after the pulse has been
// absorbed by the device (an arrival), then it travels back out to the hub and
// reaches 1 just before the next arrival. `beatTime` is the first arrival on
// the turn clock and `period` the seconds between arrivals.
float DeviceConduitPulseParameter(float sceneTime,
                                  float beatTime,
                                  float period);

// --- Holographic GLSL -------------------------------------------------------
// The material is a custom hologram shader, not the engine's PBR material:
// fresnel rim, scanlines, one upper-left light, palette colour, linear output.
// Kept here as source strings so the renderer can also generate the SDF
// fragment program at runtime without shipping model-authored shaders.
const char* HologramMeshVertexSource();
const char* HologramMeshFragmentSource();
const char* HologramSdfVertexSource();
// World-space ribbon program: per-vertex linear colour, depth-tested and
// additively blended against the same HDR target as the meshes. Fog is the
// same near/far tint the mesh material applies.
const char* HologramLineVertexSource();
const char* HologramLineFragmentSource();
// Document-driven scene backdrop: vertical gradient, radial glow, a
// deterministic star field and an fbm nebula wash. All colours arrive linear
// and the output is written straight into the HDR scene target.
const char* KhseBackdropVertexSource();
const char* KhseBackdropFragmentSource();
// `mapBody` is a validated GLSL expression over p.x/p.y/p.z produced by the
// scene compiler's shader module.
std::string HologramSdfFragmentSource(const std::string& mapBody);

} // namespace klina::hologram::detail
