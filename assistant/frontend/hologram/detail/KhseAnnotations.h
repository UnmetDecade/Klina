#pragma once

// KHSE text annotations.
//
// An annotation lives in the scene document as a world anchor plus a string.
// This module is the one place that turns that into screen-space text:
//
//   anchor object/point ─► world point (EvaluateAnnotationWorld)
//   world point         ─► framebuffer pixel (camera view * projection)
//   text                ─► TextRun (TextAtlas UTF-8 layout, CJK fallback)
//   label rectangle     ─► avoidance among labels, viewport clamping
//
// Everything here is a pure function of (document, time, viewport, metrics):
// no GL, no wall clock, no randomness. The renderer only draws the resulting
// runs; it never decides placement, so the same frame is reproducible in the
// preview tool and the MCP audit.
//
// Visibility has two independent inputs:
//   * the annotation's own [start, end) window, and
//   * timeline `annotation_visible` events (target = annotation id,
//     value > 0 shows, value <= 0 hides; the last event at or before the
//     sampled time wins; no event means shown).
// A hidden anchor object (or a hidden ancestor) suppresses the label and is
// reported through `onScreen == false`; it is not an error.

#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "frontend/hologram/detail/TextAtlas.h"
#include "frontend/khse/KhseDocument.h"
#include "frontend/khse/KhseRuntime.h"

namespace klina::hologram::detail
{

struct KhseAnnotationLayoutOptions
{
    // Framebuffer size and device pixel ratio, exactly like HologramFrame.
    int width = 1280;
    int height = 720;
    float dpr = 2.0f;
    // Logical pixels; multiplied by dpr internally.
    float gap = 10.0f;    // anchor -> label box
    float margin = 16.0f; // viewport keep-out
    // Label boxes never collide with each other, but they also must not sit
    // under the docked orb in the top-left corner of a KHSE frame.
    bool reserveDockCorner = true;
    // Wrapped annotations stop after this many lines (ellipsis beyond).
    int maxLines = 4;
    // Additional occupied rectangles in framebuffer pixels (x, y, w, h),
    // normally the projected subject (aircraft body, machine, planet) so a
    // label never covers the thing it explains. Callers build this with
    // KhseSubjectKeepOut().
    std::vector<glm::vec4> keepOut;
    // Exploration camera override. When set, anchors and leaders are projected
    // through this camera instead of the document's director shot, so labels
    // follow the object under the user's own view. The pose still comes from
    // scene time, so labels track animation. Leave null for the director.
    const khse::CameraState* camera = nullptr;
};

// One annotation's outcome. `items` in KhseAnnotationFrame stays aligned with
// Document::annotations (same index, same order), so an audit can name the
// document entry that failed to place.
struct KhseAnnotationStatus
{
    std::string id;
    // Inside its time window and not hidden by a timeline event.
    bool visible = false;
    // Anchor resolved, projected in front of the camera, and a label placed.
    // A hidden anchor or an anchor outside the frustum leaves this false.
    bool onScreen = false;
    // The world anchor projected inside the frustum this frame. A fixed
    // screen label is always anchor-valid (its screen slot is explicit).
    bool anchorValid = false;
    // The label box had to move to stay inside the viewport.
    bool clipped = false;
    // The placed box intersects another placed label. A box that could only be
    // put over the subject keep-out is NOT a label collision: it is reported
    // separately as `subjectOverlap`.
    bool overlapping = false;
    // The box sits on the projected subject (the caller's keep-out rectangle).
    // For a full-frame aircraft this can be unavoidable and is a composition
    // fact, not an overlap between two labels.
    bool subjectOverlap = false;
    // Code points the atlas could not draw (replacement boxes are still drawn).
    int missingGlyphs = 0;
    // In its time window but suppressed because no placement keeps the label
    // clear of higher-priority labels and core objects (P3 first, then P2).
    bool hiddenByPriority = false;
    // The box is in a relayout or leash transition this frame. Anchors move
    // under a settled box; `moving` is the exception, and callers may skip
    // stability checks on these frames.
    bool moving = false;
    glm::vec2 anchor{0.0f}; // framebuffer pixels, top-left origin
    // Where the leader lands: the named object's projected origin and radius,
    // which differs from `anchor` when the document offsets the label above the
    // body. The leader stops at `subjectRadius` from `subject` so it touches
    // the body's edge; a zero radius means "aim at the anchor point".
    glm::vec2 subject{0.0f};
    float subjectRadius = 0.0f;
    glm::vec4 rect{0.0f};   // x, y, width, height of the placed label box
};

// One routed leader segment in framebuffer pixels (top-left origin). A
// straight leader is one segment, an elbow two, a curve a short polyline;
// adjacent segments share endpoints so the renderer can draw each with
// PushLine and get one continuous line.
struct KhseAnnotationLeader
{
    glm::vec2 from{0.0f};
    glm::vec2 to{0.0f};
    glm::vec4 color{0.0f}; // linear colour, alpha already includes the fade
    float width = 1.0f;    // framebuffer pixels
};

struct KhseAnnotationFrame
{
    // Only the labels that should be drawn, in document order. Each run is
    // ready for PushText (framebuffer pixels, top-left origin, linear colour).
    std::vector<TextRun> runs;
    // Leaders for the drawn labels, one entry per routed segment, ready for
    // PushLine. A world label rides its anchor, so a short leader covers the
    // layout gap; it lands on the named body (via `subject`), not on a
    // detached point in space.
    std::vector<KhseAnnotationLeader> leaders;
    // One entry per document annotation, drawn or not.
    std::vector<KhseAnnotationStatus> items;

    int visibleCount = 0;
    int onScreenCount = 0;
    int clippedCount = 0;
    int overlappingCount = 0;
    // Labels whose box intersects the subject keep-out (safe-zone violation).
    int subjectOverlapCount = 0;
    int missingGlyphCount = 0;
    int hiddenByPriorityCount = 0;
    // Cumulative relayout epochs performed by the manager that produced this
    // frame (0 for the stateless LayoutKhseAnnotations).
    int relayoutCount = 0;

    void Clear();
};

// --- Annotation Manager ----------------------------------------------------
// The stateless LayoutKhseAnnotations above re-derives every label every
// frame, so a label can jump whenever its anchor or a neighbour moves. The
// manager keeps per-label layout state between frames and follows the spec's
// stability rules:
//
//   * a world label rides its anchor with a critically damped follower: the
//     screen offset chosen at layout time is kept, and the smoothing time
//     shrinks as the anchor speeds up so the trailing distance stays bounded.
//     The text therefore stays beside the planet/part it names instead of
//     sitting at a stale screen position while the subject moves away. Labels
//     are re-solved (not drifted) at every layout epoch: camera cut, viewport
//     change, label-set change, seek;
//   * a fixed_screen label owns a screen slot and never rides an anchor;
//   * a leader is drawn from the box edge to the named body every frame. It
//     targets the object's projected origin and stops at its radius, so a
//     document offset (often a local-space gap above the body) cannot leave
//     the callout pointing at empty space under a close-up camera;
//   * collisions never move a label. When two labels overlap, the
//     lower-priority one is hidden; it reappears at its locked position once
//     the overlap clears. Overlaps are transient because the anchor itself is
//     moving, so text is not reshuffled mid-flight;
//   * relayouts only happen on epochs (camera cut, viewport change, label-set
//     change, seek) and are interpolated in scene time;
//   * P2/P3 labels are also suppressed when no free placement exists at an
//     epoch, and are re-shown after a minimum hidden duration once space
//     frees up.
//
// The manager is a pure function of the sequence of sampled scene times and
// inputs: no wall clock, no randomness. Pausing (same time again) produces
// the same frame; replaying a time series reproduces it exactly. Call Reset()
// when attaching a different document.
enum class KhsePriorityClass
{
    P0, // 9..10: must stay (scene title, subject name)
    P1, // 7..8
    P2, // 4..6
    P3, // 0..3: hidden first when cramped
};

KhsePriorityClass ClassifyAnnotationPriority(int priority);

struct KhseAnnotationStabilityOptions
{
    // Any intersection of at least this fraction of the smaller box counts as
    // an overlap; the lower-priority label is hidden (never moved).
    float hideOverlapRatio = 0.02f;
    // Overlap must persist this long (scene seconds) before hiding, so a
    // grazing pass does not blink a label.
    float hideHoldSeconds = 0.08f;
    // After the overlap clears, the hidden label waits this long before it
    // fades back in at its locked position (anti-flicker).
    float revealHoldSeconds = 0.20f;
    // Fixed duration of an epoch relayout move and exponential fade constant
    // (seconds). A fixed move duration guarantees the label has settled after
    // this long, so any later movement is detectable as drift.
    float transitionSeconds = 0.25f;
    float fadeSeconds = 0.15f;
    // A scene-time jump larger than this is treated as a seek, not motion.
    float seekThresholdSeconds = 0.75f;
    // A suppressed or overlap-hidden label stays hidden at least this long
    // (scene seconds).
    float minHiddenSeconds = 0.30f;
    // Per-frame view-direction change that counts as a camera cut (degrees).
    float cameraCutDegrees = 25.0f;
    // A stranded world label (clamped at a viewport edge while its subject
    // keeps moving) is re-placed near its anchor once the leader would be
    // longer than this fraction of the frame's shorter side. Larger than the
    // common orbit radius so ordinary motion never drags the text, small
    // enough that a label is not left stranded after a long camera pan.
    float maxLeaderFraction = 0.55f;
    // Minimum time between two leash-driven repositions of the same label.
    float repositionCooldownSeconds = 1.5f;
};

class KhseAnnotationManager
{
public:
    KhseAnnotationManager();
    ~KhseAnnotationManager();
    KhseAnnotationManager(const KhseAnnotationManager&) = delete;
    KhseAnnotationManager& operator=(const KhseAnnotationManager&) = delete;
    KhseAnnotationManager(KhseAnnotationManager&&) noexcept;
    KhseAnnotationManager& operator=(KhseAnnotationManager&&) noexcept;

    // Forgets all layout state; the next Layout() is a first frame (snap).
    void Reset();

    void SetStabilityOptions(const KhseAnnotationStabilityOptions& options);
    const KhseAnnotationStabilityOptions& StabilityOptions() const;

    // While locked the manager keeps the current boxes and only updates
    // anchors and leaders. Unlocking lets a pending relayout run.
    void SetLayoutLocked(bool locked);
    bool LayoutLocked() const;

    // Advance hide/fade/transition timers by `seconds` on the next Layout
    // without moving scene time. A still capture uses this to reach the state
    // playback would show a fraction of a second later, so a collision that
    // the hide hysteresis is about to resolve is not frozen into the
    // screenshot. No effect on a first frame.
    void Settle(float seconds);

    // Same contract as LayoutKhseAnnotations. `time` is scene time; the
    // manager integrates scene dt internally. Returns false only when the
    // document cannot be evaluated; `out` must then be discarded.
    bool Layout(const khse::Document& document, float time, float aspect,
                const TextAtlasMetrics& metrics,
                const KhseAnnotationLayoutOptions& options,
                KhseAnnotationFrame& out, std::string* error = nullptr,
                const khse::CompiledScene* scene = nullptr);

    // Diagnostics: cumulative relayout epochs, labels currently suppressed by
    // priority, labels moved by severe-collision resolution.
    int RelayoutCount() const;
    int HiddenByPriorityCount() const;
    int SevereRelayoutCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Projects every visible compiled part at `time` and returns one rectangle
// (framebuffer pixels) per part, inflated by `pad`. Per-part boxes let a label
// sit in a real gap (above the wing, below the fuselage) instead of being
// pushed outside the subject's whole bounding box. Parts whose projected box
// covers more than half the frame (runways, ground planes, backdrops) are
// treated as background and ignored. Pass the result in
// KhseAnnotationLayoutOptions::keepOut so labels move off the subject.
// Returns false when the document cannot be evaluated; `out` is then empty.
bool KhseSubjectKeepOut(const khse::Document& document,
                        const khse::CompiledScene& scene, float time,
                        float aspect, int width, int height, float pad,
                        std::vector<glm::vec4>& out,
                        const khse::CameraState* camera = nullptr);

// Evaluates pose and camera at `time`, resolves every annotation and lays the
// labels out. Returns false only when the document cannot be evaluated
// (camera missing, hierarchy cycle); `out` may still hold partial diagnostics
// and must then be discarded by the caller.
//
// `metrics` may be unloaded: layout then falls back to a conservative
// per-codepoint advance and every glyph is reported missing, so the caller can
// surface "font pack unavailable" instead of silently drawing nothing.
// When `scene` is given the camera is auto-framed exactly as the renderer
// frames it, so labels land on the drawn geometry rather than on the authored
// shot. Callers that do not pass it keep the authored camera.
bool LayoutKhseAnnotations(const khse::Document& document,
                           float time,
                           float aspect,
                           const TextAtlasMetrics& metrics,
                           const KhseAnnotationLayoutOptions& options,
                           KhseAnnotationFrame& out,
                           std::string* error = nullptr,
                           const khse::CompiledScene* scene = nullptr);

// Effective visibility of one annotation at `time`, ignoring the anchor. This
// is the rule described at the top of the header, exposed for the schema
// validator and for the brain's own previews.
bool KhseAnnotationVisibleAt(const khse::Document& document,
                             const khse::Annotation& annotation,
                             float time);

} // namespace klina::hologram::detail
