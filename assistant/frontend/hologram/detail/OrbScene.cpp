#include "frontend/hologram/detail/HologramInternal.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace klina::hologram::detail
{

Vec3 RotateAroundAxis(const Vec3& v, const Vec3& axis, float angle)
{
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    const float d = v.x * axis.x + v.y * axis.y + v.z * axis.z;

    return {v.x * c + (axis.y * v.z - axis.z * v.y) * s + axis.x * d * (1.0f - c),
            v.y * c + (axis.z * v.x - axis.x * v.z) * s + axis.y * d * (1.0f - c),
            v.z * c + (axis.x * v.y - axis.y * v.x) * s + axis.z * d * (1.0f - c)};
}

void BuildStars(std::vector<Star>& stars, int width, int height)
{
    stars.clear();
    stars.reserve(760);

    // A stage needs depth behind the hologram. The old field was so faint
    // (alpha <= 0.55 at 0.3-1.3 px) that large stretches of frame read as
    // flat black. Most stars stay small and quiet; a few brighter points and
    // a wider size spread give the backdrop parallax without turning into
    // noise.
    Rng rng(1000.0);
    for (int i = 0; i < 760; ++i)
    {
        const bool bright = rng.Next() < 0.12;
        stars.push_back({rng.Range(0.0f, static_cast<float>(width)),
                         rng.Range(0.0f, static_cast<float>(height)),
                         bright ? rng.Range(1.3f, 2.4f)
                                : rng.Range(0.35f, 1.3f),
                         bright ? rng.Range(0.45f, 0.85f)
                                : rng.Range(0.08f, 0.48f),
                         rng.Range(0.0f, kTau)});
    }
}

void BuildScene(Scene& scene)
{
    Rng rng(4242.0);

    // --- Surface point cloud. ---
    scene.particles.reserve(2800);
    for (int i = 0; i < 2800; ++i)
    {
        const float u = rng.Range(-1.0f, 1.0f);
        const float a = rng.Range(0.0f, kTau);
        const float rr = std::sqrt(std::max(0.0f, 1.0f - u * u));
        const float rad = rng.Range(0.78f, 1.12f);

        Particle particle;
        particle.p = {rr * std::cos(a) * rad, u * rad, rr * std::sin(a) * rad};
        particle.sz = rng.Range(0.35f, 1.45f);
        particle.phase = rng.Range(0.0f, kTau);
        particle.speed = rng.Range(0.2f, 1.1f);
        particle.kind = rng.Next();
        scene.particles.push_back(particle);
    }

    // --- Dense geodesic-ish circuit traces. ---
    scene.circuits.reserve(92);
    for (int i = 0; i < 92; ++i)
    {
        const float lat = rng.Range(-1.22f, 1.22f);
        const float lon = rng.Range(0.0f, kTau);
        const float len = rng.Range(0.16f, 0.62f);
        const float dir = rng.Next() < 0.5f ? -1.0f : 1.0f;
        const int steps = 4 + static_cast<int>(rng.Range(0.0f, 9.0f));

        Circuit circuit;
        circuit.pts.reserve(static_cast<std::size_t>(steps));

        float a = lon;
        float b = lat;
        for (int j = 0; j < steps; ++j)
        {
            const float rr = 0.83f + rng.Range(-0.1f, 0.12f);
            circuit.pts.push_back({std::cos(b) * std::cos(a) * rr,
                                   std::sin(b) * rr,
                                   std::cos(b) * std::sin(a) * rr});
            a += dir * len / static_cast<float>(steps)
               * rng.Range(0.65f, 1.4f);
            b += rng.Range(-0.045f, 0.045f);
        }

        circuit.phase = rng.Range(0.0f, kTau);
        circuit.w = rng.Range(0.45f, 1.5f);
        circuit.bright = rng.Range(0.2f, 1.0f);
        scene.circuits.push_back(circuit);
    }

    // --- Broken orbit arcs. ---
    scene.arcs.reserve(38);
    for (int i = 0; i < 38; ++i)
    {
        Arc arc;
        arc.lat = rng.Range(-1.35f, 1.35f);
        arc.start = rng.Range(0.0f, kTau);
        arc.span = rng.Range(0.15f, 1.6f);
        arc.rad = rng.Range(0.78f, 1.16f);
        arc.phase = rng.Range(0.0f, kTau);
        arc.w = rng.Range(0.5f, 2.2f);
        scene.arcs.push_back(arc);
    }

    // --- Floating holographic plates and dashes. ---
    scene.fragments.reserve(520);
    for (int i = 0; i < 520; ++i)
    {
        const float u = rng.Range(-1.0f, 1.0f);
        const float a = rng.Range(0.0f, kTau);
        const float rr = std::sqrt(std::max(0.0f, 1.0f - u * u));
        const float rad = rng.Range(0.72f, 1.15f);

        Fragment fragment;
        fragment.p = {rr * std::cos(a) * rad, u * rad, rr * std::sin(a) * rad};
        fragment.w = rng.Range(2.0f, 20.0f);
        fragment.h = rng.Range(1.0f, 7.0f);
        fragment.rot = rng.Range(-1.0f, 1.0f);
        fragment.phase = rng.Range(0.0f, kTau);
        fragment.type = rng.Next();
        scene.fragments.push_back(fragment);
    }
}

} // namespace klina::hologram::detail
