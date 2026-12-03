#pragma once

// Depth-driven post-process math shared by the renderer and the preview tool.
// The shaders duplicate these formulas verbatim in GLSL; keeping the CPU side
// header-only makes the curve (linearization, circle of confusion,
// soft-particle fade) reusable without a GL context.
//
// Depth convention: the depth texture stores window-space depth in [0, 1].
// `LinearizeDepth` converts it to positive view distance along the camera's
// forward axis, in world units. The true-3D channel sits at world z = 0, one
// focal length in front of the stage camera, so the focus plane is always
// kDofFocusDistance away regardless of stage framing.

#include <algorithm>
#include <cmath>

namespace klina::hologram::detail
{

// StageProjector's focal term: perspective = 1 / (1 + depth * 0.22). The true
// 3D camera sits exactly this far in front of the stage origin.
constexpr float kDofFocusDistance = 1.0f / 0.22f;

// Defocus grows linearly with |viewDepth - focus| / viewDepth. The clamp keeps
// the gather radius bounded so a frame never costs more than the fixed tap
// count below.
constexpr float kDofCocStrength = 3.6f;

// Blur radius at the 1280x720 logical resolution. The renderer scales it with
// the framebuffer width so the effect looks identical at dpr 1 and dpr 2, and
// caps it hard: 6 logical pixels at the widest.
constexpr float kDofMaxBlurLogicalPixels = 6.0f;
constexpr float kDofReferenceWidth = 1280.0f;

// The far/background plane linearizes to the far clip distance. It is far
// enough that the CoC saturates, but the aux colour there is black, so the
// gather contributes nothing.
constexpr float kDofNearPlane = 0.1f;
constexpr float kDofFarPlane = 100.0f;

// A particle within this many world units of the scene surface starts fading;
// at or in front of the surface it is fully hidden. 0.35 is small enough to
// keep the precipitation crisp and large enough to remove the hard cut.
constexpr float kSoftParticleFadeDistance = 0.35f;

inline float LinearizeDepth(float windowDepth, float nearPlane, float farPlane)
{
    if (!(farPlane > nearPlane) || !(nearPlane > 0.0f))
    {
        return 0.0f;
    }
    const float z = windowDepth * 2.0f - 1.0f;
    const float denominator =
        farPlane + nearPlane - z * (farPlane - nearPlane);
    if (std::fabs(denominator) < 1.0e-8f)
    {
        return farPlane;
    }
    return 2.0f * nearPlane * farPlane / denominator;
}

inline float CircleOfConfusionPixels(float viewDepth,
                                     float focusDistance = kDofFocusDistance,
                                     float strength = kDofCocStrength,
                                     float maxBlurPixels = kDofMaxBlurLogicalPixels)
{
    if (!(viewDepth > 0.0f) || !std::isfinite(viewDepth))
    {
        return 0.0f;
    }
    const float defocus = std::fabs(viewDepth - focusDistance) / viewDepth;
    const float normalized = std::min(1.0f, defocus * strength);
    return normalized * std::max(0.0f, maxBlurPixels);
}

inline float ScaledMaxBlurPixels(int framebufferWidth)
{
    const float scale = static_cast<float>(std::max(framebufferWidth, 1))
        / kDofReferenceWidth;
    return kDofMaxBlurLogicalPixels * scale;
}

// 1 = fully visible, 0 = fully hidden. A particle in front of the scene (or
// with nothing behind it, where the depth texture holds the far plane) stays
// at 1; approaching and crossing the surface fades it out monotonically.
inline float SoftParticleFade(float particleViewDepth,
                              float sceneViewDepth,
                              float fadeDistance = kSoftParticleFadeDistance)
{
    if (!(fadeDistance > 0.0f))
    {
        return 1.0f;
    }
    return std::clamp((sceneViewDepth - particleViewDepth) / fadeDistance,
                      0.0f, 1.0f);
}

// A particle's depth must live in the true-3D camera's view space or the
// comparison against the depth texture is meaningless. That camera composes
// StageProjector's vertical shear in front of its view matrix, so the
// view-space distance of a world point is
//     D + rz + depthScale * worldY
// where `rz` is StageProjector::Point::depth. StageProjector itself reports
// only rz; the y term is what keeps points on the upper half of the stage in
// the same depth units as the rendered meshes.
inline float StageViewDepth(float projectedDepth,
                            float worldY,
                            float depthScale)
{
    return kDofFocusDistance + projectedDepth + depthScale * worldY;
}

} // namespace klina::hologram::detail
