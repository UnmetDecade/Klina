#pragma once

// KHSE Scene Document 1.0.
//
// The single declarative scene protocol for the holographic scene engine. A
// document says *what exists, where it is, how it moves and how the camera
// shows it*; it never carries renderer calls, shaders or executable code.
// Geometry is referenced by name (primitive / procedural / domain asset), so
// the same document can be validated headlessly and compiled on any backend.
//
// Conventions (see docs/khse/01-scene-schema.md):
//   * right-handed, Y up, forward is -Z;
//   * lengths in meters, angles in degrees, times in seconds;
//   * object transforms are local to the parent; identity when omitted;
//   * array order is not semantic except for keyframes (sorted by t);
//   * every reference must resolve; every unknown field is rejected.

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace klina::khse
{

inline constexpr char kSchemaName[] = "khse.scene";
inline constexpr char kSchemaVersion[] = "1.0";

// Budgets. The validator enforces them; the runtime may enforce tighter ones.
inline constexpr std::size_t kMaxDocumentBytes = 256u * 1024u;
// The desktop transport bounds the whole completed payload (reply, status and
// the nested document) at 64 KB, so the desktop parse limit for a payload is
// this and any larger presentation is dropped before it reaches the stage.
inline constexpr std::size_t kMaxPresentationPayloadBytes = 64u * 1024u;
inline constexpr std::size_t kMaxObjects = 256u;
inline constexpr std::size_t kMaxAnimations = 128u;
inline constexpr std::size_t kMaxKeyframes = 64u;
inline constexpr std::size_t kMaxAnnotations = 32u;
inline constexpr std::size_t kMaxCameraShots = 16u;
inline constexpr std::size_t kMaxTimelineEvents = 128u;
inline constexpr std::size_t kMaxEffects = 16u;
inline constexpr std::size_t kMaxParticlesPerEffect = 512u;
inline constexpr std::size_t kMaxParticleTotal = 2048u;
inline constexpr std::size_t kMaxEffectLinePoints = 64u;
inline constexpr std::size_t kMaxEffectLineTotalPoints = 1024u;
inline constexpr std::size_t kMaxGeometryParams = 16u;
// Inline geometry is a controlled exception to "large meshes live in assets".
// Converters use it for imported authoring data and edge-only line sets; the
// document byte budget still binds, and the runtime compile budget is higher.
inline constexpr std::size_t kMaxInlineVertices = 12000u;
inline constexpr std::size_t kMaxInlineTriangles = 24000u;
inline constexpr std::size_t kMaxInlineEdges = 36000u;
inline constexpr std::size_t kMaxTextBytes = 2048u;
inline constexpr std::size_t kMaxIdBytes = 128u;
inline constexpr float kMaxSceneSeconds = 600.0f;

// Stable diagnostic codes. Numeric values never change; new codes append.
enum class Code
{
    Ok = 0,
    MalformedJson,
    MissingField,
    WrongType,
    UnknownField,
    UnsupportedSchema,
    UnsupportedVersion,
    InvalidValue,
    DuplicateId,
    UnknownReference,
    HierarchyCycle,
    BudgetExceeded,
    InvalidColor,
    InvalidTimeRange,
    EmptyScene,
    UnsupportedStyle,
    UnsupportedAxis,
    // Advisory only, produced by the audit functions below; never by
    // Validate.
    LowContrast,
    StaticScene,
    ShortMotion,
    FloatingAnchor,
    UnlinkedLabel,
};

const char* CodeName(Code code);

struct Diagnostic
{
    Code code = Code::Ok;
    // JSON-pointer-like path, e.g. "/objects/3/geometry/primitive".
    std::string path;
    std::string message;
};

struct ValidationResult
{
    bool ok = false;
    std::vector<Diagnostic> diagnostics;

    bool Has(Code code) const;
};

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Transform
{
    Vec3 translation{};
    Vec3 rotationEulerDeg{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

enum class ObjectType
{
    Group,
    Mesh,
    Primitive,
    Joint,
    AnnotationAnchor,
};

enum class PrimitiveKind
{
    None,
    Box,
    Sphere,
    Cylinder,
    Cone,
    Torus,
    Capsule,
};

enum class JointType
{
    None,
    Revolute,
    Prismatic,
    Fixed,
};

enum class WireStyle
{
    Structural,
    Silhouette,
    Mesh,
};

struct GeometryRef
{
    // Exactly one source is set. A primitive owns its unit-space params; a
    // procedural mesh is a named deterministic builder; an asset is a vetted
    // domain mesh from the registry; an inline mesh carries exact positions
    // plus triangle indices and/or structural edges.
    PrimitiveKind primitive = PrimitiveKind::None;
    std::string procedural;
    std::string asset;
    std::vector<std::pair<std::string, double>> params;

    // Inline mesh. Positions are flat xyz triples in the object's local space;
    // indices are triples into positions; edges are index pairs. A mesh with
    // only edges is a valid line set (SEG / curves / technical diagrams).
    std::vector<Vec3> meshPositions;
    std::vector<uint32_t> meshIndices;
    std::vector<std::pair<uint32_t, uint32_t>> meshEdges;
    bool HasInlineMesh() const
    {
        return !meshPositions.empty() &&
               (!meshIndices.empty() || !meshEdges.empty());
    }
};

struct WireProfile
{
    WireStyle style = WireStyle::Structural;
    float density = 1.0f;
    bool hiddenEdges = false;
};

struct Joint
{
    JointType type = JointType::None;
    Vec3 axis{0.0f, 0.0f, 1.0f};
    // [min, max] in degrees (revolute) or meters (prismatic).
    float minValue = 0.0f;
    float maxValue = 0.0f;
};

// Object-level appearance. `wireframe` is the historical line-only body; the
// surface modes let one scene mix a shaded/transparent hero with line-only
// support structure instead of forcing one look on every object. Values of 0
// for opacity/emissive/glow mean "mode default" so a preset or the style can
// still supply the final number.
enum class AppearanceMode
{
    Wireframe,
    WireframeGlow,
    TransparentSurface,
    SurfaceWithEdges,
    Solid,
    ParticleRepresentation,
    Hybrid,
};

struct Appearance
{
    AppearanceMode mode = AppearanceMode::Wireframe;
    // Surface alpha (0 = mode default). Ignored by line-only modes.
    float opacity = 0.0f;
    // Self-luminous add-on (0 = mode default), feeds surface and bloom.
    float emissive = 0.0f;
    // Local line/glow multiplier (0 = inherit visual_style.glow_intensity).
    float glow = 0.0f;
};

struct Object
{
    std::string id;
    ObjectType type = ObjectType::Group;
    GeometryRef geometry;
    std::string parent;
    Transform transform;
    bool visible = true;
    WireProfile wire;
    Joint joint;
    std::string semanticRole;
    // Optional authoring/import metadata. `metadataJson` and `provenanceJson`
    // hold compact JSON objects exactly as validated; the renderer ignores
    // them, but patches must not silently drop what a converter recorded.
    std::string name;
    std::string fidelity;
    bool hasBounds = false;
    Vec3 boundsMin{0.0f, 0.0f, 0.0f};
    Vec3 boundsMax{0.0f, 0.0f, 0.0f};
    std::string metadataJson;
    std::string provenanceJson;
    // Per-object wire colour, sRGB #RRGGBB. 0 inherits visual_style.primary.
    unsigned int color = 0;
    Appearance appearance;
};

struct Scene
{
    std::string id;
    std::string title;
    std::string domain;
    float duration = 0.0f;
    bool loop = false;
};

// Scene backdrop. The legacy `background` string ("black" / "deep_blue")
// stays valid; the object form below adds gradients, a radial glow, a
// deterministic star field and a nebula wash. All colours are sRGB #RRGGBB.
struct Backdrop
{
    // False while only the legacy string form was given; the adapter then
    // derives a solid backdrop from `Environment::background`.
    bool enabled = false;
    // solid | gradient | starfield | nebula | atmosphere | grid | noise |
    // minimal. All non-solid modes share the gradient/glow/star/nebula
    // machinery and differ in which layers the shader enables by default.
    std::string mode = "solid";
    unsigned int topColor = 0x000000;
    unsigned int bottomColor = 0x000000;
    unsigned int glowColor = 0x000000;
    // Normalized stage position, (0,0) top-left, (1,1) bottom-right.
    float glowX = 0.5f;
    float glowY = 0.5f;
    // Glow radius as a fraction of the larger viewport edge.
    float glowSize = 0.62f;
    float glowStrength = 0.0f;
    float stars = 0.0f;
    float nebula = 0.0f;
    float vignette = 0.0f;
    // Slow layer drift (0 disables time motion). Star/nebula layers shift by
    // this fraction of a star cell per second, so parallax never re-seeds the
    // field: a fixed scene time renders the same sky.
    float parallax = 0.0f;
    // Technical reference grid / ground plane intensity.
    float grid = 0.0f;
    // Horizon haze band for atmosphere-style skies (0 disables).
    float haze = 0.0f;
};

struct Environment
{
    std::string background = "black";
    std::string worldScale = "meter";
    std::string upAxis = "Y";
    std::string forwardAxis = "-Z";
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    Backdrop backdrop;
};

// Scene lighting. The rasteriser has one directional key light plus a cheap
// per-material cool fill, so the schema exposes exactly that instead of
// pretending to support an arbitrary light list. `keyDirection` is the unit
// world-space vector pointing from the subject towards the key light (Y up,
// -Z forward). The direction is converted to view space per frame; a star in
// the scene still overrides it for the procedural planets, which are lit by
// the star's real position.
struct Lighting
{
    // False keeps the historical fixed key light byte for byte.
    bool enabled = false;
    Vec3 keyDirection{-0.52f, 0.74f, 0.42f};
    unsigned int keyColor = 0xF2F7FF;
    // Multiplier on the material's diffuse term (0.2-2.0).
    float intensity = 1.0f;
    // Multipliers on the per-material ambient and fill terms (0-2).
    float ambient = 1.0f;
    float fill = 1.0f;
};

struct VisualStyle
{
    std::string mode = "holographic_wireframe";
    // Named art direction. It is a seed for the palette/backdrop/post defaults,
    // never a restriction: explicit fields always win and "custom" means no
    // preset defaults were applied.
    std::string preset = "custom";
    // House defaults only: the blue / pale-blue family. The director chooses
    // the palette per scene and may replace any of these values; the engine
    // uses them just when the document leaves a colour out.
    unsigned int primaryColor = 0x39D8FF;
    unsigned int secondaryColor = 0x1688B8;
    unsigned int accentColor = 0xB7F3FF;
    float lineWidth = 1.2f;
    float glowIntensity = 0.22f;
    // Default alpha for objects whose appearance mode draws a surface but
    // omits an explicit opacity.
    float surfaceOpacity = 0.24f;
    // Scene-level post-process multipliers (1 = renderer default).
    float bloomStrength = 1.0f;
    float exposure = 1.0f;
    float dofStrength = 1.0f;
    bool showSurfaceFill = false;
    bool showTextures = false;
    bool showMaterialShading = false;
};

enum class ShotPreset
{
    Establishing,
    ThreeQuarter,
    SideFollow,
    CloseUp,
    OrbitDetail,
    Cutaway,
    TopDown,
    Custom,
};

enum class Easing
{
    Linear,
    EaseIn,
    EaseOut,
    EaseInOut,
    Step,
};

struct CameraShot
{
    std::string id;
    ShotPreset preset = ShotPreset::Establishing;
    Vec3 position{0.0f, 0.0f, 5.0f};
    Vec3 target{};
    Vec3 up{0.0f, 1.0f, 0.0f};
    float start = 0.0f;
    float end = 1.0f;
    float transitionSeconds = 0.8f;
    Easing transitionEasing = Easing::EaseInOut;
};

struct Camera
{
    std::string projection = "perspective";
    float fovDegrees = 42.0f;
    // Vertical world-space height for an orthographic camera. Ignored by a
    // perspective camera; the horizontal extent follows the viewport aspect.
    float orthoHeight = 4.0f;
    float nearPlane = 0.05f;
    float farPlane = 500.0f;
    // Deterministic auto framing. The adapter fits the visible subject's real
    // bounding box into the frame instead of trusting the authored distance,
    // while keeping the shot's direction. Close/cutaway/custom shots are
    // treated as manual and are never refitted; `autoFrame=false` locks every
    // shot. `frameMargin` > 1 leaves breathing room (1.35 ≈ 74% of the
    // limiting axis, about 40-45% subject area for a round body).
    bool autoFrame = true;
    float frameMargin = 1.35f;
    std::vector<CameraShot> shots;
};

enum class Property
{
    Translation,
    RotationEulerDeg,
    Scale,
    JointAngleDeg,
    JointOffset,
    Visibility,
};

struct KeyValue
{
    enum class Type
    {
        Number,
        Vec3,
        Bool,
    };
    Type type = Type::Number;
    double number = 0.0;
    Vec3 vec{};
    bool boolean = false;
};

struct Keyframe
{
    float t = 0.0f;
    KeyValue value;
};

enum class Interpolation
{
    Step,
    Linear,
    EaseInOut,
    Cubic,
};

struct Animation
{
    std::string id;
    std::string target;
    Property property = Property::Translation;
    float start = 0.0f;
    float end = 0.0f;
    bool loop = false;
    Interpolation interpolation = Interpolation::Linear;
    std::vector<Keyframe> keyframes;
};

struct AnnotationAnchor
{
    std::string object;
    Vec3 point{};
    Vec3 offset{};
    bool hasPoint = false;
};

struct Annotation
{
    std::string id;
    std::string text;
    AnnotationAnchor anchor;
    float size = 16.0f;
    float maxWidth = 240.0f;
    unsigned int color = 0x000000; // 0 = pure white text
    float start = 0.0f;
    float end = 0.0f;
    int priority = 5;
    bool avoid = true;
    // Annotation Manager. `type` is semantic
    // (scene_title, object_label, component_label, physical_label,
    // data_label, phase_label, annotation_note); `placement` selects the
    // stable-layout strategy (world_anchored, fixed_screen,
    // screen_anchored_with_leader, world_billboard); `screenPosition` is the
    // normalized layout slot for the screen-anchored modes; `leader` names
    // the routing (none, straight, elbow, curve). Defaults keep every older
    // document on the original world-anchored label behaviour.
    std::string type = "object_label";
    std::string placement = "world_anchored";
    bool hasScreenPosition = false;
    float screenX = 0.5f;
    float screenY = 0.5f;
    std::string leader = "straight";
};

enum class TimelineEventKind
{
    CameraShot,
    AnnotationVisible,
    Pause,
    Speed,
};

struct TimelineEvent
{
    float time = 0.0f;
    TimelineEventKind kind = TimelineEventKind::CameraShot;
    std::string target;
    double value = 0.0;
};

// --- Decorative effects ----------------------------------------------------
// Effects are deterministic: they depend only on scene time, the documented
// parameters and an integer seed, never on wall-clock time or a random
// source. They are decorative — they never define geometry the viewer must
// measure — so the renderer may drop them without changing scene semantics.

enum class EffectType
{
    Particles,
    Lines,
};

enum class EmitterShape
{
    Point,
    Box,
    Sphere,
};

// A looping particle emitter. Each of `count` particles is phase-offset by a
// hash of (seed, index); at scene time t a particle's age is
//   fmod(t - start + phase * lifetime, lifetime).
// It is born inside the emitter volume, travels along `direction` with
// `spread` randomness, is curved by `gravity` and damped by `drag`.
struct ParticleEffect
{
    // Semantic family. It only seeds defaults (sprite cell, alpha ceiling,
    // turbulence); every explicit field below still wins. Families:
    // ambient_dust | star_particles | energy_particles | flow_particles |
    // exhaust_particles | spark_particles | impact_particles |
    // micro_particles | trail_particles | field_particles.
    std::string kind = "energy_particles";
    EmitterShape shape = EmitterShape::Point;
    Vec3 center{};
    // Half extents of the birth box (shape = box).
    Vec3 size{0.1f, 0.1f, 0.1f};
    // Birth ball radius (shape = sphere).
    float radius = 0.2f;
    int count = 32;
    float lifetime = 1.5f;
    float speed = 0.5f;
    // 0 = perfectly collimated, 1 = full sphere around `direction`.
    float spread = 0.4f;
    // Lateral wander in metres per second of age; keeps smoke and dust from
    // looking like ruled lines without introducing a random source.
    float turbulence = 0.0f;
    Vec3 direction{0.0f, 1.0f, 0.0f};
    Vec3 gravity{0.0f, 0.0f, 0.0f};
    float drag = 0.0f;
    // Point diameter in logical pixels at birth / death.
    float sizeStart = 5.0f;
    float sizeEnd = 1.0f;
    unsigned int colorStart = 0xFFFFFF;
    unsigned int colorEnd = 0xFFFFFF;
    float alpha = 1.0f;
    int cell = 0; // particle atlas column: 0 twinkle, 1 flare, 2 glow
    int seed = 1;
};

// A world-space polyline. `flowSpeed` (meters/second) moves a brightness
// wave along the line; 0 leaves it uniformly lit.
struct LineEffect
{
    // Semantic family: silhouette | structural | technical | motion_path |
    // force_vector | flow_line | connection | scan_line | beam | leader.
    // It seeds width/glow/dash/arrow defaults; explicit fields win.
    std::string style = "structural";
    std::vector<Vec3> points;
    unsigned int color = 0xFFFFFF;
    float width = 2.0f; // logical pixels
    float glow = 0.5f;  // 0..1, wider fainter passes
    float alpha = 1.0f; // 0..1 global weight
    // Dash length in meters along the polyline (0 = solid).
    float dash = 0.0f;
    bool closed = false;
    // A camera-facing arrowhead at the last point (force vectors, motion).
    bool arrow = false;
    float flowSpeed = 0.0f;
    float flowPeriod = 1.0f; // meters between repeated highlights
};

struct Effect
{
    std::string id;
    EffectType type = EffectType::Particles;
    std::string parent;
    float start = 0.0f;
    float end = 0.0f; // 0 = scene duration, resolved by the validator
    ParticleEffect particles;
    LineEffect lines;
};

struct Document
{
    Scene scene;
    Environment environment;
    Lighting lighting;
    VisualStyle style;
    Camera camera;
    std::vector<Object> objects;
    std::vector<Animation> animations;
    std::vector<Annotation> annotations;
    std::vector<Effect> effects;
    std::vector<TimelineEvent> timeline;
};

struct ValidateOptions
{
    std::size_t maxBytes = kMaxDocumentBytes;
    bool requireCameraShot = true;
    bool requireVisibleGeometry = true;
};

// Parses and validates a complete document. On success `out` (when given) is
// fully populated. On failure `out` may hold partial data and must be
// discarded. Diagnostics never exceed 32 entries and are ordered by document
// traversal.
ValidationResult Validate(const std::string& jsonText,
                          Document* out = nullptr,
                          const ValidateOptions& options = {});

// Non-failing readability audit. Returns one diagnostic per object whose
// effective colour is too close to the backdrop it sits against (or whose
// surface is nearly invisible over it). Validation never fails on these: they
// are art-direction advice for the brain and for visual QA, not protocol
// errors. An empty result means every coloured object clears the threshold.
std::vector<Diagnostic> AuditVisualContrast(const Document& document);

// Non-failing scene-direction audit. Codifies the quality rules the
// presentation prompt states (real motion for the whole scene, labels tied to
// real geometry) as measurable document facts, so the brain gets mechanical
// fixes from validate_scene instead of a new prompt sentence per mistake.
// Produces, per document:
//   * StaticScene    - duration > 1 s and no animation can move anything
//                      (no animations, or every one has < 2 keyframes);
//   * ShortMotion    - the longest non-looping animation ends well before the
//                      scene does, so the last stretch renders frozen;
//   * FloatingAnchor - a non-fixed_screen label is anchored to a bare world
//                      point, with no object under it (screen-pinned titles
//                      and notes are exempt);
//   * UnlinkedLabel  - a part label (object/component/physical/phase) is
//                      pinned with placement fixed_screen, which draws no
//                      leader to the part it names.
// Never rejects a document; an empty result means the scene performs.
std::vector<Diagnostic> AuditSceneDirection(const Document& document);

} // namespace klina::khse
