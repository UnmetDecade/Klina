#pragma once

// KHSE -> Frame3D adapter.
//
// The runtime (frontend/khse) compiles a validated document into neutral
// meshes, structural edge sets and camera state; this adapter is the one place
// that turns those into the renderer's true-3D channel:
//
//   CompiledScene.parts[i].mesh.vertices/indices ─► MeshResource3D (depth)
//   CompiledScene.parts[i].mesh.structuralEdges  ─► MeshResource3D.edges
//   EvaluatePose(document, time)                 ─► world matrices + visibility
//   EvaluateCamera(document, time, aspect)       ─► Camera3D
//
// Every KHSE part uses WireShape::Edges: the runtime's feature curves are
// already expressed in the part's own vertex space, so the wire follows the
// exact geometry the document declared (no unit-shape assumption, no scale
// mismatch). The meshes still submit as depth-only occluders, so hidden edges
// are removed by the renderer's depth prepass.
//
// Prepare() is called once per scene (geometry + GPU upload cache keys stay
// stable); Submit() is called every frame at the scene time being drawn.

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "frontend/hologram/detail/KhseGlm.h"
#include "frontend/hologram/detail/Scene3D.h"
#include "frontend/khse/KhseRuntime.h"

namespace klina::hologram::detail
{

// One compiled part, converted to the renderer's immutable mesh form. The
// shared_ptr identity is the GPU upload cache key, so a prepared scene must
// outlive every frame it was submitted to.
struct KhsePreparedPart
{
    std::shared_ptr<const MeshResource3D> mesh;
};

struct KhsePreparedScene
{
    // Aligned with CompiledScene::parts (same index).
    std::vector<KhsePreparedPart> parts;
    bool ok = false;
    std::string error;
};

// Converts every compiled part to a MeshResource3D. Deterministic: the same
// CompiledScene always yields byte-identical vertex buffers.
bool PrepareKhseScene(const khse::CompiledScene& scene, KhsePreparedScene& out,
                      std::string* error = nullptr);

// Quality tiers for low-power devices. They change real work, not just
// document values: particle sprites are decimated and the wide glow passes on
// effect lines are dropped, which is what the HDR bloom would otherwise
// multiply. Structural edges keep their authored density in every tier.
enum class KhseQuality
{
    High,
    Balanced,
    Performance,
};

inline float KhseQualityParticleScale(KhseQuality quality)
{
    switch (quality)
    {
    case KhseQuality::Performance:
        return 0.5f;
    case KhseQuality::Balanced:
        return 0.75f;
    case KhseQuality::High:
        break;
    }
    return 1.0f;
}

inline float KhseQualityGlowScale(KhseQuality quality)
{
    switch (quality)
    {
    case KhseQuality::Performance:
        return 0.0f;
    case KhseQuality::Balanced:
        return 0.6f;
    case KhseQuality::High:
        break;
    }
    return 1.0f;
}

// Reads KLINA_KHSE_QUALITY ("high" | "balanced" | "performance"). Unknown
// values keep the high tier, so the switch is safe to ship unset.
inline KhseQuality KhseQualityFromEnvironment()
{
    const char* value = std::getenv("KLINA_KHSE_QUALITY");
    if (value == nullptr)
    {
        return KhseQuality::High;
    }
    const std::string tier(value);
    if (tier == "performance")
    {
        return KhseQuality::Performance;
    }
    if (tier == "balanced")
    {
        return KhseQuality::Balanced;
    }
    return KhseQuality::High;
}

struct KhseFrameOptions
{
    int width = 1280;
    int height = 720;
    float dpr = 2.0f;
    KhseQuality quality = KhseQuality::High;
    // Frame-wide structural edge density (0.4..1.6); each part multiplies it
    // by its documented wire.density.
    float density = 1.0f;
    // Additive weight of the wire colour. HDR bloom supplies the halo.
    float lineOpacity = 0.92f;
    // When set, replaces the director shot wholesale. Exploration uses this so
    // the free camera owns the view while the scene keeps animating; the
    // director's EvaluateCamera/ApplyAutoFraming are skipped entirely rather
    // than blended, so the handoff is exactly the pose the free camera holds.
    const khse::CameraState* cameraOverride = nullptr;
};

// Samples the document at `time` and appends the posed scene to `frame`
// (wireframe mode on). On failure nothing is appended and `error` is set.
bool SubmitKhseScene(const khse::Document& document,
                     const khse::CompiledScene& scene,
                     const KhsePreparedScene& prepared, float time,
                     const KhseFrameOptions& options, Frame3D& frame,
                     std::string* error = nullptr);

} // namespace klina::hologram::detail
