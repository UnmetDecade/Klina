#pragma once

// KHSE scene runtime.
//
// Compiles a validated Document into renderer-neutral meshes, structural edge
// sets and annotation anchors, and evaluates poses, joints, animation tracks
// and the camera at a given scene time. No GL, no renderer types: the
// renderer converts CompiledScene to Frame3D.
//
// Determinism: compiling the same Document twice yields byte-identical
// vertex/index/edge buffers. Arrays are produced in document order and edge
// sets are deduplicated by (min index, max index).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "frontend/khse/KhseDocument.h"
#include "frontend/khse/KhseMath.h"

namespace klina::khse
{

// --- geometry --------------------------------------------------------------
struct MeshData
{
    std::vector<Vec3> vertices;
    std::vector<uint32_t> indices;             // triangles
    std::vector<std::pair<uint32_t, uint32_t>> structuralEdges;

    void Clear();
};

inline constexpr std::size_t kMaxCompiledVertices = 200000u;
inline constexpr std::size_t kMaxCompiledTriangles = 400000u;
inline constexpr std::size_t kMaxCompiledEdges = 200000u;

// A procedural builder receives the documented params and returns a mesh in
// unit space (the object transform scales it). Returning false sets error.
using ProceduralBuilder = std::function<bool(
    const std::vector<std::pair<std::string, double>>& params, MeshData& out,
    std::string& error)>;

class GeometryRegistry
{
public:
    void RegisterProcedural(std::string name, ProceduralBuilder builder);
    void RegisterAsset(std::string name, MeshData mesh);

    const ProceduralBuilder* FindProcedural(const std::string& name) const;
    const MeshData* FindAsset(const std::string& name) const;

private:
    std::vector<std::pair<std::string, ProceduralBuilder>> procedurals_;
    std::vector<std::pair<std::string, MeshData>> assets_;
};

const GeometryRegistry& DefaultGeometryRegistry();

// Builds one of the six primitives. Params are unit-space numbers; unknown
// param names and out-of-range values fail explicitly. Structural edges are
// deduplicated and classified by the shape's feature curves.
bool BuildPrimitiveMesh(
    PrimitiveKind kind, const std::vector<std::pair<std::string, double>>& params,
    MeshData& out, std::string& error);

// --- compiled scene --------------------------------------------------------
struct CompiledPart
{
    std::string id;
    std::size_t objectIndex = 0;
    std::string parent;
    std::string semanticRole;
    ObjectType type = ObjectType::Mesh;
    PrimitiveKind primitive = PrimitiveKind::None;
    Transform local;          // static TRS; animation is evaluated per frame
    Joint joint;
    WireProfile wire;
    MeshData mesh;
};

struct CompiledAnnotation
{
    std::string id;
    std::string text;
    std::size_t anchorObject = static_cast<std::size_t>(-1);
    bool hasPoint = false;
    Vec3 point;
    Vec3 offset;
    float size = 16.0f;
    float maxWidth = 240.0f;
    unsigned int color = 0x000000u;
    float start = 0.0f;
    float end = 0.0f;
    int priority = 5;
    bool avoid = true;
    std::string type = "object_label";
    std::string placement = "world_anchored";
    bool hasScreenPosition = false;
    float screenX = 0.5f;
    float screenY = 0.5f;
    std::string leader = "straight";
};

struct CompiledScene
{
    std::string id;
    std::string title;
    std::string domain;
    float duration = 0.0f;
    bool loop = false;
    Environment environment;
    VisualStyle style;
    Camera camera;
    std::vector<CompiledPart> parts;
    std::vector<CompiledAnnotation> annotations;
    std::size_t totalVertices = 0;
    std::size_t totalTriangles = 0;
    std::size_t totalEdges = 0;
};

struct CompileError
{
    std::string code;
    std::string message;
};

struct CompileResult
{
    bool ok = false;
    CompileError error;
    CompiledScene scene;
};

CompileResult Compile(
    const Document& document,
    const GeometryRegistry& registry = DefaultGeometryRegistry());

// --- evaluation ------------------------------------------------------------
struct Pose
{
    // Indexed by document object order. world[i] is the object's world
    // transform at the sampled time, including animated ancestors and joints.
    std::vector<Mat4> world;
    // Joint values by document object index (0 for non-joint objects).
    std::vector<float> jointAngleDeg;
    std::vector<float> jointOffset;
    // Effective visibility per object (0 hidden / 1 shown): the object's
    // static `visible` flag with any `visibility` keyframe applied, anded with
    // the parent's effective visibility so a hidden group hides its subtree.
    std::vector<unsigned char> visible;
};

// Samples every animation at `time` and resolves the hierarchy. Missing or
// empty tracks leave the documented value untouched. Errors are only possible
// for an invalid object graph (a parent cycle), which validation already
// rejects.
bool EvaluatePose(const Document& document, float time, Pose& out,
                  CompileError* error = nullptr);

struct CameraState
{
    Vec3 position;
    Vec3 target;
    Vec3 up{0.0f, 1.0f, 0.0f};
    Mat4 view;
    Mat4 projection;
    // Effective clip planes. Auto framing may widen the far plane so a subject
    // fitted far away still renders; consumers use these, not the authored
    // document values.
    float nearPlane = 0.05f;
    float farPlane = 500.0f;
    // Preset of the active shot. Auto framing reads it: close_up, cutaway and
    // custom are authored intent and are never refitted.
    ShotPreset shotPreset = ShotPreset::Establishing;
    // How much of the fitted distance to apply, in [0, 1]. One inside an
    // auto-frameable shot, zero inside an authored close-up. Across a cut the
    // weight ramps with the camera blend, so a transition between an authored
    // close-up and a staged shot cannot snap the camera in one frame.
    float autoFrameWeight = 1.0f;
};

// Selects the active camera shot, blends across the shot's transition and
// builds view/projection. `aspect` is width/height of the viewport.
bool EvaluateCamera(const Document& document, float time, float aspect,
                    CameraState& out, CompileError* error = nullptr);

// Deterministic auto framing. Fits the visible subject's real bounding box
// (compiled meshes under the current pose, annotations and backdrop roles
// excluded) into the frame while keeping the shot's direction. No-op when
// camera.auto_frame is false, the shot preset is close_up/cutaway/custom, or
// the scene has no geometry. Rewrites position/target/view/projection and
// widens near/far only enough to keep the subject inside the frustum.
void ApplyAutoFraming(const Document& document, const CompiledScene& scene,
                      const Pose& pose, float aspect, CameraState& camera);

// Bounding sphere of the framing subject under `pose`. Exposed for metrics and
// previews: `outCenter`/`outRadius` are valid only when the return is true.
bool SubjectBounds(const Document& document, const CompiledScene& scene,
                   const Pose& pose, Vec3& outCenter, float& outRadius);

// Deterministic Level-1 frame quality facts. Pure projection of the compiled
// scene through `camera`: no GL, no framebuffer, no heuristics. Coverage is the
// subject's projected bounding-box area over the viewport, so a scene type can
// be graded against its own threshold instead of one global number.
struct FrameMetrics
{
    bool hasSubject = false;
    // Fraction of the frame covered by the subject bbox (0..1).
    float subjectCoverage = 0.0f;
    // True when any subject vertex projects outside the viewport.
    bool subjectOffscreen = false;
    // True when the active shot (close_up/cutaway/custom) deliberately crops
    // the subject. Gates read this to allow authored framing rather than
    // treating every crop as a defect.
    bool authoredCrop = false;
    // Smallest visible part's larger projected dimension, in pixels. Catches
    // a detail that has effectively vanished at the current distance.
    float minPartPx = 0.0f;
    int visibleParts = 0;
    // Structural edges per megapixel of frame area.
    float lineDensity = 0.0f;
    // Camera planes are sane (0 < near < far) and every subject vertex is
    // between them.
    bool nearFarValid = true;
    // Mean/maximum screen-space label density inputs are reported separately
    // by the annotation layout; this struct stays geometry-only.
};

FrameMetrics MeasureFrame(const Document& document, const CompiledScene& scene,
                          const Pose& pose, const CameraState& camera,
                          int width, int height);

// World-space annotation anchor at `time`. Returns false when the anchor
// object is hidden; a point anchor is always valid.
bool EvaluateAnnotationWorld(const Document& document, const Pose& pose,
                             const Annotation& annotation, Vec3& out);

// --- playback --------------------------------------------------------------
// The document timeline is authored in scene seconds. Playback maps wall
// seconds (the application clock) onto that timeline, applying `speed` events
// (multiplier, clamped to 0.05..8) and `pause` events (a hold of `value` wall
// seconds at that scene time). Camera/annotation events do not affect timing.
// Pure and deterministic: the same document always yields the same schedule.

inline constexpr float kMinPlaybackSpeed = 0.05f;
inline constexpr float kMaxPlaybackSpeed = 8.0f;

struct PlaybackChunk
{
    float sceneStart = 0.0f;
    float sceneEnd = 0.0f;
    float wallStart = 0.0f;
    float wallLength = 0.0f;
    // 0 means a hold (pause event): wall time advances, scene time does not.
    float speed = 1.0f;
};

struct PlaybackSchedule
{
    std::vector<PlaybackChunk> chunks; // ordered, contiguous in wall time
    float wallDuration = 0.0f;         // one pass, pause time included
};

PlaybackSchedule BuildPlaybackSchedule(const Document& document);

// Wall seconds -> scene seconds (clamped to [0, duration]).
float SceneTimeAtWall(const PlaybackSchedule& schedule, float wallSeconds);

// Scene seconds -> the wall time at which that scene time is first reached.
float WallTimeAtScene(const PlaybackSchedule& schedule, float sceneSeconds);

// Interactive transport. `Advance` integrates wall time and honours the
// document's loop flag; `Pause`/`Resume`/`Seek`/`Step` are the UI actions.
// A paused clock ignores Advance (the scene freezes exactly where it was).
class PlaybackClock
{
public:
    void Reset();
    void SetPaused(bool paused);
    bool IsPaused() const { return paused_; }
    void Seek(const Document& document, float sceneSeconds);
    void Step(const Document& document, float sceneDeltaSeconds);
    // Returns the new scene time.
    float Advance(const Document& document, float wallDeltaSeconds);
    float SceneTime() const { return sceneTime_; }
    float WallTime() const { return static_cast<float>(wallTime_); }

private:
    double wallTime_ = 0.0;
    float sceneTime_ = 0.0f;
    bool paused_ = false;
};

} // namespace klina::khse
