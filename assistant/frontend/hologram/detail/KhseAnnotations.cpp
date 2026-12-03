#include "frontend/hologram/detail/KhseAnnotations.h"

#include <algorithm>
#include <cmath>

#include "frontend/hologram/detail/KhseGlm.h"
#include "frontend/khse/KhseRuntime.h"
#include "frontend/scene/SceneJson.h"

namespace klina::hologram::detail
{
namespace
{

constexpr float kTimeEpsilon = 1.0e-4f;
constexpr int kMaxMissingReported = 999;

struct Rect
{
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool Empty() const { return w <= 0.0f || h <= 0.0f; }

    bool Intersects(const Rect& other, float pad) const
    {
        return x - pad < other.x + other.w && other.x - pad < x + w
            && y - pad < other.y + other.h && other.y - pad < y + h;
    }

    float OverlapArea(const Rect& other) const
    {
        const float dx = std::min(x + w, other.x + other.w)
            - std::max(x, other.x);
        const float dy = std::min(y + h, other.y + other.h)
            - std::max(y, other.y);
        if (dx <= 0.0f || dy <= 0.0f)
        {
            return 0.0f;
        }
        return dx * dy;
    }
};

Rect ClampRect(const Rect& rect, float margin, int width, int height,
               bool& clamped)
{
    const float maxX = std::max(margin, static_cast<float>(width) - margin);
    const float maxY = std::max(margin, static_cast<float>(height) - margin);
    float x = std::clamp(rect.x, margin, std::max(margin, maxX - rect.w));
    float y = std::clamp(rect.y, margin, std::max(margin, maxY - rect.h));
    clamped = std::abs(x - rect.x) > 0.5f || std::abs(y - rect.y) > 0.5f;
    return Rect{x, y, rect.w, rect.h};
}

// Clip-space -> framebuffer pixels (top-left origin), rejecting points behind
// the camera or outside the near/far range. The caller additionally rejects
// anchors outside the viewport so a label never appears detached from its own
// anchor at the frame edge.
bool ProjectPoint(const glm::mat4& viewProjection, const khse::Vec3& world,
                  int width, int height, glm::vec2& pixels)
{
    const glm::vec4 clip = viewProjection
        * glm::vec4(world.x, world.y, world.z, 1.0f);
    if (clip.w <= 1.0e-5f)
    {
        return false;
    }
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    if (ndc.z < -1.0f || ndc.z > 1.0f)
    {
        return false;
    }
    if (ndc.x < -1.0f || ndc.x > 1.0f || ndc.y < -1.0f || ndc.y > 1.0f)
    {
        return false;
    }
    pixels.x = (ndc.x * 0.5f + 0.5f) * static_cast<float>(width);
    pixels.y = (0.5f - ndc.y * 0.5f) * static_cast<float>(height);
    return true;
}

float PrimitiveParam(const khse::Object& object, const char* name,
                     float fallback)
{
    for (const auto& param : object.geometry.params)
    {
        if (param.first == name)
        {
            return static_cast<float>(std::max(param.second, 0.0));
        }
    }
    return fallback;
}

// Unit-space outer radius of a primitive, matching the defaults the runtime
// mesh builders use (KhseRuntime.cpp). Used to stop a leader at the body's
// visible edge; 0 means "bounds unknown, aim at the centre" (meshes, assets).
float PrimitiveRadius(const khse::Object& object)
{
    switch (object.geometry.primitive)
    {
    case khse::PrimitiveKind::Box:
        return 0.5f * std::max(
            {PrimitiveParam(object, "width", 1.0f),
             PrimitiveParam(object, "height", 1.0f),
             PrimitiveParam(object, "depth", 1.0f)});
    case khse::PrimitiveKind::Sphere:
    case khse::PrimitiveKind::Cylinder:
    case khse::PrimitiveKind::Cone:
        return PrimitiveParam(object, "radius", 0.5f);
    case khse::PrimitiveKind::Torus:
        return PrimitiveParam(object, "major_radius", 1.0f)
            + PrimitiveParam(object, "minor_radius", 0.3f);
    case khse::PrimitiveKind::Capsule:
        return PrimitiveParam(object, "radius", 0.25f)
            + 0.5f * PrimitiveParam(object, "length", 1.0f);
    case khse::PrimitiveKind::None:
        break;
    }
    return 0.0f;
}

// The point a leader must land on: the body the label names, not the anchor
// offset. Documents place a world label above its object (`anchor.offset` is
// in the object's local space), and that gap is authored in world units, so a
// close-up camera magnifies it until the leader would end in empty space far
// above the body. Projecting the object's own origin, and its radius, keeps the
// callout attached to what the text names at every zoom level.
struct LeaderSubject
{
    glm::vec2 point{0.0f};
    float radius = 0.0f;
};

LeaderSubject EvaluateLeaderSubject(const khse::Document& document,
                                    const khse::Pose& pose,
                                    const glm::mat4& viewProjection,
                                    const khse::Annotation& annotation,
                                    const glm::vec2& anchorPx, int width,
                                    int height)
{
    LeaderSubject subject;
    subject.point = anchorPx;
    if (annotation.anchor.hasPoint)
    {
        return subject; // a bare point has no body to stop at
    }
    for (std::size_t i = 0; i < document.objects.size(); ++i)
    {
        const khse::Object& object = document.objects[i];
        if (object.id != annotation.anchor.object)
        {
            continue;
        }
        if (i >= pose.world.size()
            || (i < pose.visible.size() && pose.visible[i] == 0u))
        {
            break; // hidden object: keep the anchor as the best target
        }
        // Only a generated primitive is centred on its object origin. A
        // procedural mesh is built in world space and carries an identity
        // transform (the engine head and case do), so its origin projects to
        // somewhere else entirely - the crankshaft, in that case. There the
        // authored anchor offset is the only point that actually names the
        // part, so keep it instead of snapping to a meaningless origin.
        const float unitRadius = PrimitiveRadius(object);
        if (unitRadius <= 0.0f)
        {
            break;
        }
        const khse::Mat4& world = pose.world[i];
        const khse::Vec3 originWorld =
            khse::TransformPoint(world, khse::Vec3{0.0f, 0.0f, 0.0f});
        glm::vec2 originPx;
        if (!ProjectPoint(viewProjection, originWorld, width, height,
                          originPx))
        {
            break;
        }
        subject.point = originPx;
        const float scale[3] = {
            std::sqrt(world.m[0] * world.m[0] + world.m[1] * world.m[1]
                      + world.m[2] * world.m[2]),
            std::sqrt(world.m[4] * world.m[4] + world.m[5] * world.m[5]
                      + world.m[6] * world.m[6]),
            std::sqrt(world.m[8] * world.m[8] + world.m[9] * world.m[9]
                      + world.m[10] * world.m[10]),
        };
        // The projected radius is the largest on-screen extent of the body.
        // Probing all three local axes covers the axis most perpendicular to
        // the view; a sphere's projection is then a circle of that radius.
        float worldRadius = 0.0f;
        for (int axis = 0; axis < 3; ++axis)
        {
            const float extent = unitRadius * std::max(scale[axis], 0.0f);
            const khse::Vec3 local =
                axis == 0 ? khse::Vec3{extent, 0.0f, 0.0f}
              : axis == 1 ? khse::Vec3{0.0f, extent, 0.0f}
                          : khse::Vec3{0.0f, 0.0f, extent};
            glm::vec2 edgePx;
            if (ProjectPoint(viewProjection,
                             khse::TransformPoint(world, local), width,
                             height, edgePx))
            {
                worldRadius = std::max(worldRadius,
                                       glm::length(edgePx - originPx));
            }
        }
        subject.radius = worldRadius;
        break;
    }
    return subject;
}

// Conservative layout used when the font atlas metrics are unavailable: one
// advance per code point (wide for CJK), explicit newlines and wrapping. Keeps
// labels visible and measurable so a missing font pack is a diagnosable status
// instead of silent blank text.
TextLayout EstimateLayout(const std::string& utf8, const TextRun& run)
{
    TextLayout layout;
    const scene::json::Utf8Decoded decoded = scene::json::DecodeUtf8(utf8);
    const float lineHeight = run.pixelSize * 1.25f;
    const int maxLines = std::max(1, run.maxLines);

    TextLayoutLine line;
    for (std::uint32_t codepoint : decoded.codepoints)
    {
        if (codepoint == '\n')
        {
            line.width = line.glyphs.empty()
                ? 0.0f
                : line.glyphs.back().x + line.glyphs.back().advance;
            layout.lines.push_back(std::move(line));
            line = TextLayoutLine{};
            continue;
        }
        if (codepoint == '\r')
        {
            continue;
        }
        const bool wide = codepoint >= 0x2E80u;
        const float advance = run.pixelSize * (wide ? 1.0f : 0.56f);
        float lineWidth = line.glyphs.empty()
            ? 0.0f
            : line.glyphs.back().x + line.glyphs.back().advance;
        if (run.maxWidth > 0.0f && !line.glyphs.empty()
            && lineWidth + advance > run.maxWidth)
        {
            line.width = lineWidth;
            layout.lines.push_back(std::move(line));
            line = TextLayoutLine{};
            lineWidth = 0.0f;
        }
        TextGlyph glyph;
        glyph.codepoint = codepoint;
        glyph.x = lineWidth;
        glyph.advance = advance;
        glyph.missing = true;
        line.glyphs.push_back(glyph);
    }
    line.width = line.glyphs.empty()
        ? 0.0f
        : line.glyphs.back().x + line.glyphs.back().advance;
    layout.lines.push_back(std::move(line));

    if (static_cast<int>(layout.lines.size()) > maxLines)
    {
        layout.lines.resize(static_cast<std::size_t>(maxLines));
        layout.truncated = true;
    }

    for (TextLayoutLine& placed : layout.lines)
    {
        if (run.align == scene::TextAlign::Center)
        {
            placed.offsetX = run.maxWidth > 0.0f
                ? (run.maxWidth - placed.width) * 0.5f
                : -placed.width * 0.5f;
        }
        else if (run.align == scene::TextAlign::Right)
        {
            placed.offsetX = run.maxWidth > 0.0f
                ? run.maxWidth - placed.width
                : -placed.width;
        }
        layout.width = std::max(layout.width, placed.width);
        layout.missingGlyphs += static_cast<int>(placed.glyphs.size());
    }
    layout.height = lineHeight * static_cast<float>(layout.lines.size());
    return layout;
}

float LayoutWidth(const TextLayout& layout)
{
    float width = 0.0f;
    for (const TextLayoutLine& line : layout.lines)
    {
        width = std::max(width, line.width);
    }
    return width;
}

// Candidate top-left positions around `anchor`: four rings (near, medium,
// far, very far) in eight directions. Near is always preferred; the larger
// rings let a label step around a whole aircraft or machine body without
// falling back to an arbitrary far-away grid slot.
std::vector<glm::vec2> BuildCandidates(const glm::vec2& anchor, float w,
                                       float h, float gap)
{
    std::vector<glm::vec2> candidates;
    candidates.reserve(32);
    // Far rings matter for tall subjects: an aircraft body can occupy 400 px
    // of a 720 px frame, so a callout anchored inside it needs a slot beyond
    // the near rings. Closer candidates are still preferred; the far rings are
    // only reached when every nearer slot collides.
    for (const float scale : {1.0f, 4.0f, 8.0f, 14.0f, 22.0f, 32.0f})
    {
        const float d = gap * scale;
        candidates.push_back(glm::vec2(anchor.x - w * 0.5f, anchor.y - d - h));
        candidates.push_back(glm::vec2(anchor.x - w * 0.5f, anchor.y + d));
        candidates.push_back(glm::vec2(anchor.x + d, anchor.y - h * 0.5f));
        candidates.push_back(glm::vec2(anchor.x - d - w, anchor.y - h * 0.5f));
        candidates.push_back(glm::vec2(anchor.x + d * 0.5f, anchor.y - d - h));
        candidates.push_back(glm::vec2(anchor.x - d * 0.5f - w, anchor.y - d - h));
        candidates.push_back(glm::vec2(anchor.x + d * 0.5f, anchor.y + d));
        candidates.push_back(glm::vec2(anchor.x - d * 0.5f - w, anchor.y + d));
    }
    return candidates;
}

struct RectChoice
{
    bool has = false;
    bool freeSpot = false;
    bool clamped = false;
    float overlap = 0.0f;
    Rect rect;
};

// Greedy collision search over candidate top-lefts. The first free candidate
// wins; otherwise the least-overlapping one is kept. `avoid == false` labels
// take their preferred candidate and report its overlap.
RectChoice ChooseRect(const std::vector<glm::vec2>& candidates, float w,
                      float h, float margin, int width, int height,
                      const std::vector<Rect>& occupied, bool avoid,
                      float pad = 0.0f)
{
    RectChoice choice;
    for (const glm::vec2& candidate : candidates)
    {
        bool clamped = false;
        const Rect rect = ClampRect(Rect{candidate.x, candidate.y, w, h},
                                    margin, width, height, clamped);
        float overlap = 0.0f;
        bool blocked = false;
        for (const Rect& used : occupied)
        {
            overlap += rect.OverlapArea(used);
            blocked = blocked || rect.Intersects(used, pad);
        }
        if (!blocked)
        {
            choice.rect = rect;
            choice.overlap = 0.0f;
            choice.clamped = clamped;
            choice.freeSpot = true;
            choice.has = true;
            return choice;
        }
        if (!avoid)
        {
            choice.rect = rect;
            choice.overlap = overlap;
            choice.clamped = clamped;
            choice.has = true;
            return choice;
        }
        if (!choice.has || overlap < choice.overlap)
        {
            choice.rect = rect;
            choice.overlap = overlap;
            choice.clamped = clamped;
            choice.has = true;
        }
    }
    return choice;
}

// Safe-zone violation: the chosen box sits on the projected subject. This is
// deliberately separate from label-label overlap, which is what
// `overlappingCount` means — a full-frame aircraft can leave no clear sky for
// a label, and that composition fact must not masquerade as two labels
// colliding.
bool IntersectsSubjectKeepOut(const Rect& rect,
                              const KhseAnnotationLayoutOptions& options)
{
    for (const glm::vec4& box : options.keepOut)
    {
        if (box.z <= 0.0f || box.w <= 0.0f)
        {
            continue;
        }
        if (rect.Intersects(Rect{box.x, box.y, box.z, box.w}, 0.0f))
        {
            return true;
        }
    }
    return false;
}

bool IntersectsPlacedLabel(const Rect& rect, const std::vector<Rect>& occupied,
                           std::size_t firstLabel, float pad)
{
    for (std::size_t i = firstLabel; i < occupied.size(); ++i)
    {
        if (rect.Intersects(occupied[i], pad))
        {
            return true;
        }
    }
    return false;
}

bool IsWorldPlacement(const std::string& placement)
{
    // `screen_anchored_with_leader` is accepted by the schema but no longer
    // has its own behaviour: without leaders a pinned box would detach from
    // the thing it names, which is exactly the jump the design forbids. It
    // now rides the anchor like world_anchored.
    return placement == "world_anchored" || placement == "world_billboard"
        || placement == "screen_anchored_with_leader";
}

// World-label follow tuning. A label rides its anchor so the text stays
// beside the planet/part it names; the critically damped follower smooths
// single-frame noise. Its smoothing time shrinks as the anchor speeds up so
// the trailing distance stays bounded: a planet whipping across a close-up
// must not drag its label a screen-half behind. Slow subjects (a breathing
// ring, a drifting caption) keep the full damping.
constexpr float kFollowTauSeconds = 0.18f;
constexpr float kFollowMinTauSeconds = 0.035f;
constexpr float kFollowLagPixels = 48.0f;

} // namespace

bool KhseSubjectKeepOut(const khse::Document& document,
                        const khse::CompiledScene& scene, float time,
                        float aspect, int width, int height, float pad,
                        std::vector<glm::vec4>& out,
                        const khse::CameraState* cameraOverride)
{
    out.clear();
    if (width <= 0 || height <= 0 || scene.parts.empty())
    {
        return true;
    }
    khse::Pose pose;
    if (!khse::EvaluatePose(document, time, pose))
    {
        return false;
    }
    khse::CameraState camera;
    if (cameraOverride != nullptr)
    {
        camera = *cameraOverride;
    }
    else
    {
        if (!khse::EvaluateCamera(document, time, aspect, camera))
        {
            return false;
        }
        khse::ApplyAutoFraming(document, scene, pose, aspect, camera);
    }
    const glm::mat4 viewProjection =
        KhseToGlm(camera.projection) * KhseToGlm(camera.view);
    const float frameWidth = static_cast<float>(width);
    const float frameHeight = static_cast<float>(height);
    const float frameArea = frameWidth * frameHeight;

    for (const khse::CompiledPart& part : scene.parts)
    {
        // Edge-only parts (cutaway frames, orbit rings, electron shells) draw
        // lines, not surfaces: they occlude nothing, so reserving their
        // bounding boxes would only push labels off the diagram. Their legs
        // are thin anyway — a full orbit ellipse read as a solid rectangle
        // covers most of the frame.
        // Declared scenery and line-like parts are skipped: a runway or
        // mounting plate is background, and a thin link cylinder neither
        // hides text nor deserves a frame-sized keep-out rectangle.
        if (part.semanticRole == "runway" || part.semanticRole == "base_plate"
            || part.semanticRole == "link" || part.mesh.indices.empty()
            || part.mesh.vertices.empty()
            || part.objectIndex >= pose.world.size()
            || part.objectIndex >= pose.visible.size()
            || pose.visible[part.objectIndex] == 0)
        {
            continue;
        }
        const glm::mat4 model = KhseToGlm(pose.world[part.objectIndex]);
        float partMinX = frameWidth;
        float partMinY = frameHeight;
        float partMaxX = 0.0f;
        float partMaxY = 0.0f;
        bool partAny = false;
        for (const khse::Vec3& vertex : part.mesh.vertices)
        {
            const glm::vec4 world =
                model * glm::vec4(vertex.x, vertex.y, vertex.z, 1.0f);
            const glm::vec4 clip = viewProjection * world;
            if (clip.w <= 1.0e-5f)
            {
                continue;
            }
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            if (ndc.z < -1.0f || ndc.z > 1.0f)
            {
                continue;
            }
            const float x = (ndc.x * 0.5f + 0.5f) * frameWidth;
            const float y = (0.5f - ndc.y * 0.5f) * frameHeight;
            partMinX = std::min(partMinX, x);
            partMinY = std::min(partMinY, y);
            partMaxX = std::max(partMaxX, x);
            partMaxY = std::max(partMaxY, y);
            partAny = true;
        }
        if (!partAny)
        {
            continue;
        }
        // A box that covers most of the frame is scenery (a ground plane or
        // runway); reserving it would leave nowhere for any label.
        const float area =
            (partMaxX - partMinX) * (partMaxY - partMinY);
        if (area > frameArea * 0.5f)
        {
            continue;
        }
        // One rectangle per part rather than one union: a label may then sit
        // in the gap between, say, the wing and the fuselage without ending up
        // far outside the whole aircraft.
        const float x0 = std::clamp(partMinX - pad, 0.0f, frameWidth);
        const float y0 = std::clamp(partMinY - pad, 0.0f, frameHeight);
        const float x1 = std::clamp(partMaxX + pad, 0.0f, frameWidth);
        const float y1 = std::clamp(partMaxY + pad, 0.0f, frameHeight);
        if (x1 - x0 <= 1.0f || y1 - y0 <= 1.0f)
        {
            continue;
        }
        out.emplace_back(x0, y0, x1 - x0, y1 - y0);
    }
    return true;
}

namespace
{

// Routes one leader from a label box to its subject and appends the segments.
// The attachment point is the middle of the box side facing the subject, so a
// label above its subject gets a vertical line down to it and a side label
// gets a horizontal one; diagonal subjects attach to the more separated side so
// the line stays short. `subjectRadius` is the projected body radius: the line
// stops at that edge instead of running into the middle of a planet or a
// fuselage. A nearby subject gets the full styled leader; a distant one gets a
// stub at the label plus a dash at the subject and nothing between, so a
// travelling subject cannot drag a chord across the frame. `gap` is in
// framebuffer pixels and keeps the stroke off both the glyphs and the subject.
void AppendLeader(KhseAnnotationFrame& out, const Rect& box,
                  const glm::vec2& subject, float subjectRadius,
                  const std::string& style, const glm::vec4& color, float gap,
                  float width)
{
    if (style.empty() || style == "none" || color.a <= 0.001f)
    {
        return;
    }
    const float left = box.x;
    const float top = box.y;
    const float right = box.x + box.w;
    const float bottom = box.y + box.h;
    const glm::vec2 center((left + right) * 0.5f, (top + bottom) * 0.5f);

    // Land on the body's edge, not its centre: the leader should visibly touch
    // the thing the label names without stabbing through its face.
    glm::vec2 anchor = subject;
    if (subjectRadius > 0.5f)
    {
        const glm::vec2 away = center - subject;
        const float distance = glm::length(away);
        if (distance > subjectRadius)
        {
            anchor = subject + away / distance * subjectRadius;
        }
    }

    // Pick the side with the largest separation from the anchor. A positive
    // separation on one axis means the anchor is outside the box on that side.
    float separation = 0.0f;
    glm::vec2 attach = center;
    glm::vec2 outward(0.0f);
    if (anchor.x < left && left - anchor.x > separation)
    {
        separation = left - anchor.x;
        attach = glm::vec2(left, center.y);
        outward = glm::vec2(-1.0f, 0.0f);
    }
    if (anchor.x > right && anchor.x - right > separation)
    {
        separation = anchor.x - right;
        attach = glm::vec2(right, center.y);
        outward = glm::vec2(1.0f, 0.0f);
    }
    if (anchor.y < top && top - anchor.y > separation)
    {
        separation = top - anchor.y;
        attach = glm::vec2(center.x, top);
        outward = glm::vec2(0.0f, -1.0f);
    }
    if (anchor.y > bottom && anchor.y - bottom > separation)
    {
        separation = anchor.y - bottom;
        attach = glm::vec2(center.x, bottom);
        outward = glm::vec2(0.0f, 1.0f);
    }
    if (separation <= 0.0f)
    {
        return; // the anchor is inside the box: the label already names it
    }

    const float length = glm::length(anchor - attach);
    if (length <= gap * 1.5f)
    {
        return; // too short to read as a leader
    }
    const glm::vec2 direction = (anchor - attach) / length;
    const glm::vec2 from = attach + direction * gap;
    const glm::vec2 to = anchor;

    const auto push = [&](const glm::vec2& a, const glm::vec2& b)
    {
        if (glm::length(b - a) < 0.5f)
        {
            return;
        }
        out.leaders.push_back({a, b, color, width});
    };

    // Labels ride their anchors, so the ordinary offset a layout picks (up to
    // a few label heights) must be drawn as a real line; cutting it into a
    // stub plus a tiny dash reads as a detached callout. Only a genuinely
    // stranded label - clamped at a viewport edge while its subject moves -
    // falls back to the split stroke, which avoids dragging a chord across
    // the frame.
    const float stubLength = std::max(gap * 3.0f, box.h * 0.9f);
    const float markerLength = std::max(gap * 3.0f, box.h * 0.8f);
    const float nearLimit =
        std::max(gap + stubLength + markerLength, box.h * 14.0f);
    const bool near = length <= nearLimit;

    if (!near)
    {
        // Label end: a stub leaving the box along the line to the subject.
        push(from, attach + direction * (gap + stubLength));
        // Subject end: a radial dash whose tip is the anchor, so the callout
        // visibly lands on the part it names instead of fading into space.
        push(anchor - direction * markerLength, anchor);
    }
    else if (style == "elbow")
    {
        const float stub = std::min(gap * 4.0f, length * 0.45f);
        const glm::vec2 bend = from + outward * stub;
        push(from, bend);
        push(bend, to);
    }
    else if (style == "curve")
    {
        // Quadratic Bezier that leaves the box along its normal and lands on
        // the anchor; ten segments read as a smooth line at any size.
        const glm::vec2 control = from + direction * (length * 0.45f)
            + outward * (length * 0.22f);
        constexpr int kSegments = 10;
        glm::vec2 previous = from;
        for (int segment = 1; segment <= kSegments; ++segment)
        {
            const float t = static_cast<float>(segment)
                / static_cast<float>(kSegments);
            const float u = 1.0f - t;
            const glm::vec2 point = u * u * from + 2.0f * u * t * control
                + t * t * to;
            push(previous, point);
            previous = point;
        }
    }
    else
    {
        push(from, to);
    }

    // A short tick across the anchor end: the leader visibly lands on the
    // part instead of fading into empty space.
    const glm::vec2 perpendicular(-direction.y, direction.x);
    const float tick = gap * 0.75f;
    push(to - perpendicular * tick, to + perpendicular * tick);
}

glm::vec4 LeaderColor(const glm::vec4& text, float alpha)
{
    return glm::vec4(text.r, text.g, text.b,
                     std::clamp(text.a * alpha, 0.0f, 1.0f));
}

} // namespace

void KhseAnnotationFrame::Clear()
{
    runs.clear();
    leaders.clear();
    items.clear();
    visibleCount = 0;
    onScreenCount = 0;
    clippedCount = 0;
    overlappingCount = 0;
    subjectOverlapCount = 0;
    missingGlyphCount = 0;
    hiddenByPriorityCount = 0;
    relayoutCount = 0;
}

bool KhseAnnotationVisibleAt(const khse::Document& document,
                             const khse::Annotation& annotation, float time)
{
    if (time < annotation.start || time >= annotation.end)
    {
        return false;
    }

    bool visible = true;
    float lastEventTime = -1.0e30f;
    for (const khse::TimelineEvent& event : document.timeline)
    {
        if (event.kind != khse::TimelineEventKind::AnnotationVisible
            || event.target != annotation.id)
        {
            continue;
        }
        if (event.time > time + kTimeEpsilon)
        {
            continue;
        }
        // The timeline is validated as non-decreasing; the explicit compare
        // keeps the last event at the same time winning deterministically.
        if (event.time < lastEventTime - 1.0e-6f)
        {
            continue;
        }
        lastEventTime = event.time;
        visible = event.value > 0.5;
    }
    return visible;
}

bool LayoutKhseAnnotations(const khse::Document& document, float time,
                           float aspect, const TextAtlasMetrics& metrics,
                           const KhseAnnotationLayoutOptions& options,
                           KhseAnnotationFrame& out, std::string* error,
                           const khse::CompiledScene* scene)
{
    out.Clear();

    const int width = options.width;
    const int height = options.height;
    if (width <= 0 || height <= 0)
    {
        if (error != nullptr)
        {
            *error = "khse annotations: invalid viewport";
        }
        return false;
    }
    if (document.annotations.empty())
    {
        return true;
    }

    khse::Pose pose;
    khse::CompileError poseError;
    if (!khse::EvaluatePose(document, time, pose, &poseError))
    {
        if (error != nullptr)
        {
            *error = poseError.code + ": " + poseError.message;
        }
        return false;
    }

    khse::CameraState cameraState;
    if (options.camera != nullptr)
    {
        // Exploration: the caller owns the view, so anchors and leaders must
        // be projected through it. The document's shot would point them at a
        // camera nobody is looking through.
        cameraState = *options.camera;
    }
    else
    {
        khse::CompileError cameraError;
        if (!khse::EvaluateCamera(document, time, aspect, cameraState,
                                  &cameraError))
        {
            if (error != nullptr)
            {
                *error = cameraError.code + ": " + cameraError.message;
            }
            return false;
        }
        if (scene != nullptr)
        {
            khse::ApplyAutoFraming(document, *scene, pose, aspect, cameraState);
        }
    }

    const float dpr = std::max(options.dpr, 0.5f);
    const float gap = std::max(options.gap, 0.0f) * dpr;
    const float margin = std::max(options.margin, 0.0f) * dpr;
    const glm::mat4 viewProjection =
        KhseToGlm(cameraState.projection) * KhseToGlm(cameraState.view);

    // Label text is pure white unless the annotation authors a colour: the
    // text must read against every backdrop, and a palette accent (warm,
    // cream, green) tints what should be neutral type.
    const glm::vec3 defaultTextColor = KhseLinearColor(0xFFFFFFu);

    struct Placement
    {
        bool drawn = false;
        bool clipped = false;
        bool overlapping = false;
        bool subjectOverlap = false;
        int missingGlyphs = 0;
        glm::vec2 anchor{0.0f};
        // Leader end: the named body's projected origin and radius, which can
        // differ from `anchor` when the document offsets the label above it.
        glm::vec2 subject{0.0f};
        float subjectRadius = 0.0f;
        Rect rect;
        TextRun run;
    };

    const std::size_t count = document.annotations.size();
    std::vector<Placement> placements(count);
    out.items.resize(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        out.items[i].id = document.annotations[i].id;
    }

    // Screen-space boxes already taken. The docked orb owns the top-left
    // corner of a KHSE frame; labels treat it as furniture, not as a target.
    std::vector<Rect> occupied;
    if (options.reserveDockCorner)
    {
        const float dockCenter = 136.0f * dpr;
        const float dockRadius = 72.0f * dpr;
        occupied.push_back(Rect{dockCenter - dockRadius - margin,
                                dockCenter - dockRadius - margin,
                                dockRadius * 2.0f + margin * 2.0f,
                                dockRadius * 2.0f + margin * 2.0f});
    }
    // The caller can reserve the projected subject (aircraft body, engine
    // block) so no label sits on the thing it explains.
    for (const glm::vec4& box : options.keepOut)
    {
        if (box.z <= 0.0f || box.w <= 0.0f)
        {
            continue;
        }
        occupied.push_back(Rect{box.x, box.y, box.z, box.w});
    }
    // Entries before this index are furniture (orb corner, subject keep-out),
    // not peer labels: a box placed over them is a safe-zone violation, not a
    // label collision.
    const std::size_t furnitureCount = occupied.size();

    std::vector<std::size_t> order;
    order.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const khse::Annotation& annotation = document.annotations[i];
        KhseAnnotationStatus& status = out.items[i];
        status.visible = KhseAnnotationVisibleAt(document, annotation, time);
        if (!status.visible)
        {
            continue;
        }
        ++out.visibleCount;

        khse::Vec3 world;
        if (!khse::EvaluateAnnotationWorld(document, pose, annotation, world))
        {
            continue; // hidden anchor or missing object
        }
        glm::vec2 anchorPx;
        if (!ProjectPoint(viewProjection, world, width, height, anchorPx))
        {
            continue; // behind the camera, outside near/far or off-frame
        }
        status.anchor = anchorPx;

        TextRun run;
        run.utf8 = annotation.text;
        run.align = scene::TextAlign::Left;
        run.pixelSize = std::clamp(annotation.size * dpr, 8.0f, 96.0f * dpr);
        run.maxWidth = std::max(annotation.maxWidth, 32.0f) * dpr;
        run.maxLines = std::max(1, options.maxLines);
        const glm::vec3 color = annotation.color != 0u
            ? KhseLinearColor(annotation.color)
            : defaultTextColor;
        run.color = glm::vec4(color, 0.96f);

        TextLayout layout;
        if (metrics.loaded && !metrics.glyphs.empty() && metrics.size > 0)
        {
            layout = LayoutText(metrics, run);
        }
        else
        {
            layout = EstimateLayout(run.utf8, run);
        }

        Placement& placement = placements[i];
        placement.anchor = anchorPx;
        const LeaderSubject leaderSubject = EvaluateLeaderSubject(
            document, pose, viewProjection, annotation, anchorPx, width,
            height);
        placement.subject = leaderSubject.point;
        placement.subjectRadius = leaderSubject.radius;
        placement.run = run; // anchor is filled after placement
        placement.missingGlyphs =
            std::min(layout.missingGlyphs, kMaxMissingReported);
        order.push_back(i);
        placement.rect.w = std::max(LayoutWidth(layout), 1.0f);
        placement.rect.h = std::max(layout.height, run.pixelSize * 0.5f);
        // Stash the measured size; x/y are decided in placement order.
        placement.rect.x = 0.0f;
        placement.rect.y = 0.0f;
    }

    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b)
                     {
                         const int pa = document.annotations[a].priority;
                         const int pb = document.annotations[b].priority;
                         if (pa != pb)
                         {
                             return pa > pb;
                         }
                         return a < b;
                     });

    for (std::size_t index : order)
    {
        Placement& placement = placements[index];
        const khse::Annotation& annotation = document.annotations[index];
        KhseAnnotationStatus& status = out.items[index];
        const Rect measured = placement.rect;
        const float w = measured.w;
        const float h = measured.h;
        const glm::vec2 anchor = placement.anchor;

        // Near candidates first, then two larger rings so a label can step
        // around a whole aircraft (or machine) whose projected body is the
        // keep-out rectangle. Closer is always preferred.
        const std::vector<glm::vec2> candidates =
            BuildCandidates(anchor, w, h, gap);
        const RectChoice choice = ChooseRect(candidates, w, h, margin, width,
                                             height, occupied,
                                             annotation.avoid, gap * 0.4f);
        if (!choice.has)
        {
            continue;
        }

        const Rect best = choice.rect;
        placement.rect = best;
        placement.drawn = true;
        placement.clipped = choice.clamped;
        placement.overlapping = annotation.avoid
            && IntersectsPlacedLabel(best, occupied, furnitureCount, gap * 0.4f);
        placement.subjectOverlap = annotation.avoid
            && IntersectsSubjectKeepOut(best, options);
        placement.run.anchor = glm::vec2(best.x, best.y);
        if (annotation.avoid)
        {
            occupied.push_back(best);
        }

        status.onScreen = true;
        status.subject = placement.subject;
        status.subjectRadius = placement.subjectRadius;
        status.rect = glm::vec4(best.x, best.y, best.w, best.h);
        status.clipped = placement.clipped;
        status.overlapping = placement.overlapping;
        status.subjectOverlap = placement.subjectOverlap;
        status.missingGlyphs = placement.missingGlyphs;

        ++out.onScreenCount;
        if (placement.clipped)
        {
            ++out.clippedCount;
        }
        if (placement.subjectOverlap)
        {
            ++out.subjectOverlapCount;
        }
        out.missingGlyphCount += placement.missingGlyphs;
    }

    // Overlap-hide: a pair of labels that ended up on top of each other keeps
    // only the higher-priority one. The stateless layout has no history, so
    // this is decided per frame; the manager applies the same rule with
    // hysteresis.
    for (std::size_t a = 0; a < order.size(); ++a)
    {
        for (std::size_t b = a + 1; b < order.size(); ++b)
        {
            const std::size_t ia = order[a];
            const std::size_t ib = order[b];
            Placement& pa = placements[ia];
            Placement& pb = placements[ib];
            if (!pa.drawn || !pb.drawn)
            {
                continue;
            }
            const float overlap = pa.rect.OverlapArea(pb.rect);
            const float area = std::max(
                std::min(pa.rect.w * pa.rect.h, pb.rect.w * pb.rect.h), 1.0f);
            if (overlap / area <= 0.02f)
            {
                continue;
            }
            const khse::Annotation& aa = document.annotations[ia];
            const khse::Annotation& ab = document.annotations[ib];
            const KhsePriorityClass ca = ClassifyAnnotationPriority(aa.priority);
            const KhsePriorityClass cb = ClassifyAnnotationPriority(ab.priority);
            std::size_t lower = ib;
            if (ca > cb || (ca == cb && aa.priority < ab.priority))
            {
                lower = ia;
            }
            // P0 is a scene title / subject name; never hide it for a peer.
            if (ClassifyAnnotationPriority(
                    document.annotations[lower].priority)
                == KhsePriorityClass::P0)
            {
                continue;
            }
            placements[lower].drawn = false;
            out.items[lower].onScreen = false;
            out.items[lower].hiddenByPriority = true;
            if (out.items[lower].clipped)
            {
                --out.clippedCount;
            }
            out.missingGlyphCount -= placements[lower].missingGlyphs;
            --out.onScreenCount;
            ++out.hiddenByPriorityCount;
        }
    }

    // Recount label-label collisions on the final boxes. Counting at placement
    // time only saw earlier labels, so a later peer could collide unnoticed;
    // and a box over the subject keep-out is reported as subjectOverlap, never
    // as a peer collision.
    out.overlappingCount = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        placements[i].overlapping = false;
    }
    for (std::size_t a = 0; a < count; ++a)
    {
        if (!placements[a].drawn)
        {
            continue;
        }
        for (std::size_t b = a + 1; b < count; ++b)
        {
            if (!placements[b].drawn)
            {
                continue;
            }
            if (placements[a].rect.OverlapArea(placements[b].rect) > 1.0f)
            {
                placements[a].overlapping = true;
                placements[b].overlapping = true;
            }
        }
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!placements[i].drawn)
        {
            continue;
        }
        out.items[i].overlapping = placements[i].overlapping;
        if (placements[i].overlapping)
        {
            ++out.overlappingCount;
        }
    }

    // Runs are emitted in document order so the draw order never depends on
    // priority, and a stable screenshot is independent of layout internals.
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!placements[i].drawn)
        {
            continue;
        }
        out.runs.push_back(placements[i].run);
        const khse::Annotation& annotation = document.annotations[i];
        if (!IsWorldPlacement(annotation.placement))
        {
            continue;
        }
        AppendLeader(out, placements[i].rect, placements[i].subject,
                     placements[i].subjectRadius, annotation.leader,
                     LeaderColor(placements[i].run.color, 0.55f), 4.0f * dpr,
                     std::max(1.0f, dpr));
    }

    return true;
}

// --- Annotation Manager ----------------------------------------------------

KhsePriorityClass ClassifyAnnotationPriority(int priority)
{
    if (priority >= 9)
    {
        return KhsePriorityClass::P0;
    }
    if (priority >= 7)
    {
        return KhsePriorityClass::P1;
    }
    if (priority >= 4)
    {
        return KhsePriorityClass::P2;
    }
    return KhsePriorityClass::P3;
}

namespace
{

constexpr float kPi = 3.14159265358979323846f;

// Default normalized slot for fixed-screen labels that omit screen_position.
glm::vec2 DefaultSlotForType(const std::string& type)
{
    if (type == "scene_title")
    {
        return glm::vec2(0.5f, 0.08f);
    }
    if (type == "annotation_note")
    {
        return glm::vec2(0.14f, 0.90f);
    }
    if (type == "data_label")
    {
        return glm::vec2(0.84f, 0.16f);
    }
    if (type == "phase_label")
    {
        return glm::vec2(0.5f, 0.92f);
    }
    return glm::vec2(0.5f, 0.5f);
}

float DirectionAngleDegrees(const glm::vec3& a, const glm::vec3& b)
{
    const float la = glm::length(a);
    const float lb = glm::length(b);
    if (la < 1.0e-5f || lb < 1.0e-5f)
    {
        return 0.0f;
    }
    const float cosine =
        glm::clamp(glm::dot(a / la, b / lb), -1.0f, 1.0f);
    return std::acos(cosine) * 180.0f / kPi;
}

float EaseFactor(float dt, float tau)
{
    if (dt <= 0.0f)
    {
        return 0.0f;
    }
    const float clamped = std::max(tau, 1.0e-3f);
    return 1.0f - std::exp(-dt / clamped);
}

} // namespace

struct KhseAnnotationManager::Impl
{
    struct Label
    {
        std::string id;
        TextRun run;
        float width = 0.0f;
        float height = 0.0f;
        int missingGlyphs = 0;
        bool windowVisible = false;
        bool anchorValid = false;
        glm::vec2 anchor{0.0f};
        // Leader end: the named body's projected origin and radius. `anchor`
        // includes the document's local offset (often a gap above the body in
        // world units); the leader must land on the body itself so a close-up
        // camera does not leave it pointing at empty space.
        glm::vec2 subject{0.0f};
        float subjectRadius = 0.0f;

        bool placed = false;
        bool hiddenByPriority = false;
        bool pendingMove = false;
        glm::vec2 pendingTarget{0.0f};
        // Screen offset from the anchor chosen at layout time. A world
        // label keeps it while the anchor moves, so the text rides the
        // subject instead of staying behind as the leader stretches.
        glm::vec2 followOffset{0.0f};
        // Velocity carried by the critically damped follower. Resetting it
        // at every snap/move keeps a relayout from inheriting old momentum.
        glm::vec2 followVelocity{0.0f};
        // Previous anchor, used to measure how fast the label has to travel
        // so the follower can shorten its smoothing time on fast motion.
        glm::vec2 followAnchor{0.0f};
        bool followAnchorValid = false;
        // Relayout animation state. Transitions use a fixed duration (not an
        // exponential tail) so a label is guaranteed to be settled after
        // `transitionSeconds`; every position change outside that window is
        // therefore drift.
        glm::vec2 moveFrom{0.0f};
        float moveElapsed = 0.0f;
        float moveDuration = 0.0f;
        glm::vec2 target{0.0f};
        glm::vec2 rect{0.0f};
        bool rectValid = false;
        float alpha = 0.0f;
        float settleTime = 0.0f;
        float hiddenSince = 0.0f;
        // Overlap-hide state: how long the box has been overlapped (hide
        // hysteresis) and how long it has been clear while hidden (reveal
        // hysteresis).
        float occludedAccum = 0.0f;
        float clearAccum = 0.0f;
        bool occludedThisFrame = false;
        bool clipped = false;
        bool overlapping = false;
        bool subjectOverlap = false;
    };

    std::vector<Label> labels;
    std::vector<std::string> ids;
    bool initialized = false;
    bool pendingEpoch = false;
    // Extra seconds consumed by the next Layout for hide/fade/transition
    // timers without advancing scene time (still-capture settling).
    float pendingSettle = 0.0f;
    float lastTime = 0.0f;
    int lastWidth = 0;
    int lastHeight = 0;
    float lastDpr = 0.0f;
    bool lastMetricsLoaded = false;
    std::size_t lastGlyphCount = 0;
    bool haveCamera = false;
    glm::vec3 lastCameraPosition{0.0f};
    glm::vec3 lastCameraTarget{0.0f};
    bool locked = false;
    int epochCount = 0;
    int severeRelayouts = 0;
    KhseAnnotationStabilityOptions stability;

    static Rect ClampTopLeft(const glm::vec2& topLeft, float w, float h,
                             float margin, int width, int height,
                             bool& clamped)
    {
        return ClampRect(Rect{topLeft.x, topLeft.y, w, h}, margin, width,
                         height, clamped);
    }

    // Places label `index` among `occupied`. Returns false when the label must
    // be suppressed (P2 severe / P3 cramped); `suppress` distinguishes that
    // from an unresolvable anchor. `preferNear`, when set, orders the
    // candidates by distance to that point instead of by distance to the
    // anchor; the leash re-placement uses it to move the text as little as
    // possible.
    bool Place(const khse::Document& document, std::size_t index,
               const std::vector<Rect>& occupied, int width, int height,
               float margin, float gap, Rect& out, bool& clamped,
               bool& freeSpot, float& overlap, bool& suppress,
               const glm::vec2* preferNear = nullptr)
    {
        Label& label = labels[index];
        const khse::Annotation& annotation = document.annotations[index];
        suppress = false;
        if (!label.anchorValid)
        {
            return false;
        }
        const float w = label.width;
        const float h = label.height;
        const float frameWidth = static_cast<float>(width);
        const float frameHeight = static_cast<float>(height);

        std::vector<glm::vec2> candidates;
        if (annotation.placement == "fixed_screen")
        {
            if (annotation.hasScreenPosition)
            {
                const glm::vec2 center(annotation.screenX * frameWidth,
                                       annotation.screenY * frameHeight);
                candidates.push_back(glm::vec2(center.x - w * 0.5f,
                                               center.y - h * 0.5f));
            }
            else
            {
                const glm::vec2 center = DefaultSlotForType(annotation.type);
                candidates.push_back(glm::vec2(
                    center.x * frameWidth - w * 0.5f,
                    center.y * frameHeight - h * 0.5f));
            }
        }
        else if (annotation.placement == "screen_anchored_with_leader")
        {
            // Try close to the anchor first so the leader stays short. The
            // chosen slot is locked, so camera motion moves only the leader,
            // never the text. When no near slot is clear, Place reports no
            // free spot and the priority ladder decides (P3 hides rather than
            // dragging a leader across the frame).
            if (annotation.hasScreenPosition)
            {
                const glm::vec2 center(annotation.screenX * frameWidth,
                                       annotation.screenY * frameHeight);
                candidates.push_back(glm::vec2(center.x - w * 0.5f,
                                               center.y - h * 0.5f));
            }
            const std::vector<glm::vec2> ring =
                BuildCandidates(label.anchor, w, h, gap);
            candidates.insert(candidates.end(), ring.begin(), ring.end());
            if (!annotation.hasScreenPosition)
            {
                std::stable_sort(
                    candidates.begin(), candidates.end(),
                    [&](const glm::vec2& a, const glm::vec2& b)
                    {
                        const glm::vec2 ca(a.x + w * 0.5f, a.y + h * 0.5f);
                        const glm::vec2 cb(b.x + w * 0.5f, b.y + h * 0.5f);
                        return glm::length(ca - label.anchor)
                            < glm::length(cb - label.anchor);
                    });
            }
        }
        else
        {
            // world_anchored and world_billboard share the candidate ring.
            // KHSE text is a screen-space overlay, so a billboard label is
            // camera-facing by construction; it differs only in intent.
            candidates = BuildCandidates(label.anchor, w, h, gap);
        }

        if (preferNear != nullptr)
        {
            const glm::vec2 pivot = *preferNear;
            std::stable_sort(
                candidates.begin(), candidates.end(),
                [&](const glm::vec2& a, const glm::vec2& b)
                {
                    const glm::vec2 ca(a.x + w * 0.5f, a.y + h * 0.5f);
                    const glm::vec2 cb(b.x + w * 0.5f, b.y + h * 0.5f);
                    return glm::length(ca - pivot) < glm::length(cb - pivot);
                });
        }

        const RectChoice choice = ChooseRect(candidates, w, h, margin, width,
                                             height, occupied,
                                             annotation.avoid, gap * 0.4f);
        if (!choice.has)
        {
            return false;
        }
        if (annotation.avoid && !choice.freeSpot)
        {
            const float area = std::max(w * h, 1.0f);
            const float ratio = choice.overlap / area;
            const KhsePriorityClass priorityClass =
                ClassifyAnnotationPriority(annotation.priority);
            if (priorityClass == KhsePriorityClass::P3
                || (priorityClass == KhsePriorityClass::P2
                    && ratio > 0.35f))
            {
                suppress = true;
                return false;
            }
        }
        out = choice.rect;
        clamped = choice.clamped;
        freeSpot = choice.freeSpot;
        overlap = choice.overlap;
        return true;
    }

    void RefreshLabels(const khse::Document& document, const khse::Pose& pose,
                       const glm::mat4& viewProjection, float time, float dpr,
                       int width, int height,
                       const TextAtlasMetrics& metrics,
                       const KhseAnnotationLayoutOptions& options)
    {
        for (std::size_t i = 0; i < labels.size(); ++i)
        {
            Label& label = labels[i];
            const khse::Annotation& annotation = document.annotations[i];
            label.windowVisible =
                KhseAnnotationVisibleAt(document, annotation, time);
            if (!label.windowVisible)
            {
                label.anchorValid = false;
                label.hiddenByPriority = false;
                label.pendingMove = false;
                label.occludedAccum = 0.0f;
                label.occludedThisFrame = false;
                continue;
            }

            // A fixed_screen label owns a screen slot, not a world point: it
            // must stay visible even when its (optional) anchor moves off
            // frame, e.g. a scene title during a close-up shot.
            if (annotation.placement == "fixed_screen")
            {
                label.anchorValid = true;
                label.anchor = glm::vec2(
                    annotation.screenX * static_cast<float>(width),
                    annotation.screenY * static_cast<float>(height));
                label.subject = label.anchor;
                label.subjectRadius = 0.0f;
            }
            else
            {
                khse::Vec3 world;
                glm::vec2 anchorPixels;
                if (!khse::EvaluateAnnotationWorld(document, pose, annotation,
                                                   world)
                    || !ProjectPoint(viewProjection, world, width, height,
                                     anchorPixels))
                {
                    label.anchorValid = false;
                    continue;
                }
                label.anchorValid = true;
                label.anchor = anchorPixels;
                const LeaderSubject leaderSubject = EvaluateLeaderSubject(
                    document, pose, viewProjection, annotation, anchorPixels,
                    width, height);
                label.subject = leaderSubject.point;
                label.subjectRadius = leaderSubject.radius;
            }

            TextRun run;
            run.utf8 = annotation.text;
            run.align = scene::TextAlign::Left;
            run.pixelSize =
                std::clamp(annotation.size * dpr, 8.0f, 96.0f * dpr);
            run.maxWidth = std::max(annotation.maxWidth, 32.0f) * dpr;
            run.maxLines = std::max(1, options.maxLines);
            const glm::vec3 color = annotation.color != 0u
                ? KhseLinearColor(annotation.color)
                : KhseLinearColor(0xFFFFFFu);
            run.color = glm::vec4(color, 0.96f);

            TextLayout layout;
            if (metrics.loaded && !metrics.glyphs.empty() && metrics.size > 0)
            {
                layout = LayoutText(metrics, run);
            }
            else
            {
                layout = EstimateLayout(run.utf8, run);
            }
            label.run = run;
            label.width = std::max(LayoutWidth(layout), 1.0f);
            label.height = std::max(layout.height, run.pixelSize * 0.5f);
            label.missingGlyphs =
                std::min(layout.missingGlyphs, kMaxMissingReported);
        }
    }

    void Rebuild(const khse::Document& document, float time, int width,
                 int height, float dpr, float margin, float gap,
                 const KhseAnnotationLayoutOptions& options, bool snap)
    {
        std::vector<Rect> occupied;
        if (options.reserveDockCorner)
        {
            const float dockCenter = 136.0f * dpr;
            const float dockRadius = 72.0f * dpr;
            occupied.push_back(Rect{dockCenter - dockRadius - margin,
                                    dockCenter - dockRadius - margin,
                                    dockRadius * 2.0f + margin * 2.0f,
                                    dockRadius * 2.0f + margin * 2.0f});
        }
        for (const glm::vec4& box : options.keepOut)
        {
            if (box.z > 0.0f && box.w > 0.0f)
            {
                occupied.push_back(Rect{box.x, box.y, box.z, box.w});
            }
        }
        const std::size_t furnitureCount = occupied.size();

        std::vector<std::size_t> order;
        order.reserve(labels.size());
        for (std::size_t i = 0; i < labels.size(); ++i)
        {
            Label& label = labels[i];
            label.placed = false;
            label.hiddenByPriority = false;
            label.pendingMove = false;
            label.occludedAccum = 0.0f;
            label.occludedThisFrame = false;
            if (label.windowVisible && label.anchorValid)
            {
                order.push_back(i);
            }
        }
        std::stable_sort(
            order.begin(), order.end(),
            [&](std::size_t a, std::size_t b)
            {
                const int pa = document.annotations[a].priority;
                const int pb = document.annotations[b].priority;
                if (pa != pb)
                {
                    return pa > pb;
                }
                return a < b;
            });

        for (std::size_t index : order)
        {
            Label& label = labels[index];
            const khse::Annotation& annotation = document.annotations[index];
            Rect placed;
            bool clamped = false;
            bool freeSpot = false;
            float overlap = 0.0f;
            bool suppress = false;
            bool have = false;
            // Hysteresis: a camera cut or a label entering its window must
            // not reshuffle a pinned label that is still valid where it is.
            // World labels are always re-solved: their box must sit next to
            // the anchor after a cut, not at the slot it happened to own in
            // the previous shot.
            const bool ridesAnchor = IsWorldPlacement(annotation.placement);
            if (!ridesAnchor && !snap && label.rectValid && label.width > 0.0f)
            {
                bool clampNow = false;
                const Rect current =
                    ClampTopLeft(label.rect, label.width, label.height, margin,
                                 width, height, clampNow);
                float worst = 0.0f;
                bool blocked = false;
                const float area =
                    std::max(label.width * label.height, 1.0f);
                for (const Rect& other : occupied)
                {
                    worst = std::max(worst,
                                     current.OverlapArea(other) / area);
                    blocked = blocked || current.Intersects(other, gap * 0.4f);
                }
                if (!annotation.avoid || (!blocked && worst <= 0.0f))
                {
                    placed = current;
                    clamped = clampNow;
                    freeSpot = true;
                    have = true;
                }
            }
            if (!have && !Place(document, index, occupied, width, height,
                               margin, gap, placed, clamped, freeSpot, overlap,
                               suppress))
            {
                if (suppress)
                {
                    label.hiddenByPriority = true;
                    label.hiddenSince = time;
                    label.alpha = snap ? 0.0f : label.alpha;
                }
                continue;
            }

            label.placed = true;
            label.hiddenByPriority = false;
            label.clipped = clamped;
            label.overlapping = annotation.avoid
                && IntersectsPlacedLabel(placed, occupied, furnitureCount,
                                         gap * 0.4f);
            label.subjectOverlap = annotation.avoid
                && IntersectsSubjectKeepOut(placed, options);
            label.target = glm::vec2(placed.x, placed.y);
            label.settleTime = time;
            label.followOffset = glm::vec2(
                label.target.x + label.width * 0.5f - label.anchor.x,
                label.target.y + label.height * 0.5f - label.anchor.y);
            if (snap || !label.rectValid)
            {
                label.rect = label.target;
                label.rectValid = true;
                label.pendingMove = false;
                label.followVelocity = glm::vec2(0.0f);
                label.followAnchorValid = false;
                label.alpha = snap ? 1.0f : label.alpha;
            }
            else
            {
                BeginMove(label, label.target);
            }
            if (annotation.avoid)
            {
                occupied.push_back(placed);
            }
        }
    }

    bool IsActive(std::size_t index) const
    {
        const Label& label = labels[index];
        return label.windowVisible && label.anchorValid && label.placed;
    }

    void AddBaseOccupied(const KhseAnnotationLayoutOptions& options, float dpr,
                         float margin, std::vector<Rect>& occupied) const
    {
        if (options.reserveDockCorner)
        {
            const float dockCenter = 136.0f * dpr;
            const float dockRadius = 72.0f * dpr;
            occupied.push_back(Rect{dockCenter - dockRadius - margin,
                                    dockCenter - dockRadius - margin,
                                    dockRadius * 2.0f + margin * 2.0f,
                                    dockRadius * 2.0f + margin * 2.0f});
        }
        for (const glm::vec4& box : options.keepOut)
        {
            if (box.z > 0.0f && box.w > 0.0f)
            {
                occupied.push_back(Rect{box.x, box.y, box.z, box.w});
            }
        }
    }

    // Relayout moves are animated over a fixed duration so they always
    // finish (an exponential ease has an unbounded tail, which showed up as
    // residual "drift" seconds after a camera cut).
    void BeginMove(Label& label, const glm::vec2& target)
    {
        label.followVelocity = glm::vec2(0.0f);
        label.followAnchorValid = false;
        if (!label.rectValid)
        {
            label.rect = target;
            label.rectValid = true;
            label.pendingMove = false;
            return;
        }
        label.moveFrom = label.rect;
        label.pendingTarget = target;
        label.target = target;
        label.moveElapsed = 0.0f;
        label.moveDuration = std::max(stability.transitionSeconds, 1.0e-3f);
        label.pendingMove = true;
    }

    void UpdateMotion(const khse::Document& document, float time, float dt,
                      int width, int height, float dpr, float margin,
                      float gap,
                      const KhseAnnotationLayoutOptions& options)
    {
        const float fadeFactor = EaseFactor(dt, stability.fadeSeconds);
        for (std::size_t i = 0; i < labels.size(); ++i)
        {
            Label& label = labels[i];
            if (!label.windowVisible)
            {
                label.alpha += (0.0f - label.alpha) * fadeFactor;
                continue;
            }
            if (!label.anchorValid)
            {
                label.alpha += (0.0f - label.alpha) * fadeFactor;
                continue;
            }
            if (label.rectValid && label.pendingMove)
            {
                label.moveElapsed += dt;
                const float progress = label.moveDuration > 1.0e-4f
                    ? std::min(1.0f, label.moveElapsed / label.moveDuration)
                    : 1.0f;
                const float eased = progress * progress
                    * (3.0f - 2.0f * progress);
                label.rect =
                    label.moveFrom + (label.pendingTarget - label.moveFrom) * eased;
                label.target = label.pendingTarget;
                if (progress >= 1.0f)
                {
                    label.rect = label.pendingTarget;
                    label.pendingMove = false;
                    label.moveElapsed = 0.0f;
                    label.settleTime = time;
                }
            }
            // A world callout rides the geometry it names. The box keeps the
            // screen offset chosen at layout time and is carried by the
            // anchor, so a planet's label stays beside the planet instead of
            // staying behind while its leader stretches across the frame.
            //
            // The follower is critically damped (SmoothDamp) and its
            // smoothing time adapts to the anchor's screen speed: slow parts
            // get full damping (no jitter), while a fast orbit or a camera
            // sweep gets a short time constant so the trailing distance stays
            // within roughly kFollowLagPixels instead of half a screen.
            const khse::Annotation& annotation = document.annotations[i];
            // Hidden labels keep riding their anchors too: the text is not
            // drawn, so it may move for free, and when the priority pass
            // reveals it again it is already beside its subject instead of
            // gliding in from the spot where it was hidden.
            if (IsWorldPlacement(annotation.placement) && label.placed
                && label.rectValid && !label.pendingMove)
            {
                const glm::vec2 half(label.width * 0.5f,
                                     label.height * 0.5f);
                const glm::vec2 center(label.rect.x + half.x,
                                       label.rect.y + half.y);
                const glm::vec2 desired = label.anchor + label.followOffset;
                // SmoothDamp (Game Programming Gems 4): critically damped
                // spring with an explicit velocity state.
                float tau = kFollowTauSeconds;
                if (label.followAnchorValid && dt > 1.0e-5f)
                {
                    const float speed = glm::length(label.anchor
                                                    - label.followAnchor)
                        / dt;
                    const float maxLag = kFollowLagPixels * dpr;
                    tau = std::clamp(maxLag / std::max(speed, 1.0f),
                                     kFollowMinTauSeconds, kFollowTauSeconds);
                }
                label.followAnchor = label.anchor;
                label.followAnchorValid = true;
                const float omega = 2.0f / tau;
                const float x = omega * dt;
                const float decay =
                    1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
                const glm::vec2 change = center - desired;
                const glm::vec2 impulse =
                    (label.followVelocity + omega * change) * dt;
                label.followVelocity =
                    (label.followVelocity - omega * impulse) * decay;
                const glm::vec2 next =
                    desired + (change + impulse) * decay;
                bool clamped = false;
                const Rect box = ClampRect(
                    Rect{next.x - half.x, next.y - half.y, label.width,
                         label.height},
                    margin, width, height, clamped);
                if (clamped)
                {
                    // The box is parked at the viewport edge; do not store
                    // outward momentum that would fling it when the anchor
                    // comes back into view.
                    label.followVelocity = glm::vec2(0.0f);
                }
                label.rect = glm::vec2(box.x, box.y);
                label.target = label.rect;
                label.clipped = clamped;
            }
            if (label.hiddenByPriority)
            {
                // Covered text vanishes at once. A slow fade would leave two
                // labels printed on top of each other for ~0.5 s, which is
                // the exact overlap this policy exists to remove. Coming
                // back still fades in, so reveals are soft.
                label.alpha = 0.0f;
            }
            else if (label.placed)
            {
                label.alpha += (1.0f - label.alpha) * fadeFactor;
            }
        }
        ResolveOverlaps(document, time, dt);
        RepositionDrifted(document, time, width, height, dpr, margin, gap,
                          options);
        PlaceUnplacedLabels(document, time, width, height, dpr, margin, gap,
                            options);
    }

    // A world label normally rides its anchor, so this is a stranded-label
    // safety net: a box clamped against a viewport edge while its subject
    // keeps moving can end up farther than the leash allows. Once that
    // happens the box is moved to the clear slot closest to its current
    // position, animated over the normal transition, and the follow offset is
    // re-based on the new slot. The cooldown keeps a continuously moving
    // subject from triggering this every frame.
    void RepositionDrifted(const khse::Document& document, float time,
                           int width, int height, float dpr, float margin,
                           float gap,
                           const KhseAnnotationLayoutOptions& options)
    {
        if (locked)
        {
            return;
        }
        const float leash = stability.maxLeaderFraction
            * static_cast<float>(std::min(width, height));
        if (leash <= 0.0f)
        {
            return;
        }
        for (std::size_t i = 0; i < labels.size(); ++i)
        {
            Label& label = labels[i];
            const khse::Annotation& annotation = document.annotations[i];
            if (!label.placed || label.pendingMove || label.hiddenByPriority
                || !label.windowVisible || !label.anchorValid
                || !IsWorldPlacement(annotation.placement))
            {
                continue;
            }
            if (time - label.settleTime
                < stability.repositionCooldownSeconds)
            {
                continue;
            }
            const glm::vec2 min(label.rect.x, label.rect.y);
            const glm::vec2 max(label.rect.x + label.width,
                                label.rect.y + label.height);
            const glm::vec2 nearest = glm::clamp(label.anchor, min, max);
            if (glm::length(label.anchor - nearest) <= leash)
            {
                continue;
            }
            std::vector<Rect> occupied;
            AddBaseOccupied(options, dpr, margin, occupied);
            const std::size_t furnitureCount = occupied.size();
            for (std::size_t j = 0; j < labels.size(); ++j)
            {
                if (j == i)
                {
                    continue;
                }
                const Label& other = labels[j];
                if (other.placed && !other.hiddenByPriority
                    && other.windowVisible && other.anchorValid)
                {
                    occupied.push_back(Rect{other.rect.x, other.rect.y,
                                            other.width, other.height});
                }
            }
            Rect placed;
            bool clamped = false;
            bool freeSpot = false;
            bool suppress = false;
            float overlap = 0.0f;
            const glm::vec2 currentCenter(
                label.rect.x + label.width * 0.5f,
                label.rect.y + label.height * 0.5f);
            if (!Place(document, i, occupied, width, height, margin, gap,
                       placed, clamped, freeSpot, overlap, suppress,
                       &currentCenter))
            {
                continue; // no clear slot; keep the longer leader
            }
            BeginMove(label, glm::vec2(placed.x, placed.y));
            label.followOffset = glm::vec2(
                placed.x + label.width * 0.5f - label.anchor.x,
                placed.y + label.height * 0.5f - label.anchor.y);
            label.clipped = clamped;
            label.overlapping = IntersectsPlacedLabel(
                Rect{placed.x, placed.y, placed.w, placed.h}, occupied,
                furnitureCount, gap * 0.4f);
            label.subjectOverlap = IntersectsSubjectKeepOut(placed, options);
            label.settleTime = time;
        }
    }

    // Collision response is hide-only. Labels never move because of a peer:
    // the lower-priority label of an overlapping pair is hidden and comes
    // back in place when the pair separates. A hidden label keeps its own
    // box, so separation is measured at the positions the labels own.
    void ResolveOverlaps(const khse::Document& document, float time, float dt)
    {
        if (locked)
        {
            return;
        }
        std::vector<std::size_t> active;
        active.reserve(labels.size());
        for (std::size_t i = 0; i < labels.size(); ++i)
        {
            labels[i].occludedThisFrame = false;
            if (IsActive(i))
            {
                active.push_back(i);
            }
        }
        const auto classOf = [&](std::size_t index)
        {
            return ClassifyAnnotationPriority(
                document.annotations[index].priority);
        };
        for (std::size_t a = 0; a < active.size(); ++a)
        {
            for (std::size_t b = a + 1; b < active.size(); ++b)
            {
                const std::size_t ia = active[a];
                const std::size_t ib = active[b];
                const Label& la = labels[ia];
                const Label& lb = labels[ib];
                const Rect ra{la.rect.x, la.rect.y, la.width, la.height};
                const Rect rb{lb.rect.x, lb.rect.y, lb.width, lb.height};
                const float overlap = ra.OverlapArea(rb);
                if (overlap <= 0.0f)
                {
                    continue;
                }
                const float area = std::max(
                    std::min(ra.w * ra.h, rb.w * rb.h), 1.0f);
                if (overlap / area <= stability.hideOverlapRatio)
                {
                    continue;
                }
                std::size_t lower = ib;
                if (classOf(ia) > classOf(ib)
                    || (classOf(ia) == classOf(ib)
                        && document.annotations[ia].priority
                            < document.annotations[ib].priority))
                {
                    lower = ia;
                }
                const std::size_t higher = lower == ia ? ib : ia;
                // A hidden label is not drawn, so it cannot occlude anyone.
                // The pair still keeps the lower one hidden (occludedThisFrame)
                // while its drawn partner remains on top of it.
                if (labels[higher].hiddenByPriority)
                {
                    continue;
                }
                // P0 is a scene title / subject name; it is never hidden for
                // a peer. (Two P0 labels may overlap; epoch layout avoids it.)
                if (classOf(lower) == KhsePriorityClass::P0)
                {
                    continue;
                }
                labels[lower].occludedThisFrame = true;
            }
        }

        for (std::size_t i : active)
        {
            Label& label = labels[i];
            if (label.hiddenByPriority)
            {
                if (label.occludedThisFrame)
                {
                    label.clearAccum = 0.0f;
                    continue;
                }
                if (time - label.hiddenSince < stability.minHiddenSeconds)
                {
                    continue;
                }
                label.clearAccum += dt;
                if (label.clearAccum < stability.revealHoldSeconds)
                {
                    continue;
                }
                // Reappear where the label belongs now. World labels kept
                // following their anchors while hidden; fixed labels still
                // own their slot, so neither needs a relocation here.
                if (label.rectValid)
                {
                    label.hiddenByPriority = false;
                    label.clearAccum = 0.0f;
                    label.settleTime = time;
                    label.overlapping = false;
                }
                continue;
            }
            if (!label.occludedThisFrame)
            {
                label.occludedAccum = 0.0f;
                continue;
            }
            label.occludedAccum += dt;
            if (label.occludedAccum < stability.hideHoldSeconds)
            {
                continue;
            }
            label.hiddenByPriority = true;
            label.hiddenSince = time;
            label.pendingMove = false;
            // Covered text vanishes in the same frame the decision is made.
            // The per-frame fade runs before ResolveOverlaps, so relying on
            // it would leave the label drawn for one more frame.
            label.alpha = 0.0f;
            label.occludedAccum = 0.0f;
            label.clearAccum = 0.0f;
        }
    }

    // Labels whose anchor became valid after the last epoch (or that were
    // suppressed at the epoch) get a box here. Placed labels are never moved
    // by this pass; overlap-hide owns them.
    void PlaceUnplacedLabels(const khse::Document& document, float time,
                             int width, int height, float dpr, float margin,
                             float gap,
                             const KhseAnnotationLayoutOptions& options)
    {
        if (locked)
        {
            return;
        }
        std::vector<Rect> activeRects;
        for (std::size_t i = 0; i < labels.size(); ++i)
        {
            const Label& label = labels[i];
            if (IsActive(i) && !label.hiddenByPriority)
            {
                activeRects.push_back(
                    Rect{label.rect.x, label.rect.y, label.width, label.height});
            }
        }
        for (std::size_t i = 0; i < labels.size(); ++i)
        {
            Label& label = labels[i];
            if (!label.windowVisible || !label.anchorValid || label.placed)
            {
                continue;
            }
            if (label.hiddenByPriority
                && time - label.hiddenSince < stability.minHiddenSeconds)
            {
                continue;
            }
            std::vector<Rect> occupied;
            AddBaseOccupied(options, dpr, margin, occupied);
            const std::size_t furnitureCount = occupied.size();
            occupied.insert(occupied.end(), activeRects.begin(),
                            activeRects.end());
            Rect placed;
            bool clamped = false;
            bool freeSpot = false;
            float overlap = 0.0f;
            bool suppress = false;
            if (!Place(document, i, occupied, width, height, margin, gap,
                       placed, clamped, freeSpot, overlap, suppress))
            {
                if (suppress && !label.hiddenByPriority)
                {
                    label.hiddenByPriority = true;
                    label.hiddenSince = time;
                }
                continue;
            }
            label.hiddenByPriority = false;
            label.placed = true;
            label.clipped = clamped;
            label.overlapping = IntersectsPlacedLabel(
                Rect{placed.x, placed.y, placed.w, placed.h}, occupied,
                furnitureCount, gap * 0.4f);
            label.subjectOverlap = IntersectsSubjectKeepOut(placed, options);
            label.target = glm::vec2(placed.x, placed.y);
            label.followOffset = glm::vec2(
                placed.x + label.width * 0.5f - label.anchor.x,
                placed.y + label.height * 0.5f - label.anchor.y);
            label.settleTime = time;
            // New labels fade in where they belong instead of sliding from a
            // stale position in an older shot.
            label.rect = label.target;
            label.rectValid = true;
            label.pendingMove = false;
            label.followVelocity = glm::vec2(0.0f);
            label.followAnchorValid = false;
            label.alpha = 0.0f;
            label.occludedAccum = 0.0f;
            label.clearAccum = 0.0f;
        }
    }

    void Emit(const khse::Document& document, KhseAnnotationFrame& out,
              float dpr) const
    {
        const std::size_t count = labels.size();
        out.items.resize(count);
        // Drawable labels, for the symmetric collision recount below: a later
        // label may have landed on an earlier one without the earlier placement
        // ever seeing it.
        std::vector<std::size_t> drawable;
        for (std::size_t i = 0; i < count; ++i)
        {
            const Label& label = labels[i];
            if (label.windowVisible && label.anchorValid && label.placed
                && label.alpha > 0.01f)
            {
                drawable.push_back(i);
            }
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            const Label& label = labels[i];
            KhseAnnotationStatus& status = out.items[i];
            status.id = label.id;
            status.visible = label.windowVisible;
            status.hiddenByPriority = label.hiddenByPriority
                && label.windowVisible;
            status.missingGlyphs = label.missingGlyphs;
            if (!label.windowVisible)
            {
                continue;
            }
            ++out.visibleCount;
            if (label.hiddenByPriority)
            {
                ++out.hiddenByPriorityCount;
            }
            status.anchor = label.anchor;
            status.anchorValid = label.anchorValid;
            if (!label.anchorValid)
            {
                continue;
            }
            if (!label.placed || label.alpha <= 0.01f)
            {
                continue;
            }

            status.onScreen = true;
            status.subject = label.subject;
            status.subjectRadius = label.subjectRadius;
            status.rect = glm::vec4(label.rect.x, label.rect.y, label.width,
                                    label.height);
            status.moving = label.pendingMove;
            status.clipped = label.clipped;
            const Rect own{label.rect.x, label.rect.y, label.width,
                           label.height};
            bool peerCollision = false;
            for (std::size_t j : drawable)
            {
                if (j == i)
                {
                    continue;
                }
                const Label& other = labels[j];
                const Rect theirs{other.rect.x, other.rect.y, other.width,
                                  other.height};
                if (own.OverlapArea(theirs) > 1.0f)
                {
                    peerCollision = true;
                    break;
                }
            }
            status.overlapping = peerCollision;
            status.subjectOverlap = label.subjectOverlap;
            ++out.onScreenCount;
            if (label.clipped)
            {
                ++out.clippedCount;
            }
            if (peerCollision)
            {
                ++out.overlappingCount;
            }
            if (label.subjectOverlap)
            {
                ++out.subjectOverlapCount;
            }
            out.missingGlyphCount += label.missingGlyphs;

            TextRun run = label.run;
            run.anchor = label.rect;
            run.color.a *= std::max(0.0f, std::min(1.0f, label.alpha));
            out.runs.push_back(run);

            const khse::Annotation& annotation = document.annotations[i];
            if (IsWorldPlacement(annotation.placement))
            {
                AppendLeader(out, Rect{label.rect.x, label.rect.y, label.width,
                                       label.height},
                             label.subject, label.subjectRadius,
                             annotation.leader,
                             LeaderColor(run.color, 0.55f), 4.0f * dpr,
                             std::max(1.0f, dpr));
            }
        }
        out.relayoutCount = epochCount;
    }
};

KhseAnnotationManager::KhseAnnotationManager()
    : impl_(new Impl())
{
}

KhseAnnotationManager::~KhseAnnotationManager() = default;
KhseAnnotationManager::KhseAnnotationManager(
    KhseAnnotationManager&&) noexcept = default;
KhseAnnotationManager& KhseAnnotationManager::operator=(
    KhseAnnotationManager&&) noexcept = default;

void KhseAnnotationManager::Reset()
{
    impl_->labels.clear();
    impl_->ids.clear();
    impl_->initialized = false;
    impl_->pendingEpoch = false;
    impl_->lastTime = 0.0f;
    impl_->lastWidth = 0;
    impl_->lastHeight = 0;
    impl_->lastDpr = 0.0f;
    impl_->lastMetricsLoaded = false;
    impl_->lastGlyphCount = 0;
    impl_->haveCamera = false;
    impl_->epochCount = 0;
    impl_->severeRelayouts = 0;
}

void KhseAnnotationManager::SetStabilityOptions(
    const KhseAnnotationStabilityOptions& options)
{
    impl_->stability = options;
    impl_->stability.hideOverlapRatio =
        std::clamp(options.hideOverlapRatio, 0.0f, 0.99f);
    impl_->stability.hideHoldSeconds =
        std::max(options.hideHoldSeconds, 0.0f);
    impl_->stability.revealHoldSeconds =
        std::max(options.revealHoldSeconds, 0.0f);
    impl_->stability.transitionSeconds =
        std::max(options.transitionSeconds, 1.0e-3f);
    impl_->stability.fadeSeconds = std::max(options.fadeSeconds, 1.0e-3f);
    impl_->stability.seekThresholdSeconds =
        std::max(options.seekThresholdSeconds, 0.05f);
    impl_->stability.minHiddenSeconds =
        std::max(options.minHiddenSeconds, 0.0f);
    impl_->stability.cameraCutDegrees =
        std::clamp(options.cameraCutDegrees, 1.0f, 90.0f);
    impl_->stability.maxLeaderFraction =
        std::clamp(options.maxLeaderFraction, 0.0f, 2.0f);
    impl_->stability.repositionCooldownSeconds =
        std::max(options.repositionCooldownSeconds, 0.0f);
}

const KhseAnnotationStabilityOptions&
KhseAnnotationManager::StabilityOptions() const
{
    return impl_->stability;
}

void KhseAnnotationManager::SetLayoutLocked(bool locked)
{
    impl_->locked = locked;
    // A relayout deferred during the lock runs on the next Layout() call.
}

bool KhseAnnotationManager::LayoutLocked() const
{
    return impl_->locked;
}

void KhseAnnotationManager::Settle(float seconds)
{
    if (seconds > 0.0f)
    {
        impl_->pendingSettle += seconds;
    }
}

int KhseAnnotationManager::RelayoutCount() const
{
    return impl_->epochCount;
}

int KhseAnnotationManager::HiddenByPriorityCount() const
{
    int hidden = 0;
    for (const Impl::Label& label : impl_->labels)
    {
        if (label.hiddenByPriority && label.windowVisible)
        {
            ++hidden;
        }
    }
    return hidden;
}

int KhseAnnotationManager::SevereRelayoutCount() const
{
    return impl_->severeRelayouts;
}

bool KhseAnnotationManager::Layout(const khse::Document& document,
                                   float time, float aspect,
                                   const TextAtlasMetrics& metrics,
                                   const KhseAnnotationLayoutOptions& options,
                                   KhseAnnotationFrame& out,
                                   std::string* error,
                                   const khse::CompiledScene* scene)
{
    out.Clear();
    Impl& impl = *impl_;
    const int width = options.width;
    const int height = options.height;
    if (width <= 0 || height <= 0)
    {
        if (error != nullptr)
        {
            *error = "khse annotations: invalid viewport";
        }
        return false;
    }
    if (document.annotations.empty())
    {
        impl.labels.clear();
        impl.ids.clear();
        impl.initialized = false;
        return true;
    }

    khse::Pose pose;
    khse::CompileError poseError;
    if (!khse::EvaluatePose(document, time, pose, &poseError))
    {
        if (error != nullptr)
        {
            *error = poseError.code + ": " + poseError.message;
        }
        return false;
    }
    khse::CameraState cameraState;
    khse::CompileError cameraError;
    if (!khse::EvaluateCamera(document, time, aspect, cameraState,
                              &cameraError))
    {
        if (error != nullptr)
        {
            *error = cameraError.code + ": " + cameraError.message;
        }
        return false;
    }
    if (scene != nullptr)
    {
        khse::ApplyAutoFraming(document, *scene, pose, aspect, cameraState);
    }

    const float dpr = std::max(options.dpr, 0.5f);
    const float gap = std::max(options.gap, 0.0f) * dpr;
    const float margin = std::max(options.margin, 0.0f) * dpr;
    const glm::mat4 viewProjection =
        KhseToGlm(cameraState.projection) * KhseToGlm(cameraState.view);

    // Label set change (same ids in the same order means the same slots map
    // onto the same document entries).
    bool setChanged = impl.ids.size() != document.annotations.size();
    if (!setChanged)
    {
        for (std::size_t i = 0; i < document.annotations.size(); ++i)
        {
            if (impl.ids[i] != document.annotations[i].id)
            {
                setChanged = true;
                break;
            }
        }
    }
    const bool firstFrame = !impl.initialized;
    const float settle = firstFrame ? 0.0f : impl.pendingSettle;
    impl.pendingSettle = 0.0f;
    const float dt = firstFrame ? 0.0f : time - impl.lastTime;
    const bool seek = !firstFrame
        && (time + 1.0e-4f < impl.lastTime
            || dt > impl.stability.seekThresholdSeconds);
    const bool viewportChanged = firstFrame || width != impl.lastWidth
        || height != impl.lastHeight || std::abs(dpr - impl.lastDpr) > 1.0e-3f;
    const std::size_t glyphCount = metrics.glyphs.size();
    const bool metricsChanged = firstFrame
        || metrics.loaded != impl.lastMetricsLoaded
        || glyphCount != impl.lastGlyphCount;

    glm::vec3 cameraDirection =
        glm::vec3(cameraState.target.x - cameraState.position.x,
                  cameraState.target.y - cameraState.position.y,
                  cameraState.target.z - cameraState.position.z);
    bool cameraCut = false;
    if (!firstFrame && impl.haveCamera && !seek
        && dt < 0.5f + 1.0e-4f)
    {
        const glm::vec3 previous(
            impl.lastCameraTarget.x - impl.lastCameraPosition.x,
            impl.lastCameraTarget.y - impl.lastCameraPosition.y,
            impl.lastCameraTarget.z - impl.lastCameraPosition.z);
        cameraCut = DirectionAngleDegrees(previous, cameraDirection)
            > impl.stability.cameraCutDegrees;
    }

    if (setChanged)
    {
        impl.labels.assign(document.annotations.size(), Impl::Label{});
        impl.ids.resize(document.annotations.size());
        for (std::size_t i = 0; i < document.annotations.size(); ++i)
        {
            impl.labels[i].id = document.annotations[i].id;
            impl.ids[i] = document.annotations[i].id;
        }
    }
    std::vector<unsigned char> visibleBefore(impl.labels.size(), 0);
    for (std::size_t i = 0; i < impl.labels.size(); ++i)
    {
        visibleBefore[i] = impl.labels[i].windowVisible ? 1 : 0;
    }
    impl.RefreshLabels(document, pose, viewProjection, time, dpr, width,
                       height, metrics, options);
    // A label entering or leaving its time window changes the label set; that
    // is one of the few events that legitimately re-runs layout (spec §5).
    bool visibilityChanged = false;
    if (!firstFrame)
    {
        for (std::size_t i = 0; i < impl.labels.size(); ++i)
        {
            if (visibleBefore[i]
                != static_cast<unsigned char>(
                    impl.labels[i].windowVisible ? 1 : 0))
            {
                visibilityChanged = true;
                break;
            }
        }
    }

    const bool epoch = setChanged || viewportChanged || metricsChanged || seek
        || cameraCut || visibilityChanged;
    const bool rebuild = firstFrame
        || (!impl.locked && (epoch || impl.pendingEpoch))
        || (impl.locked && setChanged);
    if (firstFrame)
    {
        impl.Rebuild(document, time, width, height, dpr, margin, gap, options,
                     true);
        impl.initialized = true;
        impl.epochCount = 1;
        impl.pendingEpoch = false;
    }
    else if (rebuild)
    {
        impl.Rebuild(document, time, width, height, dpr, margin, gap, options,
                     seek);
        ++impl.epochCount;
        impl.pendingEpoch = false;
    }
    else if (epoch)
    {
        // Layout lock defers the relayout; it runs once the lock is released.
        impl.pendingEpoch = true;
    }

    if (!(impl.locked && impl.pendingEpoch))
    {
        impl.UpdateMotion(document, time,
                          std::clamp(dt, 0.0f, 0.25f) + settle, width,
                          height, dpr, margin, gap, options);
    }

    impl.Emit(document, out, dpr);
    out.hiddenByPriorityCount = 0;
    int hidden = 0;
    for (const Impl::Label& label : impl.labels)
    {
        if (label.hiddenByPriority && label.windowVisible)
        {
            ++hidden;
        }
    }
    out.hiddenByPriorityCount = hidden;
    out.relayoutCount = impl.epochCount;

    impl.lastTime = time;
    impl.lastWidth = width;
    impl.lastHeight = height;
    impl.lastDpr = dpr;
    impl.lastMetricsLoaded = metrics.loaded;
    impl.lastGlyphCount = glyphCount;
    impl.lastCameraPosition = glm::vec3(
        cameraState.position.x, cameraState.position.y,
        cameraState.position.z);
    impl.lastCameraTarget = glm::vec3(cameraState.target.x,
                                      cameraState.target.y,
                                      cameraState.target.z);
    impl.haveCamera = true;
    return true;
}

} // namespace klina::hologram::detail
