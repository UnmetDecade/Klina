#include "frontend/hologram/detail/HologramInternal.h"

#include <algorithm>
#include <cmath>

namespace klina::hologram::detail
{

void PushScreenEllipseArc(FrameGeometry& out,
                          const glm::vec2& center,
                          float radiusX,
                          float radiusY,
                          float start,
                          float span,
                          const glm::vec4& color,
                          float width,
                          int segments)
{
    glm::vec2 previous(0.0f);
    for (int s = 0; s <= segments; ++s)
    {
        const float angle = start + span * static_cast<float>(s)
                                    / static_cast<float>(segments);
        const glm::vec2 point =
            center + glm::vec2(std::cos(angle) * radiusX,
                               std::sin(angle) * radiusY);
        if (s > 0)
        {
            PushLine(out.lines, previous, point, color, width);
        }
        previous = point;
    }
}

// One camera for the weather diorama and every answer primitive. The yaw
// drifts at the same angular speed as the weather scene, so switching between
// a city and a chart reads as the same slow orbit rather than a cut. The
// answer scenes pitch the camera up a little more (depthScale) so the floor
// and the objects' bases are visible.
StageProjector MakeWorldStage(int width,
                              int height,
                              float time,
                              float yawOffset,
                              float scaleFactor,
                              float groundFraction,
                              float depthScale,
                              float yawRate)
{
    StageProjector stage;
    stage.ground = glm::vec2(static_cast<float>(width) * 0.5f,
                             static_cast<float>(height) * groundFraction);
    stage.scale = static_cast<float>(std::min(width, height)) * scaleFactor;
    const float yaw = time * yawRate + yawOffset;
    stage.cosYaw = std::cos(yaw);
    stage.sinYaw = std::sin(yaw);
    stage.depthScale = depthScale;
    return stage;
}

// The local platform every answer scene stands on. Unlike the screen-space
// grid it replaces, each ring is a circle in the XZ plane, so the near half
// is wider and the far half converges: the floor itself carries depth.
void PushWorldFloor(FrameGeometry& out,
                    const StageProjector& stage,
                    float mix,
                    float time,
                    float dpr,
                    const Palette& palette,
                    const glm::vec3& accent,
                    float extent)
{
    const glm::vec2 origin = stage(0.0f, 0.0f, 0.0f).screen;
    const float extentScale = stage.scale * extent;

    // Warm pool of light and a tighter core under the object.
    PushGlowEllipse(out.glows, origin, extentScale * 1.35f,
                    extentScale * 0.40f, C(accent, mix * 0.090f));
    PushGlowEllipse(out.glows, origin, extentScale * 0.58f,
                    extentScale * 0.16f, C(accent, mix * 0.075f));

    // Concentric rings. 160 segments keep the flattened left/right extremes
    // smooth at the frame edges without spending the weather scene's budget.
    constexpr int kRingSegments = 160;
    for (int ring = 0; ring < 4; ++ring)
    {
        const float t = (static_cast<float>(ring) + 0.5f) / 4.0f;
        const float radius = extent * t;
        const float alpha = mix * (0.20f - 0.032f * static_cast<float>(ring));
        glm::vec2 previous = stage(radius, 0.0f, 0.0f).screen;
        for (int s = 1; s <= kRingSegments; ++s)
        {
            const float angle = kTau * static_cast<float>(s)
                              / static_cast<float>(kRingSegments);
            const glm::vec2 point =
                stage(std::cos(angle) * radius, 0.0f,
                      std::sin(angle) * radius).screen;
            PushLine(out.lines, previous, point, C(palette.gridLat, alpha),
                     0.9f * dpr);
            previous = point;
        }
    }

    // Bezel: short ticks around the rim, every fourth one longer.
    for (int i = 0; i < 32; ++i)
    {
        const float angle = kTau * static_cast<float>(i) / 32.0f;
        const float inner = extent * 1.01f;
        const float outer = inner + (i % 4 == 0 ? 0.075f : 0.038f);
        PushLine(out.lines,
                 stage(std::cos(angle) * inner, 0.0f,
                       std::sin(angle) * inner).screen,
                 stage(std::cos(angle) * outer, 0.0f,
                       std::sin(angle) * outer).screen,
                 C(accent, mix * (i % 4 == 0 ? 0.28f : 0.14f)),
                 0.9f * dpr);
    }

    // Radial spokes fade toward the rim.
    for (int i = 0; i < 16; ++i)
    {
        const float angle = kTau * static_cast<float>(i) / 16.0f;
        PushLine(out.lines,
                 stage(std::cos(angle) * extent * 0.20f, 0.0f,
                       std::sin(angle) * extent * 0.20f).screen,
                 stage(std::cos(angle) * extent, 0.0f,
                       std::sin(angle) * extent).screen,
                 C(palette.gridLon, mix * 0.055f), 0.8f * dpr);
    }

    // One slow sweep along the bezel; the only moving part of the floor.
    const float lead = std::fmod(time * 0.42f, kTau);
    constexpr int kSweepSegments = 22;
    constexpr float kSweepSpan = 1.15f;
    for (int s = 0; s < kSweepSegments; ++s)
    {
        const float a0 = lead - kSweepSpan
                       + kSweepSpan * static_cast<float>(s) / kSweepSegments;
        const float a1 = lead - kSweepSpan
                       + kSweepSpan * static_cast<float>(s + 1) / kSweepSegments;
        const float fade = 1.0f - static_cast<float>(s)
                                  / static_cast<float>(kSweepSegments);
        const float radius = extent * 0.985f;
        PushLine(out.lines,
                 stage(std::cos(a0) * radius, 0.0f,
                       std::sin(a0) * radius).screen,
                 stage(std::cos(a1) * radius, 0.0f,
                       std::sin(a1) * radius).screen,
                 C(accent, mix * 0.58f * fade * fade), 1.2f * dpr);
    }
}


// The lit ground the instrument stands on: concentric perspective rings, a
// bezel of ticks, a slow radar sweep and a soft pool of light. Every ring is a
// real circle in the stage's XZ plane, so the ellipse is produced by the
// projection rather than faked per motive.
void PushMotivePlaza(FrameGeometry& out,
                     const StageProjector& stage,
                     float mix,
                     float time,
                     float dpr,
                     const Palette& palette,
                     const glm::vec3& accent,
                     float extent,
                     float ringInner)
{
    const glm::vec2 origin = stage(0.0f, 0.0f, 0.0f).screen;

    PushGlowEllipse(out.glows, origin, stage.scale * extent * 1.35f,
                    stage.scale * extent * 0.40f, C(accent, mix * 0.075f));
    PushGlowEllipse(out.glows, origin, stage.scale * extent * 0.62f,
                    stage.scale * extent * 0.17f, C(accent, mix * 0.075f));

    // Rings occupy the band between ringInner and the bezel. A room plan
    // passes ringInner close to its own edge, so the floor stays clean and the
    // rings read as a halo around it instead of a second grid on top.
    if (ringInner < extent - 0.01f)
    {
        // The projection flattens a circle into an ellipse whose horizontal
        // extremes have a small radius of curvature, so uniform world-angle
        // sampling needs far more segments there than on the rest of the
        // ring; 84 left visible polygonal corners at the left and right.
        constexpr int kRingSegments = 512;
        for (int ring = 0; ring < 4; ++ring)
        {
            const float t = (static_cast<float>(ring) + 0.45f) / 4.0f;
            const float radius = ringInner + (extent - ringInner) * t;
            const float alpha = mix * (0.30f - 0.045f * static_cast<float>(ring));
            glm::vec2 previous = stage(radius, 0.0f, 0.0f).screen;
            for (int s = 1; s <= kRingSegments; ++s)
            {
                const float angle = kTau * static_cast<float>(s)
                                  / static_cast<float>(kRingSegments);
                const glm::vec2 point =
                    stage(std::cos(angle) * radius, 0.0f,
                          std::sin(angle) * radius).screen;
                PushLine(out.lines, previous, point, C(palette.gridLat, alpha),
                         0.9f * dpr);
                previous = point;
            }
        }
    }

    // Bezel ticks: every fourth one reaches further, like a measuring ring.
    for (int i = 0; i < 48; ++i)
    {
        const float angle = kTau * static_cast<float>(i) / 48.0f;
        const float inner = extent * 1.02f;
        const float outer = inner + (i % 4 == 0 ? 0.075f : 0.038f);
        const glm::vec2 a = stage(std::cos(angle) * inner, 0.0f,
                                  std::sin(angle) * inner).screen;
        const glm::vec2 b = stage(std::cos(angle) * outer, 0.0f,
                                  std::sin(angle) * outer).screen;
        PushLine(out.lines, a, b,
                 C(accent, mix * (i % 4 == 0 ? 0.30f : 0.16f)), 0.9f * dpr);
    }

    // Radar sweep: a fading arc along the bezel. It is the one moving element
    // of the plaza, so the instrument always feels alive.
    const float lead = std::fmod(time * 0.36f, kTau);
    constexpr int kSweepSegments = 26;
    constexpr float kSweepSpan = 1.25f;
    for (int s = 0; s < kSweepSegments; ++s)
    {
        const float a0 =
            lead - kSweepSpan + kSweepSpan * static_cast<float>(s) / kSweepSegments;
        const float a1 =
            lead - kSweepSpan + kSweepSpan * static_cast<float>(s + 1) / kSweepSegments;
        const float fade =
            1.0f - static_cast<float>(s) / static_cast<float>(kSweepSegments);
        const float radius = extent * 0.99f;
        PushLine(out.lines,
                 stage(std::cos(a0) * radius, 0.0f, std::sin(a0) * radius).screen,
                 stage(std::cos(a1) * radius, 0.0f, std::sin(a1) * radius).screen,
                 C(accent, mix * 0.58f * fade * fade), 1.2f * dpr);
    }
}

} // namespace klina::hologram::detail
