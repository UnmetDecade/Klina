#include "frontend/hologram/detail/HologramInternal.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace klina::hologram::detail
{

// Background stars live in screen space: they must not travel with the orb
// when it docks, so they are pushed before BuildFrame into the main batch.
void PushStars(const Scene& scene,
               const Palette& palette,
               float time,
               float dpr,
               FrameGeometry& out)
{
    for (const Star& s : scene.stars)
    {
        const float alpha =
            s.a * (0.55f + 0.45f * std::sin(time * 1.2f + s.p));
        PushSprite(out.sprites, {s.x, s.y}, C(palette.star, alpha),
                   std::max(1.5f, s.r * dpr));
    }
}

void BuildFrame(const Scene& scene,
                const Projector& project,
                const Palette& palette,
                float time,
                float speed,
                float pulse,
                float thinkMix,
                float speakMix,
                float audioLevel,
                const glm::vec2& center,
                float radius,
                float dpr,
                const HologramEffects& effects,
                FrameGeometry& out)
{
    out.Clear();

    // --- Slow volumetric rays fanning out behind the shell. ---
    {
        const glm::vec3 rayRgb = Lrgb(palette.ray);
        for (int i = 0; i < 24; ++i)
        {
            const float angle = static_cast<float>(i) * kTau / 24.0f
                              + time * 0.02f
                              + 0.15f * std::sin(time * 0.3f
                                                 + static_cast<float>(i) * 1.9f);
            const float length =
                radius * (1.45f + 0.5f * std::sin(static_cast<float>(i) * 2.3f
                                                  + time * 0.5f));
            const float width =
                (0.6f + 1.8f * R(static_cast<double>(i) * 0.37 + 3.0)) * dpr;
            const float alpha =
                0.035f + 0.03f * (0.5f + 0.5f * std::sin(time * 1.1f
                                                         + static_cast<float>(i)));

            const glm::vec2 tip(center.x + std::cos(angle) * length,
                                center.y + std::sin(angle) * length * 0.8f);
            PushLine(out.softLines, center, tip,
                     glm::vec4(rayRgb, std::pow(alpha, 2.2f)), width);
        }
    }

    // --- Broad ambient energy envelope. ---
    PushGlow(out.glows, center, radius * 1.45f,
             C(palette.ambientDeep, 0.12f + 0.045f * pulse));
    PushGlow(out.glows, center, radius * 0.75f,
             C(palette.ambientInner, 0.08f + 0.04f * pulse));

    // --- Orbit arcs. ---
    for (std::size_t i = 0; i < scene.arcs.size(); ++i)
    {
        const Arc& arc = scene.arcs[i];
        const float start = arc.start
                          + time * (0.12f + static_cast<float>(i % 5) * 0.025f)
                          * speed;
        const glm::vec4 color =
            C(palette.arc,
              0.12f + 0.25f * (0.5f + 0.5f * std::sin(time + arc.phase)));

        glm::vec2 previous(0.0f);
        bool hasPrevious = false;

        for (int j = 0; j <= 42; ++j)
        {
            const float angle = start + arc.span * static_cast<float>(j) / 42.0f;
            const float lat = arc.lat
                            + 0.025f * std::sin(angle * 3.0f + time * 0.7f
                                                + arc.phase);
            const Vec3 p{std::cos(lat) * std::cos(angle) * arc.rad,
                         std::sin(lat) * arc.rad,
                         std::cos(lat) * std::sin(angle) * arc.rad};
            const glm::vec2 screen = project(p).screen;

            if (hasPrevious)
            {
                PushShadowedLine(out.lines, out.softLines, previous, screen,
                                 color, arc.w * dpr,
                                 Lrgb(palette.arcShadow),
                                 0.11f, 8.0f, dpr);
            }

            previous = screen;
            hasPrevious = true;
        }
    }

    // --- Latitude scaffolding. ---
    for (int k = 0; k < 13; ++k)
    {
        const float lat = -1.35f + static_cast<float>(k) * 0.225f;
        const glm::vec4 color =
            C(palette.gridLat, 0.09f + static_cast<float>(k % 3) * 0.025f);

        glm::vec2 previous(0.0f);
        bool hasPrevious = false;

        for (int j = 0; j <= 100; ++j)
        {
            if ((j + k * 7) % 37 < 3)
            {
                hasPrevious = false;
                continue;
            }

            const float angle = kTau * static_cast<float>(j) / 100.0f;
            const float rr = 0.94f + 0.012f * std::sin(angle * 9.0f + time + k);
            const Vec3 p{std::cos(lat) * std::cos(angle) * rr,
                         std::sin(lat) * rr,
                         std::cos(lat) * std::sin(angle) * rr};
            const glm::vec2 screen = project(p).screen;

            if (hasPrevious)
            {
                PushLine(out.lines, previous, screen, color, 0.65f * dpr);
            }

            previous = screen;
            hasPrevious = true;
        }
    }

    // --- Longitude scaffolding. ---
    for (int k = 0; k < 18; ++k)
    {
        const float lon = kTau * static_cast<float>(k) / 18.0f + time * 0.035f;
        const glm::vec4 color = C(palette.gridLon, 0.10f);

        glm::vec2 previous(0.0f);
        bool hasPrevious = false;

        for (int j = 0; j <= 80; ++j)
        {
            if ((j + k * 3) % 29 < 2)
            {
                hasPrevious = false;
                continue;
            }

            const float lat = -3.14159265f / 2.0f
                            + static_cast<float>(j) / 80.0f * 3.14159265f;
            const Vec3 p{std::cos(lat) * std::cos(lon),
                         std::sin(lat),
                         std::cos(lat) * std::sin(lon)};
            const glm::vec2 screen = project(p).screen;

            if (hasPrevious)
            {
                PushLine(out.lines, previous, screen, color, 0.55f * dpr);
            }

            previous = screen;
            hasPrevious = true;
        }
    }

    // --- Circuit traces and travelling packets. ---
    for (const Circuit& circuit : scene.circuits)
    {
        const float twist = time * 0.16f + circuit.phase;
        const float rotYOffset = std::sin(twist) * 0.06f;

        Projector circuitProject = project;
        circuitProject.cosY = std::cos(std::atan2(project.sinY, project.cosY)
                                       + rotYOffset);
        circuitProject.sinY = std::sin(std::atan2(project.sinY, project.cosY)
                                       + rotYOffset);

        const glm::vec4 color =
            C(palette.circuit,
              circuit.bright
              * (0.12f + 0.20f * (0.5f + 0.5f * std::sin(time + circuit.phase))));

        std::vector<glm::vec2> screenPoints;
        screenPoints.reserve(circuit.pts.size());
        for (const Vec3& p : circuit.pts)
        {
            screenPoints.push_back(circuitProject(p).screen);
        }

        for (std::size_t i = 1; i < screenPoints.size(); ++i)
        {
            PushShadowedLine(out.lines, out.softLines,
                             screenPoints[i - 1], screenPoints[i],
                             color, circuit.w * dpr,
                             Lrgb(palette.circuitShadow),
                             0.10f, 5.0f, dpr);
        }

        float flow = std::fmod(time * 0.42f + circuit.phase / kTau, 1.0f);
        if (flow < 0.0f)
        {
            flow += 1.0f;
        }

        const std::size_t index = std::min(
            screenPoints.size() - 1,
            static_cast<std::size_t>(flow
                * static_cast<float>(screenPoints.size() - 1)));
        PushGlow(out.glows, screenPoints[index], 7.0f * dpr,
                 C(palette.packet, 0.38f * circuit.bright));
        PushSprite(out.sprites, screenPoints[index],
                   Color(255.0f, 218.0f, 147.0f, 0.45f * circuit.bright),
                   2.0f * dpr);

        // Fading comet tail behind the packet.
        for (int trail = 1; trail <= 3; ++trail)
        {
            float trailFlow = flow - 0.045f * static_cast<float>(trail);
            if (trailFlow < 0.0f)
            {
                trailFlow += 1.0f;
            }

            const std::size_t trailIndex = std::min(
                screenPoints.size() - 1,
                static_cast<std::size_t>(trailFlow
                    * static_cast<float>(screenPoints.size() - 1)));
            PushGlow(out.glows, screenPoints[trailIndex],
                     (4.5f - static_cast<float>(trail)) * dpr,
                     C(palette.packetTrail,
                       0.16f * circuit.bright
                       / static_cast<float>(trail)));
        }
    }

    // --- Fragmented holographic plates. ---
    for (const Fragment& fragment : scene.fragments)
    {
        Projector wobble = project;
        const float wobbleAngle = std::sin(time * 0.2f + fragment.phase) * 0.025f;
        wobble.cosY = std::cos(std::atan2(project.sinY, project.cosY)
                               + wobbleAngle);
        wobble.sinY = std::sin(std::atan2(project.sinY, project.cosY)
                               + wobbleAngle);

        const Projected q = wobble(fragment.p);
        const float flicker =
            0.35f + 0.65f * (0.5f + 0.5f * std::sin(time * 2.1f + fragment.phase));
        const float alpha = (fragment.type > 0.82f ? 0.32f : 0.10f)
                          * flicker * (q.z > 0.0f ? 1.0f : 0.55f);
        const glm::vec4 color = C(palette.fragment, alpha);

        const float halfW = fragment.w * q.s * 0.5f * dpr;
        const float halfH = fragment.h * q.s * 0.5f * dpr;
        const float angle = fragment.rot + time * 0.025f;
        const float ca = std::cos(angle);
        const float sa = std::sin(angle);

        const auto place = [&](float x, float y)
        {
            return glm::vec2(q.screen.x + x * ca - y * sa,
                             q.screen.y + x * sa + y * ca);
        };

        if (fragment.type > 0.45f)
        {
            const glm::vec2 tl = place(-halfW, -halfH);
            const glm::vec2 tr = place(halfW, -halfH);
            const glm::vec2 br = place(halfW, halfH);
            const glm::vec2 bl = place(-halfW, halfH);

            PushLine(out.lines, tl, tr, color, 0.65f * dpr);
            PushLine(out.lines, tr, br, color, 0.65f * dpr);
            PushLine(out.lines, br, bl, color, 0.65f * dpr);
            PushLine(out.lines, bl, tl, color, 0.65f * dpr);
            PushLine(out.lines, place(-halfW, 0.0f), place(halfW, 0.0f),
                     color, 0.65f * dpr);
        }
        else
        {
            PushLine(out.lines, place(-halfW, 0.0f), place(halfW, halfH * 0.3f),
                     color, 0.65f * dpr);
            PushLine(out.lines, place(halfW, halfH * 0.3f), place(halfW, halfH),
                     color, 0.65f * dpr);
        }
    }

    // --- Dense point cloud. The thinking pulse is continuously faded in so
    // the shell breathes during the think state without a threshold pop. ---
    for (const Particle& particle : scene.particles)
    {
        const float scale =
            1.0f + 0.025f * thinkMix
                  * std::sin(time * 2.0f + particle.phase);
        const Projected q = project(particle.p, scale);

        const float shimmer =
            0.25f + 0.75f * (0.5f + 0.5f * std::sin(time * particle.speed * 2.0f
                                                    + particle.phase));
        const float alpha = (particle.kind > 0.88f ? 0.7f : 0.25f)
                          * shimmer * (q.z > 0.0f ? 1.0f : 0.55f);
        const float size = particle.sz * q.s
                         * (particle.kind > 0.94f ? 2.1f : 1.0f);

        glm::vec4 tint;
        if (true && particle.kind <= 0.94f)
        {
            tint = Color(palette.particleCool.r + shimmer * 45.0f,
                         palette.particleCool.g + shimmer * 55.0f,
                         palette.particleCool.b,
                         alpha);
        }
        else
        {
            tint = Color(palette.particleWarm.r,
                         palette.particleWarm.g + shimmer * 55.0f,
                         palette.particleWarm.b + shimmer * 45.0f,
                         alpha);
        }

        PushSprite(out.sprites, q.screen, tint,
                   std::max(1.5f, size * 2.0f * dpr));

        if (particle.kind > 0.986f)
        {
            PushGlow(out.glows, q.screen, 9.0f * dpr,
                     C(palette.sparkleGlow, 0.25f));

            // Four-point lens sparkle on the hottest motes.
            const float arm = (5.0f + 5.0f * shimmer) * dpr;
            const glm::vec4 sparkle = C(palette.sparkleCore, 0.30f * shimmer);
            PushLine(out.lines, q.screen - glm::vec2(arm, 0.0f),
                     q.screen + glm::vec2(arm, 0.0f), sparkle, 0.7f * dpr);
            PushLine(out.lines, q.screen - glm::vec2(0.0f, arm),
                     q.screen + glm::vec2(0.0f, arm), sparkle, 0.7f * dpr);
        }
    }

    // --- Orbiting comet trails, drawn behind the kernel. ---
    const float coreR = radius * (0.18f + 0.012f * pulse);
    for (int i = 0; i < 3; ++i)
    {
        const float tilt = 0.6f + static_cast<float>(i) * 0.35f
                         + time * 0.05f * (i % 2 != 0 ? -1.0f : 1.0f);
        const float orbitRx = coreR * (2.1f + 0.55f * static_cast<float>(i));
        const float orbitRy = orbitRx * (0.30f + 0.07f * static_cast<float>(i));
        const float spin = time * (0.9f - 0.18f * static_cast<float>(i)) * speed
                         + static_cast<float>(i) * 2.1f;
        const float ct = std::cos(tilt);
        const float st = std::sin(tilt);

        for (int t = 0; t < 20; ++t)
        {
            const float angle = spin - static_cast<float>(t) * 0.05f;
            const float ex = orbitRx * std::cos(angle);
            const float ey = orbitRy * std::sin(angle);
            const glm::vec2 point(center.x + ex * ct - ey * st,
                                  center.y + ex * st + ey * ct);
            const float fade = 1.0f - static_cast<float>(t) / 20.0f;

            if (t == 0)
            {
                PushGlow(out.glows, point, 7.5f * dpr,
                         Color(255.0f, 228.0f, 176.0f, 0.55f));
                PushSprite(out.sprites, point,
                           Color(255.0f, 246.0f, 220.0f, 0.8f), 3.0f * dpr);
            }
            else
            {
                PushSprite(out.sprites, point,
                           Color(255.0f, 190.0f, 105.0f,
                                 0.45f * fade * fade),
                           std::max(1.2f, (3.4f * fade + 0.6f) * dpr));
            }
        }
    }

    // --- Bright central kernel (toggle: 核心光晕). ---
    if (effects.coreGlow)
    {
        PushGlow(out.glows, center, coreR * 3.4f,
                 Color(255.0f, 118.0f, 22.0f, 0.24f + 0.08f * pulse));
        PushGlow(out.glows, center, coreR * 1.45f,
                 Color(255.0f, 174.0f, 66.0f, 0.28f + 0.15f * pulse));
    }

    // --- Rotating energy rays (toggle: 能量射线). Their 9 Hz flicker is
    // deliberately bright, which is why they are off unless asked for. ---
    if (effects.energyRays)
    {
        for (int i = 0; i < 7; ++i)
        {
            const float flicker =
                0.55f + 0.45f
                * std::sin(time * 9.0f + static_cast<float>(i) * 2.3f);
            const float angle =
                time * 0.21f * static_cast<float>(i + 1)
                + static_cast<float>(i) * kTau / 7.0f;
            const float length =
                coreR * (1.7f + 0.9f * RndDet(i, 0.0f, 1.0f));
            const glm::vec2 tip =
                center + glm::vec2(std::cos(angle), std::sin(angle)) * length;

            PushLine(out.softLines, center, tip,
                     glm::vec4(Lrgb(glm::vec3(255.0f, 182.0f, 96.0f)),
                               0.20f * flicker),
                     5.0f * dpr);
            PushLine(out.lines, center, tip,
                     Color(255.0f, 226.0f, 172.0f, 0.30f * flicker),
                     1.1f * dpr);
        }
    }

    // --- Flickering electric arcs between shell nodes. ---
    {
        const int burst = static_cast<int>(std::floor(time * 7.0f));
        for (int i = 0; i < 4; ++i)
        {
            const double seed = static_cast<double>(burst * 13 + i * 101);
            float angle = R(seed) * kTau;
            float rr = coreR * (1.5f + R(seed + 1.0) * 0.7f);
            glm::vec2 previous =
                center + glm::vec2(std::cos(angle), std::sin(angle)) * rr;

            // A short wandering filament: small angular and radial steps keep
            // it reading as crackling electricity instead of loose geometry.
            for (int s = 1; s <= 9; ++s)
            {
                const float t = static_cast<float>(s) / 9.0f;
                angle += (R(seed + 2.0 + s) - 0.5f) * 0.24f;
                rr += (R(seed + 20.0 + s) - 0.5f) * coreR * 0.30f;
                rr = std::max(rr, coreR * 0.9f);

                const glm::vec2 point =
                    center + glm::vec2(std::cos(angle), std::sin(angle)) * rr;
                const float alpha =
                    (0.18f + 0.45f * R(seed + 40.0 + s))
                    * (1.0f - 0.75f * t);

                PushLine(out.softLines, previous, point,
                         glm::vec4(Lrgb(palette.arcElectric),
                                   std::pow(alpha * 0.7f, 2.2f)),
                         3.2f * dpr);
                PushLine(out.lines, previous, point,
                         C(palette.arcElectricCore, alpha), 1.0f * dpr);
                previous = point;
            }
        }
    }

    for (int k = 0; k < 7; ++k)
    {
        const float spin =
            time * (k % 2 != 0 ? -0.25f : 0.19f) * static_cast<float>(k + 1)
            * speed + static_cast<float>(k) * 0.17f;
        const float rx = coreR * (1.0f + static_cast<float>(k) * 0.19f);
        const float ry = coreR * (0.32f + static_cast<float>(k) * 0.10f);
        const float cs = std::cos(spin);
        const float sn = std::sin(spin);
        const float width = (k == 2 ? 1.8f : 0.8f) * dpr;
        const glm::vec4 color =
            Color(255.0f, 160.0f + static_cast<float>(k) * 9.0f,
                  65.0f + static_cast<float>(k) * 8.0f,
                  0.18f + static_cast<float>(k) * 0.025f);

        glm::vec2 previous(0.0f);
        for (int j = 0; j <= 48; ++j)
        {
            const float angle = kTau * static_cast<float>(j) / 48.0f;
            const float ex = rx * std::cos(angle);
            const float ey = ry * std::sin(angle);
            const glm::vec2 point(center.x + ex * cs - ey * sn,
                                  center.y + ex * sn + ey * cs);

            if (j > 0)
            {
                PushShadowedLine(out.lines, out.softLines, previous, point,
                                 color, width,
                                 Lrgb(glm::vec3(255.0f, 154.0f, 40.0f)),
                                 0.14f, 12.0f, dpr);
            }

            previous = point;
        }
    }

    // Orbiting shards around the kernel.
    for (int i = 0; i < 44; ++i)
    {
        const float angle =
            static_cast<float>(i) / 44.0f * kTau
            + time * (i % 2 != 0 ? -0.7f : 0.8f);
        const float rr = coreR * RndDet(i, 0.5f, 1.5f);
        const float cx = std::cos(angle) * rr;
        const float cy = std::sin(angle) * rr * 0.68f;
        const float rotation = angle + time * 0.2f;
        const float ca = std::cos(rotation);
        const float sa = std::sin(rotation);

        const auto place = [&](float x, float y)
        {
            return glm::vec2(center.x + cx + (x * ca - y * sa) * dpr,
                             center.y + cy + (x * sa + y * ca) * dpr);
        };

        const glm::vec4 color =
            Color(255.0f, 175.0f + 60.0f * std::sin(static_cast<float>(i)),
                  112.0f, 0.45f);

        PushLine(out.lines, place(-5.0f, -2.0f), place(5.0f, -2.0f),
                 color, 0.8f * dpr);
        PushLine(out.lines, place(5.0f, -2.0f), place(8.0f, 3.0f),
                 color, 0.8f * dpr);
    }

    // --- White-hot core disk (toggle: 高光核心). Off by default because it
    // reads as a star rather than a soft kernel. ---
    if (effects.highlightCore)
    {
        const float brightness =
            std::clamp(effects.highlightBrightness, 0.1f, 2.0f);
        const float scale = std::clamp(effects.highlightSize, 0.3f, 3.0f);
        PushGlow(out.glows, center, coreR * 0.85f * scale,
                 Color(255.0f, 208.0f, 126.0f, 0.88f * brightness));
        PushGlow(out.glows, center, coreR * 0.30f * scale,
                 Color(255.0f, 244.0f, 211.0f, 1.0f * brightness));
    }

    // --- Anamorphic lens accents (toggles: 横向亮线 / 竖向光柱). They are
    // two separate switches because the full cross reads as a bright star
    // flare and usually wants to stay off. The horizontal lens is the pair of
    // stacked lines: a long thin one and a shorter, wider bloom. ---
    if (effects.horizontalStreak)
    {
        PushGlowEllipse(out.glows, center, radius * 1.9f, radius * 0.030f,
                        Color(255.0f, 228.0f, 182.0f,
                              0.55f * (0.92f + 0.08f * pulse)));
        PushGlowEllipse(out.glows, center, radius * 0.75f, radius * 0.065f,
                        Color(255.0f, 220.0f, 168.0f, 0.45f));
    }
    if (effects.verticalPillar)
    {
        PushGlowEllipse(out.glows, center, radius * 0.024f, radius * 0.55f,
                        Color(255.0f, 232.0f, 192.0f, 0.30f));
    }

    // --- Repeating shockwave racing outward from the kernel. ---
    {
        const float period = 2.6f;
        float phase = std::fmod(time, period) / period;
        if (phase < 0.0f)
        {
            phase += 1.0f;
        }

        const float rr = coreR * 1.4f + phase * radius * 1.05f;
        const float fade = std::pow(1.0f - phase, 2.4f);
        const float width = (2.8f * (1.0f - phase) + 0.7f) * dpr;
        const glm::vec4 color = C(palette.shockwave, 0.5f * fade);
        const glm::vec4 halo(glm::vec3(Lrgb(palette.shockwaveHalo)),
                             std::pow(0.22f * fade, 2.2f));

        glm::vec2 previous(0.0f);
        for (int j = 0; j <= 72; ++j)
        {
            const float angle = kTau * static_cast<float>(j) / 72.0f;
            const glm::vec2 point(center.x + std::cos(angle) * rr,
                                  center.y + std::sin(angle) * rr * 0.74f);
            if (j > 0)
            {
                PushLine(out.softLines, previous, point, halo, width * 5.0f);
                PushLine(out.lines, previous, point, color, width);
            }
            previous = point;
        }
    }

    // --- Scattered outward sparks. The count stays constant so state changes
    // only vary their brightness. ---
    {
        const float sparkGain =
            std::min(1.15f, 0.65f + 0.22f * thinkMix + 0.45f * speakMix);
        const float angularSpeed = 0.35f + 0.85f * thinkMix;

        for (int i = 0; i < 170; ++i)
        {
            const float angle =
                static_cast<float>(i) * 2.399f + time * angularSpeed;
            const float rr = radius
                * (0.18f + static_cast<float>((i * 73) % 101) / 100.0f * 0.92f);
            const float wobble = 1.0f + 0.035f * std::sin(time * 2.0f
                                                         + static_cast<float>(i));
            const float x = center.x + std::cos(angle) * rr * wobble;
            const float y = center.y + std::sin(angle) * rr * 0.72f * wobble;
            const float alpha =
                (0.12f + 0.38f * (0.5f + 0.5f * std::sin(time * 3.0f
                                                       + static_cast<float>(i)
                                                             * 1.7f)))
                * sparkGain;

            PushSprite(out.sprites, {x, y},
                       Color(255.0f, 150.0f + alpha * 100.0f,
                             55.0f + alpha * 70.0f, alpha),
                       std::max(1.0f, (1.0f + alpha * 1.8f) * dpr));
        }
    }

    // --- Expanding sensing / speech rings. Cadence, colour and weight blend
    // continuously between idle, thinking and speaking. ---
    {
        const int ringCount = 3;
        const float ringRate = 0.18f + 0.67f * thinkMix + 0.25f * speakMix;
        const float ringSpan = 0.28f + 0.06f * thinkMix + 0.48f * speakMix;
        const float ringAlpha =
            0.10f + 0.05f * thinkMix + 0.12f * speakMix;
        const float ringWidth =
            (0.8f + 0.2f * thinkMix + 0.7f * speakMix) * dpr;

        glm::vec3 ringSrgb = glm::mix(glm::vec3(110.0f, 200.0f, 255.0f),
                                      glm::vec3(190.0f, 226.0f, 255.0f),
                                      thinkMix);
        ringSrgb = glm::mix(ringSrgb, glm::vec3(255.0f, 190.0f, 110.0f),
                            speakMix);

        for (int k = 0; k < ringCount; ++k)
        {
            float phase = std::fmod(time * ringRate
                                    + static_cast<float>(k) / ringCount,
                                    1.0f);
            if (phase < 0.0f)
            {
                phase += 1.0f;
            }

            const float rr = radius * (0.48f + phase * ringSpan);
            const glm::vec4 color = C(ringSrgb, (1.0f - phase) * ringAlpha);

            glm::vec2 previous(0.0f);
            for (int j = 0; j <= 96; ++j)
            {
                const float angle = kTau * static_cast<float>(j) / 96.0f;
                const glm::vec2 point(center.x + std::cos(angle) * rr,
                                      center.y + std::sin(angle) * rr * 0.74f);
                if (j > 0)
                {
                    if (speakMix > 0.004f)
                    {
                        const glm::vec4 halo(
                            glm::vec3(Lrgb(glm::vec3(255.0f, 160.0f, 80.0f))),
                            std::pow((1.0f - phase) * 0.30f
                                     * speakMix, 2.2f));
                        PushLine(out.softLines, previous, point, halo,
                                 ringWidth + 7.0f * dpr * speakMix);
                    }
                    PushLine(out.lines, previous, point, color, ringWidth);
                }
                previous = point;
            }
        }

        if (speakMix > 0.004f)
        {
            // Voice waveform rings: the core itself becomes the speaker. The
            // amplitude follows the reply's envelope.
            const float level = std::clamp(audioLevel, 0.0f, 1.0f);
            const float beat = (0.6f + 0.4f * std::sin(time * 7.5f))
                             * (0.5f + 0.5f * level);

            for (int layer = 0; layer < 2; ++layer)
            {
                const float base = radius * (0.54f + 0.17f * layer);
                const float amp = radius * (0.035f - 0.008f * layer)
                                * (0.45f + 0.70f * level);
                const float phase = time * (2.1f + 0.7f * layer);
                const glm::vec4 color =
                    Color(255.0f, 190.0f, 108.0f,
                          (0.30f - 0.10f * layer) * beat * speakMix);
                const glm::vec4 halo(
                    glm::vec3(Lrgb(glm::vec3(255.0f, 150.0f, 64.0f))),
                    std::pow((0.22f - 0.07f * layer) * speakMix, 2.2f));

                glm::vec2 previous(0.0f);
                for (int j = 0; j <= 160; ++j)
                {
                    const float angle =
                        kTau * static_cast<float>(j) / 160.0f;
                    const float wave =
                        0.55f * std::sin(angle * 6.0f + phase)
                      + 0.30f * std::sin(angle * 11.0f - phase * 1.6f + 1.3f)
                      + 0.15f * std::sin(angle * 19.0f + phase * 2.3f);
                    const float rr = base + amp * wave;
                    const glm::vec2 point(
                        center.x + std::cos(angle) * rr,
                        center.y + std::sin(angle) * rr * 0.74f);
                    if (j > 0)
                    {
                        PushLine(out.softLines, previous, point, halo,
                                 (7.0f - 2.0f * layer) * dpr * speakMix);
                        PushLine(out.lines, previous, point, color,
                                 (1.4f - 0.3f * layer) * dpr);
                    }
                    previous = point;
                }
            }
        }
    }
}

} // namespace klina::hologram::detail
