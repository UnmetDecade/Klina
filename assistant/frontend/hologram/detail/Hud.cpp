#include "frontend/hologram/detail/HologramInternal.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace klina::hologram::detail
{

// Thinking HUD: a holographic gyroscope, not a neuron. Three elliptical rings
// counter-rotate around an open core, and a pulse ring leaves the core on a
// slow cycle. The whole glyph is palette-tinted line work plus additive glows,
// so it sits at the same visual weight as the rest of the HUD.
void PushVoiceSynapse(FrameGeometry& out,
                      float time,
                      float mix,
                      int widthPx,
                      int heightPx,
                      float dpr,
                      const Palette& palette)
{
    if (mix <= 0.004f)
    {
        return;
    }

    const glm::vec2 hub(static_cast<float>(widthPx) - 178.0f * dpr,
                        static_cast<float>(heightPx) - 168.0f * dpr);
    const float unit = 72.0f * dpr;
    const float beat = 0.5f + 0.5f * std::sin(time * 3.2f);
    // Flat orange line work: no halo and no core dot matrix. The rings alone
    // carry the thinking state, in the palette's warm accent.
    const glm::vec3 fiber = palette.synapseNear;
    const glm::vec3 spark = glm::mix(fiber, palette.sparkleCore, 0.28f);

    struct Ring
    {
        float rx;
        float ry;
        float speed;
        float span;
        float width;
        float alpha;
    };
    // Three rings, faked tilts via the radius ratio; each ring draws two arcs
    // so it reads as a rotating instrument rather than a closed oval.
    const Ring rings[3] = {
        {0.44f, 0.44f, 0.62f, kTau * 0.68f, 2.4f, 0.72f},
        {0.66f, 0.30f, -0.44f, kTau * 0.56f, 2.0f, 0.62f},
        {0.80f, 0.20f, 0.30f, kTau * 0.44f, 1.6f, 0.52f},
    };
    for (int i = 0; i < 3; ++i)
    {
        const Ring& ring = rings[i];
        const float start =
            time * ring.speed + static_cast<float>(i) * 1.31f;
        PushScreenEllipseArc(out, hub, unit * ring.rx, unit * ring.ry,
                             start, ring.span,
                             C(fiber, mix * ring.alpha),
                             ring.width * dpr, 56);
        PushScreenEllipseArc(out, hub, unit * ring.rx, unit * ring.ry,
                             start + kTau * 0.5f, ring.span * 0.62f,
                             C(spark, mix * ring.alpha * 0.8f),
                             1.1f * ring.width * dpr, 40);
    }

    // Expanding pulse: one ring leaving the core per cycle.
    const float cycle = std::fmod(time * 0.52f, 1.0f);
    const float pulseRadius = unit * (0.20f + 0.72f * cycle);
    PushScreenEllipseArc(out, hub, pulseRadius, pulseRadius * 0.86f,
                         time * 0.4f, kTau,
                         C(fiber, mix * 0.34f * (1.0f - cycle)),
                         1.2f * dpr, 64);

    // Three sparks orbit the outer ring; they are the only moving points.
    for (int i = 0; i < 3; ++i)
    {
        const float a = time * (0.85f + 0.10f * static_cast<float>(i))
            + static_cast<float>(i) * kTau / 3.0f;
        const glm::vec2 at = hub
            + glm::vec2(std::cos(a) * unit * 0.80f,
                        std::sin(a) * unit * 0.24f);
        PushSprite(out.sprites, at, C(spark, mix * 0.95f),
                   2.3f * dpr);
    }
}

// Listening HUD: the receiver only exists after the wake word. It shares the
// thinking neuron's anchor and visual weight, so the bottom-right keeps one
// consistent footprint across states: a bright core inside three rotating
// rings, with ripples leaving the dish while she listens.
void PushBeacon(FrameGeometry& out,
                float time,
                float listenMix,
                int widthPx,
                int heightPx,
                float dpr,
                const Palette& palette)
{
    const float presence = std::clamp(listenMix, 0.0f, 1.0f);
    if (presence <= 0.004f)
    {
        return;
    }

    const glm::vec2 hub(static_cast<float>(widthPx) - 178.0f * dpr,
                        static_cast<float>(heightPx) - 168.0f * dpr);
    const float breath = 0.5f + 0.5f * std::sin(time * 1.6f);

    // Line-only receiver, matching the flat thinking glyph: no core glow and
    // no bright centre sprite, the ring structure alone carries the state.
    // Both glyphs share the same warm accent so the two states read as one
    // instrument family.
    const glm::vec3 fiber = palette.synapseNear;
    const glm::vec3 spark = glm::mix(fiber, palette.sparkleCore, 0.28f);

    auto arc = [&](float radius, float start, float span, int segments,
                   const glm::vec4& color, float width)
    {
        glm::vec2 previous(0.0f);
        for (int s = 0; s <= segments; ++s)
        {
            const float angle = start + span * static_cast<float>(s)
                                        / static_cast<float>(segments);
            const glm::vec2 point =
                hub + glm::vec2(std::cos(angle), std::sin(angle)) * radius;
            if (s > 0)
            {
                PushLine(out.lines, previous, point, color, width);
            }
            previous = point;
        }
    };

    // Inner ring: almost closed, drifting clockwise.
    arc(36.0f * dpr, time * 0.40f, kTau - 0.45f, 96,
        C(fiber, (0.30f + 0.10f * breath) * presence), 1.5f * dpr);

    // Middle ring: six dashes, counter-rotating.
    for (int d = 0; d < 6; ++d)
    {
        const float start =
            -time * 0.55f + static_cast<float>(d) * kTau / 6.0f;
        arc(56.0f * dpr, start, 0.62f, 10,
            C(fiber, (0.32f + 0.10f * breath) * presence),
            1.6f * dpr);
    }

    // Outer ring: two long opposing arcs, slow.
    for (int k = 0; k < 2; ++k)
    {
        const float start = time * 0.18f + static_cast<float>(k) * kTau * 0.5f;
        arc(76.0f * dpr, start, 1.12f, 32,
            C(fiber, (0.26f + 0.08f * breath) * presence),
            1.4f * dpr);
    }

    // Four radial ticks make it read as a dish rather than random circles.
    for (int k = 0; k < 4; ++k)
    {
        const float angle =
            time * 0.22f + static_cast<float>(k) * kTau * 0.25f + kTau * 0.125f;
        const glm::vec2 direction(std::cos(angle), std::sin(angle));
        PushLine(out.lines, hub + direction * (62.0f * dpr),
                 hub + direction * (71.0f * dpr),
                 C(spark, 0.26f * presence), 1.2f * dpr);
    }

    // Ripples leaving the dish.
    for (int i = 0; i < 2; ++i)
    {
        float phase = std::fmod(time * 0.62f + static_cast<float>(i) * 0.5f,
                                1.0f);
        if (phase < 0.0f)
        {
            phase += 1.0f;
        }
        const float fade = std::pow(1.0f - phase, 1.8f) * presence;
        if (fade <= 0.002f)
        {
            continue;
        }

        const float ringRadius = (24.0f + phase * 80.0f) * dpr;
        arc(ringRadius, 0.0f, kTau, 96,
            C(spark, 0.30f * fade), 1.2f * dpr);
    }
}

// Presentation events: a faint ring of travelling activity sparks plus a
// red error halo. Both layers are additive and fade to nothing at mix 0, so
// the existing four-state HUD is byte-identical when no task is running.
void PushPresentationSignal(FrameGeometry& out,
                            float time,
                            float activityMix,
                            float errorMix,
                            const glm::vec2& center,
                            float radius,
                            float dpr,
                            const Palette& palette)
{
    const float activity = std::clamp(activityMix, 0.0f, 1.0f);
    const float error = std::clamp(errorMix, 0.0f, 1.0f);

    if (activity > 0.004f)
    {
        for (int i = 0; i < 10; ++i)
        {
            const float phase =
                std::fmod(time * 0.33f + static_cast<float>(i) / 10.0f, 1.0f);
            const float angle =
                phase * kTau + static_cast<float>(i) * 0.63f;
            const float orbit =
                radius * (0.93f
                          + 0.05f * std::sin(time * 1.4f
                                             + static_cast<float>(i)));
            const glm::vec2 point =
                center + glm::vec2(std::cos(angle), std::sin(angle)) * orbit;
            const float fade =
                activity
                * (0.18f
                   + 0.10f * std::sin(time * 3.1f
                                      + static_cast<float>(i) * 1.7f));
            PushSprite(out.sprites, point,
                       C(palette.signalActivity, std::max(0.0f, fade)),
                       1.8f * dpr);
        }
    }

    if (error > 0.004f)
    {
        const float pulse = 0.5f + 0.5f * std::sin(time * 9.0f);
        PushGlow(out.glows, center, radius * 1.32f,
                 C(palette.signalError,
                   (0.030f + 0.025f * pulse) * error));

        auto arc = [&](float start, float span, float alpha)
        {
            glm::vec2 previous(0.0f);
            for (int s = 0; s <= 64; ++s)
            {
                const float angle =
                    start + span * static_cast<float>(s) / 64.0f;
                const glm::vec2 point =
                    center
                    + glm::vec2(std::cos(angle), std::sin(angle))
                          * (radius * 1.16f);
                if (s > 0)
                {
                    PushLine(out.lines, previous, point,
                             C(palette.signalError, alpha), 1.4f * dpr);
                }
                previous = point;
            }
        };
        const float spin = time * 0.45f;
        arc(spin, 1.05f, (0.10f + 0.08f * pulse) * error);
        arc(spin + kTau * 0.5f, 1.05f, (0.10f + 0.08f * pulse) * error);
    }
}

} // namespace klina::hologram::detail
