#include "frontend/hologram/detail/KhseAdapter.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace klina::hologram::detail
{
namespace
{

void SetError(std::string* error, const std::string& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

std::shared_ptr<const MeshResource3D> BuildMeshResource(
    const khse::MeshData& source)
{
    auto resource = std::make_shared<MeshResource3D>();
    resource->vertices.reserve(source.vertices.size());
    resource->indices = source.indices;

    // Area-weighted vertex normals; the wireframe colour pass never shades a
    // surface, but the depth prepass and any future lit path still get sane
    // values. Degenerate vertices fall back to +Y.
    std::vector<glm::vec3> normals(source.vertices.size(), glm::vec3(0.0f));
    for (std::size_t i = 0; i + 2u < source.indices.size(); i += 3u)
    {
        const uint32_t a = source.indices[i];
        const uint32_t b = source.indices[i + 1u];
        const uint32_t c = source.indices[i + 2u];
        if (a >= source.vertices.size() || b >= source.vertices.size()
            || c >= source.vertices.size())
        {
            continue;
        }
        const glm::vec3 pa(source.vertices[a].x, source.vertices[a].y,
                           source.vertices[a].z);
        const glm::vec3 pb(source.vertices[b].x, source.vertices[b].y,
                           source.vertices[b].z);
        const glm::vec3 pc(source.vertices[c].x, source.vertices[c].y,
                           source.vertices[c].z);
        const glm::vec3 face = glm::cross(pb - pa, pc - pa);
        normals[a] += face;
        normals[b] += face;
        normals[c] += face;
    }

    for (std::size_t i = 0; i < source.vertices.size(); ++i)
    {
        const khse::Vec3& point = source.vertices[i];
        glm::vec3 normal = normals[i];
        const float length = glm::length(normal);
        normal = length > 1.0e-8f ? normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
        Vertex vertex;
        vertex.position = glm::vec3(point.x, point.y, point.z);
        vertex.normal = normal;
        vertex.texCoord = glm::vec2(0.0f);
        resource->vertices.push_back(vertex);
    }

    // Every runtime edge is already the feature set in vertex space, so the
    // adaptive shape derivation must not run over a KHSE mesh.
    resource->wireShape =
        source.structuralEdges.empty() ? WireShape::None : WireShape::Edges;
    resource->edges = source.structuralEdges;
    return resource;
}

// --- Deterministic effect sampling ----------------------------------------
// An integer hash, so a particle's phase/offset is a pure function of the
// effect seed and its index. No std::random, no clock: preview and desktop
// produce exactly the same particles at the same scene time.

std::uint32_t MixBits(std::uint32_t value)
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

float HashUnit(std::uint32_t seed, std::uint32_t index,
               std::uint32_t stream)
{
    const std::uint32_t mixed = MixBits(
        seed + index * 0x9e3779b9u + stream * 0x85ebca6bu);
    return static_cast<float>(mixed & 0x00ffffffu) / 16777216.0f;
}

glm::vec3 RandomDirection(std::uint32_t seed, std::uint32_t index,
                          std::uint32_t stream)
{
    const float z = HashUnit(seed, index, stream) * 2.0f - 1.0f;
    const float angle = HashUnit(seed, index, stream + 1u) * 6.2831853f;
    const float radius = std::sqrt(std::max(0.0f, 1.0f - z * z));
    return glm::vec3(radius * std::cos(angle), radius * std::sin(angle), z);
}

int FindObjectIndex(const khse::Document& document, const std::string& id)
{
    for (std::size_t i = 0; i < document.objects.size(); ++i)
    {
        if (document.objects[i].id == id)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// Fades an effect in at its start and out before its end so switching time
// never pops a burst into existence. The end fade is skipped for a one-shot
// scene that draws its effect right up to `duration`: the desktop app holds
// the final pose while the answer keeps being spoken, and fading there left
// the viewer with a bare, apparently frozen skeleton (labels and meshes only).
// A looping scene keeps the fade so its wrap does not pop.
float EffectEnvelope(const khse::Effect& effect, float time,
                     float sceneDuration, bool fadeAtSceneEnd)
{
    if (!(time >= effect.start) || !(time <= effect.end))
    {
        return 0.0f;
    }
    const float fadeIn =
        std::clamp((time - effect.start) / 0.18f, 0.0f, 1.0f);
    const bool reachesSceneEnd = effect.end >= sceneDuration - 1.0e-4f;
    const float fadeOut = reachesSceneEnd && !fadeAtSceneEnd
        ? 1.0f
        : std::clamp((effect.end - time) / 0.35f, 0.0f, 1.0f);
    return fadeIn * fadeOut;
}

bool ProjectToPixels(const Camera3D& camera, int width, int height,
                     float marginPx, const glm::vec3& world,
                     glm::vec2& pixels, float& viewDepth)
{
    const glm::vec4 view = camera.view * glm::vec4(world, 1.0f);
    viewDepth = -view.z;
    if (!(viewDepth > camera.nearPlane))
    {
        return false;
    }
    const glm::vec4 clip = camera.viewProjection * glm::vec4(world, 1.0f);
    if (!(clip.w > 1.0e-4f))
    {
        return false;
    }
    const glm::vec3 ndc(clip.x / clip.w, clip.y / clip.w, clip.z / clip.w);
    if (ndc.z < -1.0f || ndc.z > 1.0f)
    {
        return false;
    }
    pixels.x = (ndc.x * 0.5f + 0.5f) * static_cast<float>(width);
    pixels.y = (0.5f - ndc.y * 0.5f) * static_cast<float>(height);
    return pixels.x >= -marginPx && pixels.x <= static_cast<float>(width) + marginPx
        && pixels.y >= -marginPx
        && pixels.y <= static_cast<float>(height) + marginPx;
}

void AppendParticles(const khse::Document& document,
                     const khse::Effect& effect,
                     const std::vector<glm::mat4>& worldMatrices,
                     const khse::Pose& pose, float time, float dpr,
                     float exposure, float particleScale,
                     const Camera3D& camera, int width, int height,
                     Frame3D& frame)
{
    const khse::ParticleEffect& spec = effect.particles;
    const float envelope = EffectEnvelope(effect, time,
        document.scene.duration, document.scene.loop);
    if (!(envelope > 0.0f) || spec.count <= 0 || !(spec.lifetime > 0.0f))
    {
        return;
    }

    glm::mat4 parentModel(1.0f);
    glm::mat3 parentLinear(1.0f);
    const int parentIndex = FindObjectIndex(document, effect.parent);
    if (!effect.parent.empty())
    {
        if (parentIndex < 0
            || static_cast<std::size_t>(parentIndex) >= pose.visible.size()
            || pose.visible[static_cast<std::size_t>(parentIndex)] == 0u)
        {
            return;
        }
        parentModel = worldMatrices[static_cast<std::size_t>(parentIndex)];
        parentLinear = glm::mat3(parentModel);
    }

    const std::uint32_t seed = static_cast<std::uint32_t>(
        std::max(spec.seed, 0));
    glm::vec3 direction = parentLinear
        * glm::vec3(spec.direction.x, spec.direction.y, spec.direction.z);
    const float directionLength = glm::length(direction);
    direction = directionLength > 1.0e-6f
        ? direction / directionLength
        : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 colorStart = KhseLinearColor(spec.colorStart) * exposure;
    const glm::vec3 colorEnd = KhseLinearColor(spec.colorEnd) * exposure;
    const glm::vec3 center(spec.center.x, spec.center.y, spec.center.z);
    const float spreadAngle = std::clamp(spec.spread, 0.0f, 1.0f);
    const float margin = 64.0f * std::max(dpr, 1.0f);
    const std::size_t budgetLeft =
        khse::kMaxParticleTotal > frame.particles.size()
            ? khse::kMaxParticleTotal - frame.particles.size()
            : 0u;
    const float scaledCount =
        static_cast<float>(spec.count) * std::clamp(particleScale, 0.1f, 1.0f);
    const int count = static_cast<int>(std::min<std::size_t>(
        static_cast<std::size_t>(std::max(1.0f, scaledCount)), budgetLeft));

    for (int i = 0; i < count; ++i)
    {
        const std::uint32_t index = static_cast<std::uint32_t>(i);
        const float phase = HashUnit(seed, index, 1u);
        const float age = std::fmod(std::max(0.0f, time - effect.start)
                                        + phase * spec.lifetime,
                                    spec.lifetime);
        const float life = std::clamp(age / spec.lifetime, 0.0f, 1.0f);

        glm::vec3 origin = center;
        if (spec.shape == khse::EmitterShape::Box)
        {
            origin += glm::vec3(
                (HashUnit(seed, index, 2u) * 2.0f - 1.0f) * spec.size.x,
                (HashUnit(seed, index, 3u) * 2.0f - 1.0f) * spec.size.y,
                (HashUnit(seed, index, 4u) * 2.0f - 1.0f) * spec.size.z);
        }
        else if (spec.shape == khse::EmitterShape::Sphere)
        {
            const float radiusScale =
                std::cbrt(HashUnit(seed, index, 5u));
            origin += RandomDirection(seed, index, 6u) * spec.radius
                * radiusScale;
        }

        const glm::vec3 worldOrigin =
            glm::vec3(parentModel * glm::vec4(origin, 1.0f));

        const glm::vec3 jitter = RandomDirection(seed, index, 9u);
        const glm::vec3 velocity =
            (direction + jitter * (spreadAngle * 1.8f)) * spec.speed;
        const float travel = spec.drag > 1.0e-4f
            ? (1.0f - std::exp(-spec.drag * age)) / spec.drag
            : age;
        const glm::vec3 gravity(spec.gravity.x, spec.gravity.y, spec.gravity.z);
        // Lateral wander: a deterministic sine on the particle's own phase
        // breaks the ruled-line look of smoke/dust without a random source.
        glm::vec3 wander(0.0f);
        if (spec.turbulence > 1.0e-4f)
        {
            wander = jitter * (spec.turbulence * age
                               * std::sin(age * 2.3f + phase * 6.2831853f));
        }
        const glm::vec3 world = worldOrigin + velocity * travel
            + gravity * (0.5f * age * age) + wander;

        glm::vec2 pixels;
        float viewDepth = 0.0f;
        if (!ProjectToPixels(camera, width, height, margin, world, pixels,
                             viewDepth))
        {
            continue;
        }

        const float fade = std::clamp(life / 0.18f, 0.0f, 1.0f)
            * std::clamp((1.0f - life) / 0.38f, 0.0f, 1.0f);
        const float alpha = std::clamp(spec.alpha, 0.0f, 1.0f) * fade
            * envelope;
        if (!(alpha > 0.002f))
        {
            continue;
        }
        const glm::vec3 color = glm::mix(colorStart, colorEnd, life);
        ParticleSprite3D particle;
        particle.position = pixels;
        particle.color = glm::vec4(color, alpha);
        particle.sizePx =
            glm::mix(spec.sizeStart, spec.sizeEnd, life) * std::max(dpr, 1.0f);
        particle.cell = static_cast<float>(std::clamp(spec.cell, 0, 2));
        particle.viewDepth = viewDepth;
        frame.particles.push_back(particle);
    }
}

void AppendEffectLines(const khse::Document& document,
                       const khse::Effect& effect,
                       const std::vector<glm::mat4>& worldMatrices,
                       const khse::Pose& pose, float time, float dpr,
                       float exposure, float glowScale,
                       const Camera3D& camera, int width, int height,
                       Frame3D& frame)
{
    const khse::LineEffect& spec = effect.lines;
    const float envelope = EffectEnvelope(effect, time,
        document.scene.duration, document.scene.loop);
    if (!(envelope > 0.0f) || spec.points.size() < 2u)
    {
        return;
    }

    glm::mat4 parentModel(1.0f);
    const int parentIndex = FindObjectIndex(document, effect.parent);
    if (!effect.parent.empty())
    {
        if (parentIndex < 0
            || static_cast<std::size_t>(parentIndex) >= pose.visible.size()
            || pose.visible[static_cast<std::size_t>(parentIndex)] == 0u)
        {
            return;
        }
        parentModel = worldMatrices[static_cast<std::size_t>(parentIndex)];
    }

    struct Sample
    {
        glm::vec3 world{0.0f};
        float arc = 0.0f;
    };
    std::vector<Sample> samples;
    samples.reserve(spec.points.size());
    float arcLength = 0.0f;
    glm::vec3 previous(0.0f);
    for (std::size_t i = 0; i < spec.points.size(); ++i)
    {
        const khse::Vec3& source = spec.points[i];
        const glm::vec3 world = glm::vec3(parentModel
            * glm::vec4(source.x, source.y, source.z, 1.0f));
        if (i != 0u)
        {
            arcLength += glm::length(world - previous);
        }
        previous = world;
        samples.push_back(Sample{world, arcLength});
    }

    const glm::vec3 baseColor = KhseLinearColor(spec.color) * exposure;
    const float weight = envelope * std::clamp(spec.alpha, 0.0f, 1.0f);
    const auto brightnessAt = [&spec, time](float arc)
    {
        if (std::abs(spec.flowSpeed) <= 1.0e-4f
            || spec.flowPeriod <= 1.0e-3f)
        {
            return 1.0f;
        }
        const float phase = 6.2831853f
            * (arc - spec.flowSpeed * time) / spec.flowPeriod;
        return 0.42f + 0.58f * (0.5f + 0.5f * std::cos(phase));
    };
    const auto vertexAt = [&](const glm::vec3& world, float arc)
    {
        LineVertex3D vertex;
        vertex.position = world;
        vertex.color =
            glm::vec4(baseColor * brightnessAt(arc), weight);
        return vertex;
    };
    const float widthPx = spec.width * std::max(dpr, 1.0f);
    const auto pushPolyline = [&](const std::vector<LineVertex3D>& points,
                                  bool closed)
    {
        if (points.size() >= 2u)
        {
            PushWorldLine3D(frame, camera, width, height, points, widthPx,
                            std::clamp(spec.glow * glowScale, 0.0f, 1.0f),
                            closed);
        }
    };

    if (spec.dash <= 1.0e-3f)
    {
        std::vector<LineVertex3D> points;
        points.reserve(samples.size());
        for (const Sample& sample : samples)
        {
            points.push_back(vertexAt(sample.world, sample.arc));
        }
        pushPolyline(points, spec.closed);
    }
    else
    {
        // Dashed styles (technical, motion path, scan, leader) emit short
        // two-point ribbons. Arc length is interpolated across each segment so
        // the flow highlight stays continuous across the gaps.
        const std::size_t segments =
            spec.closed ? samples.size() : samples.size() - 1u;
        for (std::size_t i = 0; i < segments; ++i)
        {
            const Sample& a = samples[i];
            const Sample& b = samples[(i + 1u) % samples.size()];
            const float segmentLength = glm::length(b.world - a.world);
            if (segmentLength <= 1.0e-5f)
            {
                continue;
            }
            const glm::vec3 direction = (b.world - a.world) / segmentLength;
            for (float start = 0.0f; start < segmentLength;
                 start += spec.dash * 2.0f)
            {
                const float end = std::min(start + spec.dash, segmentLength);
                if (end - start <= 1.0e-4f)
                {
                    continue;
                }
                const float t0 = start / segmentLength;
                const float t1 = end / segmentLength;
                std::vector<LineVertex3D> dash;
                dash.push_back(vertexAt(a.world + direction * start,
                                        a.arc + (b.arc - a.arc) * t0));
                dash.push_back(vertexAt(a.world + direction * end,
                                        a.arc + (b.arc - a.arc) * t1));
                pushPolyline(dash, false);
            }
        }
    }

    if (!spec.arrow || samples.size() < 2u)
    {
        return;
    }
    // Camera-facing arrowhead. The wing plane uses the view direction to the
    // tip, so the head always reads as a V instead of collapsing edge-on.
    const Sample& tip = samples.back();
    const Sample& before = samples[samples.size() - 2u];
    glm::vec3 direction = tip.world - before.world;
    const float directionLength = glm::length(direction);
    if (directionLength <= 1.0e-4f)
    {
        return;
    }
    direction /= directionLength;
    glm::vec3 toCamera = camera.eyeWorld - tip.world;
    const float cameraLength = glm::length(toCamera);
    if (cameraLength <= 1.0e-4f)
    {
        return;
    }
    toCamera /= cameraLength;
    glm::vec3 side = glm::cross(direction, toCamera);
    if (glm::length(side) <= 1.0e-4f)
    {
        side = glm::cross(direction, glm::vec3(0.0f, 1.0f, 0.0f));
    }
    if (glm::length(side) <= 1.0e-4f)
    {
        return;
    }
    side = glm::normalize(side);
    float wing = std::min(0.35f, directionLength * 0.30f);
    // Cap the head in screen space. A world-space wing grows without bound on
    // close-ups (the Earth-Moon shot buried the labels under giant V's), so
    // convert one world unit at the tip into pixels and clamp the wing to a
    // fixed on-screen size.
    {
        glm::vec2 tipPixels(0.0f);
        glm::vec2 unitPixels(0.0f);
        float tipDepth = 0.0f;
        float unitDepth = 0.0f;
        const float margin = 1.0e9f;
        if (ProjectToPixels(camera, width, height, margin, tip.world,
                            tipPixels, tipDepth)
            && ProjectToPixels(camera, width, height, margin,
                               tip.world - direction, unitPixels, unitDepth))
        {
            const float pixelsPerUnit = glm::length(unitPixels - tipPixels);
            if (pixelsPerUnit > 1.0e-3f)
            {
                const float minEdge =
                    static_cast<float>(std::min(width, height));
                const float maxWingPx = 0.012f * minEdge;
                const float minWingPx = 0.003f * minEdge;
                wing = std::clamp(wing, minWingPx / pixelsPerUnit,
                                  maxWingPx / pixelsPerUnit);
            }
        }
    }
    const glm::vec3 back = tip.world - direction * wing;
    for (const float sign : {-1.0f, 1.0f})
    {
        std::vector<LineVertex3D> wingLine;
        wingLine.push_back(vertexAt(tip.world, tip.arc));
        wingLine.push_back(
            vertexAt(back + side * (wing * 0.65f * sign), tip.arc));
        pushPolyline(wingLine, false);
    }
}

void FillBackdrop(const khse::Environment& environment, float exposure,
                  Backdrop3D& out)
{
    out = Backdrop3D{};
    const auto linear = [exposure](unsigned int color)
    {
        return KhseLinearColor(color) * exposure;
    };
    if (environment.backdrop.enabled)
    {
        const khse::Backdrop& back = environment.backdrop;
        out.enabled = true;
        out.mode = back.mode;
        out.topColor = linear(back.topColor);
        out.bottomColor = linear(back.bottomColor);
        out.glowColor = linear(back.glowColor);
        out.glowCenter = glm::vec2(back.glowX, back.glowY);
        out.glowSize = back.glowSize;
        out.glowStrength = back.glowStrength;
        out.stars = back.stars;
        out.nebula = back.nebula;
        out.vignette = back.vignette;
        out.parallax = back.parallax;
        out.grid = back.grid;
        out.haze = back.haze;
        // Mode is an art-direction shortcut: a scene that names `starfield`
        // or `grid` gets a readable default layer even when it only authored
        // colours.
        if (back.mode == "starfield" && out.stars <= 0.0f)
        {
            out.stars = 0.35f;
        }
        else if (back.mode == "atmosphere" && out.haze <= 0.0f)
        {
            out.haze = 0.35f;
        }
        else if (back.mode == "grid" && out.grid <= 0.0f)
        {
            out.grid = 0.30f;
        }
        else if (back.mode == "noise" && out.nebula <= 0.0f)
        {
            out.nebula = 0.30f;
        }
        else if (back.mode == "minimal")
        {
            out.stars = 0.0f;
            out.nebula = 0.0f;
            out.grid = 0.0f;
            out.haze = 0.0f;
        }
        return;
    }

    // Legacy string form. "black" stays pure black; "deep_blue" becomes the
    // navy field the old ambient shader implied.
    out.enabled = true;
    if (environment.background == "deep_blue")
    {
        out.mode = "gradient";
        out.topColor = linear(0x02060F);
        out.bottomColor = linear(0x071B2E);
        out.glowColor = linear(0x1E6F9F);
        out.glowCenter = glm::vec2(0.5f, 0.55f);
        out.glowSize = 0.72f;
        // A hint of the navy field, not a lit stage: at 0.42 the gradient
        // lifted the whole frame and the document's own lines lost contrast.
        out.glowStrength = 0.14f;
        out.stars = 0.18f;
        out.nebula = 0.07f;
        out.vignette = 0.45f;
    }
}

} // namespace

bool PrepareKhseScene(const khse::CompiledScene& scene, KhsePreparedScene& out,
                      std::string* error)
{
    out.parts.clear();
    out.parts.resize(scene.parts.size());
    for (std::size_t i = 0; i < scene.parts.size(); ++i)
    {
        const khse::CompiledPart& part = scene.parts[i];
        // Edge-only parts (cutaway frames) are legitimate: they contribute
        // no depth occluders but still give the wire pass something to draw.
        if (part.mesh.vertices.empty()
            || (part.mesh.indices.empty() && part.mesh.structuralEdges.empty()))
        {
            SetError(error, "khse part '" + part.id + "' has no geometry");
            out.ok = false;
            return false;
        }
        out.parts[i].mesh = BuildMeshResource(part.mesh);
    }
    out.ok = true;
    out.error.clear();
    return true;
}

bool SubmitKhseScene(const khse::Document& document,
                     const khse::CompiledScene& scene,
                     const KhsePreparedScene& prepared, float time,
                     const KhseFrameOptions& options, Frame3D& frame,
                     std::string* error)
{
    if (!prepared.ok || prepared.parts.size() != scene.parts.size())
    {
        SetError(error, prepared.error.empty()
                            ? std::string("khse scene was not prepared")
                            : prepared.error);
        return false;
    }

    khse::Pose pose;
    khse::CompileError poseError;
    if (!khse::EvaluatePose(document, time, pose, &poseError))
    {
        SetError(error, poseError.code + ": " + poseError.message);
        return false;
    }

    const int width = std::max(options.width, 1);
    const int height = std::max(options.height, 1);
    const float aspect = static_cast<float>(width)
        / static_cast<float>(height);
    khse::CameraState cameraState;
    if (options.cameraOverride != nullptr)
    {
        // Exploration owns the camera: the director shot and auto-framing are
        // skipped so the user's pose survives frame to frame.
        cameraState = *options.cameraOverride;
    }
    else
    {
        khse::CompileError cameraError;
        if (!khse::EvaluateCamera(document, time, aspect, cameraState,
                                  &cameraError))
        {
            SetError(error, cameraError.code + ": " + cameraError.message);
            return false;
        }
        // Framing happens after the authored shot is evaluated so the shot
        // still supplies direction, transition and preset; only
        // distance/centre change.
        khse::ApplyAutoFraming(document, scene, pose, aspect, cameraState);
    }

    Camera3D camera;
    camera.view = KhseToGlm(cameraState.view);
    camera.viewProjection =
        KhseToGlm(cameraState.projection) * camera.view;
    camera.eyeWorld = glm::vec3(cameraState.position.x, cameraState.position.y,
                                cameraState.position.z);
    camera.nearPlane = cameraState.nearPlane;
    camera.farPlane = cameraState.farPlane;

    const float exposure =
        std::clamp(scene.style.exposure, 0.25f, 4.0f);
    const auto linear = [exposure](unsigned int color)
    {
        return KhseLinearColor(color) * exposure;
    };
    const glm::vec3 primary = linear(scene.style.primaryColor);
    const glm::vec3 accent = linear(scene.style.accentColor);
    const float opacity = std::clamp(options.lineOpacity, 0.0f, 1.0f);

    frame.wireframe = true;
    // KHSE scenes composite filled surfaces in true alpha: a solid body must
    // occlude its background instead of adding light to it.
    frame.surfaceBlend = SurfaceBlend3D::Alpha;
    // A key light lifted towards the top of the frame, so a body seen from the
    // side has a lit top and a shadowed flank instead of one flat tone. An
    // authored `lighting` block replaces the fixed direction; it is given in
    // world space and rotated into the shot's view space here, because the
    // rasteriser shades in view space.
    if (document.lighting.enabled)
    {
        const khse::Vec3& direction = document.lighting.keyDirection;
        const glm::vec3 world(direction.x, direction.y, direction.z);
        const glm::vec3 view = glm::mat3(camera.view) * world;
        frame.keyLight = glm::length(view) > 1.0e-5f
            ? glm::normalize(view) : glm::normalize(glm::vec3(-0.52f, 0.74f, 0.42f));
        frame.keyLightColor = KhseLinearColor(document.lighting.keyColor);
        frame.keyLightIntensity =
            std::clamp(document.lighting.intensity, 0.2f, 2.0f);
    }
    else
    {
        frame.keyLight = glm::normalize(glm::vec3(-0.52f, 0.74f, 0.42f));
    }
    const float ambientScale =
        document.lighting.enabled ? document.lighting.ambient : 1.0f;
    const float fillScale =
        document.lighting.enabled ? document.lighting.fill : 1.0f;

    // Scene-adaptive depth window. Lines are additive, so fog that only tints
    // toward the fog colour still adds radiance; sizing the window around the
    // real subject and fading alpha with distance keeps the near face crisp
    // and stops a dense far cage from washing the body out.
    khse::Vec3 subjectCenter{};
    float subjectRadius = 0.0f;
    if (khse::SubjectBounds(document, scene, pose, subjectCenter,
                            subjectRadius)
        && subjectRadius > 1.0e-3f)
    {
        const glm::vec3 center(subjectCenter.x, subjectCenter.y,
                               subjectCenter.z);
        const glm::vec3 eye(cameraState.position.x, cameraState.position.y,
                            cameraState.position.z);
        const float cameraDistance = glm::length(eye - center);
        const float halfSpan =
            std::max(subjectRadius * 1.15f, cameraDistance * 0.05f);
        frame.lines.fogNear =
            std::max(0.05f, cameraDistance - halfSpan);
        frame.lines.fogFar = cameraDistance + halfSpan;
        frame.lines.fogStrength = 0.55f;
        frame.lines.depthFade = 0.45f;
    }

    // Additive budget: every structural edge adds light. A simple drawing is
    // unaffected; a dense technical scene stops building a white core where
    // hundreds of strokes overlap. The factor is a pure function of the
    // document, so two runs still match.
    std::size_t totalEdges = 0;
    for (const khse::CompiledPart& part : scene.parts)
    {
        totalEdges += part.mesh.structuralEdges.size();
    }
    const float additiveScale = std::clamp(
        std::sqrt(1800.0f / static_cast<float>(std::max<std::size_t>(
                      totalEdges, 1u))),
        0.62f, 1.0f);

    // Stroke hierarchy: one logical width for the scene, then per-part roles.
    const float sceneWidth =
        std::clamp(scene.style.lineWidth, 0.6f, 3.0f) / 1.2f;

    // The pose buffers are indexed by document object order, which is what
    // CompiledPart::objectIndex records; the prepared array stays aligned
    // with scene.parts.
    std::vector<glm::mat4> worldMatrices(pose.world.size(), glm::mat4(1.0f));
    for (std::size_t i = 0; i < pose.world.size(); ++i)
    {
        worldMatrices[i] = KhseToGlm(pose.world[i]);
    }

    for (std::size_t i = 0; i < scene.parts.size(); ++i)
    {
        const khse::CompiledPart& part = scene.parts[i];
        const std::shared_ptr<const MeshResource3D>& mesh =
            prepared.parts[i].mesh;
        if (!mesh || mesh->wireShape == WireShape::None)
        {
            continue;
        }
        if (part.objectIndex >= pose.visible.size()
            || pose.visible[part.objectIndex] == 0u)
        {
            continue;
        }

        const khse::Object* object =
            part.objectIndex < document.objects.size()
                ? &document.objects[part.objectIndex]
                : nullptr;
        if (object != nullptr
            && object->appearance.mode
                == khse::AppearanceMode::ParticleRepresentation)
        {
            // The body is carried by its particle effect; the proxy geometry
            // must not also appear as a wire shell.
            continue;
        }
        const unsigned int objectColor = object != nullptr ? object->color : 0u;
        glm::vec3 color = objectColor != 0u ? linear(objectColor) : primary;
        const glm::vec3 rim = objectColor != 0u
            ? glm::mix(color, accent, 0.35f)
            : accent;

        // Mixed expression: the appearance mode now decides whether the part
        // paints a lit face or stays a structural edge cage. Both are drawn in
        // the same frame. Mode defaults follow the schema (surface alpha 0 =
        // mode default); an authored `opacity` overrides the face alpha.
        //
        //   Wireframe / WireframeGlow : no face; occluder + edges (the
        //                               hologram look, unchanged)
        //   Solid / SurfaceWithEdges  : opaque lit face plus its edge outline
        //   Hybrid                    : semi-transparent face plus outline
        //   TransparentSurface        : glass casing; alpha face, internal
        //                               parts stay visible behind it
        // Edge weight is a line treatment, independent of the face: a see-
        // through casing still has a faint cage, a solid body a crisp outline.
        // The authored `opacity` keeps its schema meaning here — a line-weight
        // multiplier — so scenes written for the line-only renderer still rank
        // their strokes the same way. Face alpha comes from the mode instead,
        // because reading the authored value as surface alpha turned every
        // body the author meant as "medium stroke" into a see-through shell.
        float edgeWeight = opacity;
        float authoredWeight = 1.0f;
        float faceAlpha = 0.0f;
        float specular = 0.0f;
        float shininess = 24.0f;
        float emissive = 0.0f;
        // Shading for a painted face. The hologram defaults (rim 0.95, diffuse
        // 0.34, ambient 0.07) are tuned for additive light lines; a solid body
        // needs form instead, so a face-capable mode switches to a key-lit
        // surface with a restrained rim.
        float diffuse = 0.34f;
        float ambient = 0.07f;
        float rimStrength = 0.95f;
        float scanline = 0.32f;
        float fill = 0.0f;
        // Face-capable modes stroke darker than the face so the outline still
        // reads on a lit white body; 0 keeps the historical bright line.
        float edgeTintFactor = 0.0f;
        // Face-capable parts carry their structural outline as a deliberate
        // stroke; a hairline disappears against a lit body.
        float faceStroke = 1.0f;
        if (object != nullptr)
        {
            const khse::Appearance& appearance = object->appearance;
            const float glowScale =
                appearance.glow > 0.0f
                    ? std::clamp(0.8f + 0.2f * appearance.glow, 0.8f, 1.6f)
                    : 1.0f;
            const float authoredFace =
                std::clamp(appearance.opacity, 0.0f, 1.0f);
            // Schema-documented line weight: 0.45 + 0.55 * opacity, and the
            // omitted value means full weight.
            authoredWeight = appearance.opacity > 0.0f
                                 ? 0.45f + 0.55f * authoredFace
                                 : 1.0f;
            float weightScale = 1.0f;
            switch (appearance.mode)
            {
            case khse::AppearanceMode::Wireframe:
                break;
            case khse::AppearanceMode::WireframeGlow:
                color *= 1.28f;
                weightScale = 1.20f;
                break;
            case khse::AppearanceMode::TransparentSurface:
                // A casing: faint cage so the parts inside stay readable, and
                // a thin glass face that still sorts correctly.
                color = glm::mix(color, accent, 0.25f) * 0.90f;
                weightScale = 0.55f;
                // The one mode whose name promises see-through: the authored
                // value scales the glass, capped well below opaque.
                faceAlpha = authoredFace > 0.0f
                                ? std::clamp(authoredFace, 0.05f, 0.55f)
                                : 0.18f;
                specular = 0.45f;
                shininess = 64.0f;
                diffuse = 0.55f;
                ambient = 0.14f;
                rimStrength = 0.55f;
                scanline = 0.16f;
                fill = 0.30f;
                break;
            case khse::AppearanceMode::SurfaceWithEdges:
                // Exactly 1.0: the renderer treats < 0.999 as a casing and
                // skips it in the depth prepass, which turned a body meant to
                // be opaque into a sorted transparent shell.
                faceAlpha = 1.0f;
                edgeTintFactor = 0.40f;
                faceStroke = 1.35f;
                specular = 0.18f;
                shininess = 36.0f;
                diffuse = 0.78f;
                ambient = 0.12f;
                rimStrength = 0.28f;
                scanline = 0.08f;
                fill = 0.42f;
                break;
            case khse::AppearanceMode::Solid:
                // A solid body: full-width outline and a lit face that reads
                // as the heavy part of the assembly.
                color *= 1.12f;
                faceAlpha = 1.0f;
                edgeTintFactor = 0.34f;
                faceStroke = 1.40f;
                specular = 0.30f;
                shininess = 48.0f;
                diffuse = 0.86f;
                ambient = 0.12f;
                rimStrength = 0.24f;
                scanline = 0.06f;
                fill = 0.40f;
                break;
            case khse::AppearanceMode::Hybrid:
                color = glm::mix(color, accent, 0.18f);
                faceAlpha = 0.60f;
                edgeTintFactor = 0.55f;
                faceStroke = 1.15f;
                specular = 0.22f;
                shininess = 40.0f;
                diffuse = 0.74f;
                ambient = 0.14f;
                rimStrength = 0.34f;
                scanline = 0.10f;
                fill = 0.36f;
                break;
            case khse::AppearanceMode::ParticleRepresentation:
                break;
            }
            edgeWeight = std::clamp(
                opacity * weightScale * glowScale * authoredWeight, 0.0f, 1.0f);
            // Emissive stays line heat for wire modes; a face-capable mode
            // also lights the surface itself (a spark plug, an afterburner).
            if (appearance.emissive > 0.0f)
            {
                const float hot = std::clamp(appearance.emissive, 0.0f, 2.0f);
                color *= 1.0f + 0.20f * hot;
                edgeWeight = std::clamp(
                    edgeWeight * (1.0f + 0.22f * hot), 0.0f, 1.0f);
                if (faceAlpha > 0.0f)
                {
                    // On a face the authored value is the glow itself. The old
                    // 0.35 floor was for line heat; applying it here lit every
                    // airframe at 0.36 and erased its shading.
                    emissive = std::clamp(hot, 0.0f, 1.4f);
                }
            }
        }

        // Semantic stroke hierarchy. The authored scene width sets the base;
        // the role and appearance then say which body is the hero and which
        // is support, so weight encodes importance instead of every edge in
        // the frame carrying the same 1.25 px line.
        float hierarchy = 1.0f;
        if (object != nullptr)
        {
            switch (object->appearance.mode)
            {
            case khse::AppearanceMode::TransparentSurface:
                hierarchy = 0.72f; // casing: thin so the inside reads
                break;
            case khse::AppearanceMode::WireframeGlow:
                hierarchy = 1.25f;
                break;
            case khse::AppearanceMode::Solid:
                hierarchy = 1.18f;
                break;
            case khse::AppearanceMode::Hybrid:
                hierarchy = 1.05f;
                break;
            default:
                break;
            }
            const std::string& role = object->semanticRole;
            if (role == "hero" || role == "primary" || role == "subject"
                || role == "core")
            {
                hierarchy *= 1.25f;
            }
            else if (role == "support" || role == "strut"
                     || role == "mount")
            {
                hierarchy *= 0.90f;
            }
            else if (role == "detail" || role == "bolt"
                     || role == "fastener")
            {
                hierarchy *= 0.82f;
            }
            else if (role == "background" || role == "backdrop"
                     || role.rfind("background_", 0) == 0
                     || role.rfind("backdrop_", 0) == 0)
            {
                hierarchy *= 0.62f;
            }
        }

        MeshInstance3D instance;
        instance.camera = camera;
        instance.mesh = mesh;
        instance.model = worldMatrices[part.objectIndex];
        instance.normalMatrix =
            glm::mat3(glm::transpose(glm::inverse(glm::mat3(instance.model))));
        instance.material.color = color * additiveScale;
        instance.material.rimColor = rim * additiveScale;
        instance.material.opacity = edgeWeight;
        instance.material.specular = specular;
        instance.material.shininess = shininess;
        instance.material.emissive = emissive;
        instance.material.diffuse = diffuse;
        instance.material.ambient = ambient * ambientScale;
        instance.material.rimStrength = rimStrength;
        instance.material.scanline = scanline;
        instance.material.fillStrength = fill * fillScale;
        instance.surfaceOpacity = faceAlpha;
        // A lit body gets a darker structural stroke; a self-luminous part
        // (spark plug, afterburner) fades its stroke back to its own colour so
        // the outline stays hot instead of turning into a dark seam.
        if (edgeTintFactor > 0.0f)
        {
            const float hot = std::clamp(emissive, 0.0f, 1.0f);
            instance.hasEdgeColor = true;
            instance.edgeColor = glm::mix(color * edgeTintFactor, color, hot)
                                 * additiveScale;
        }
        // No face means the body is only an occluder: it still hides the edges
        // behind it, exactly like the line-only renderer did.
        instance.depthOnly = faceAlpha <= 0.0f;
        // Procedural albedo for bodies the template marks by role. Mapping the
        // role instead of the object id keeps the adapter free of scene names;
        // an unrecognised role keeps the flat palette colour.
        if (object != nullptr)
        {
            const std::string& role = object->semanticRole;
            if (role == "star" || role == "sun")
            {
                instance.proceduralPlanet = 5;
            }
            else if (role == "planet_gas")
            {
                instance.proceduralPlanet = 2;
            }
            else if (role == "planet_ice")
            {
                instance.proceduralPlanet = 3;
            }
            else if (role == "planet_cloud")
            {
                instance.proceduralPlanet = 4;
            }
            else if (role == "planet" || role == "planet_rock"
                     || role == "moon")
            {
                instance.proceduralPlanet = 1;
            }
        }
        instance.wireDensity = part.wire.density;
        instance.wireWidth =
            1.25f * std::clamp(sceneWidth * hierarchy * faceStroke, 0.55f,
                               2.4f);
        instance.drawEdges = true;
        frame.meshes.push_back(std::move(instance));
    }

    FillBackdrop(document.environment, exposure, frame.backdrop);
    frame.post.bloomStrength =
        std::clamp(scene.style.bloomStrength, 0.0f, 2.0f);
    frame.post.dofStrength =
        std::clamp(scene.style.dofStrength, 0.0f, 2.0f);

    const float particleScale = KhseQualityParticleScale(options.quality);
    const float effectGlowScale = KhseQualityGlowScale(options.quality);
    for (const khse::Effect& effect : document.effects)
    {
        if (effect.type == khse::EffectType::Particles)
        {
            AppendParticles(document, effect, worldMatrices, pose, time,
                            options.dpr, exposure, particleScale, camera,
                            width, height, frame);
        }
        else
        {
            AppendEffectLines(document, effect, worldMatrices, pose, time,
                              options.dpr, exposure, effectGlowScale, camera,
                              width, height, frame);
        }
    }

    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

} // namespace klina::hologram::detail
