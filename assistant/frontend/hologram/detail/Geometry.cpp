#include "frontend/hologram/detail/HologramInternal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <type_traits>
#include <vector>

#include "klina/common/Log.h"

namespace klina::hologram::detail
{

// Moves an already-built HUD assembly without changing its look. Positions
// are transformed about `origin`; sprite sizes scale with it, while ribbons
// and glow quads carry their size in the baked vertex positions, so a single
// pass shrinks the whole orb — shells, arcs, rays and all.
void TransformGeometry(FrameGeometry& geometry,
                       const glm::vec2& origin,
                       const glm::vec2& target,
                       float scale)
{
    const auto moved = [&](const glm::vec2& p)
    {
        return target + (p - origin) * scale;
    };
    for (UiVertex& vertex : geometry.sprites)
    {
        vertex.position = moved(vertex.position);
        vertex.size *= scale;
    }
    for (UiVertex& vertex : geometry.starSprites)
    {
        vertex.position = moved(vertex.position);
        vertex.size *= scale;
    }
    for (UiVertex& vertex : geometry.lines)
    {
        vertex.position = moved(vertex.position);
    }
    for (UiVertex& vertex : geometry.softLines)
    {
        vertex.position = moved(vertex.position);
    }
    for (UiVertex& vertex : geometry.glows)
    {
        vertex.position = moved(vertex.position);
    }
}

void AppendGeometry(FrameGeometry& target, FrameGeometry& source)
{
    const auto append = [](std::vector<UiVertex>& dst,
                           std::vector<UiVertex>& src)
    {
        dst.insert(dst.end(), std::make_move_iterator(src.begin()),
                   std::make_move_iterator(src.end()));
        src.clear();
    };
    append(target.sprites, source.sprites);
    append(target.starSprites, source.starSprites);
    append(target.lines, source.lines);
    append(target.softLines, source.softLines);
    append(target.glows, source.glows);
    target.texts.insert(target.texts.end(),
                        std::make_move_iterator(source.texts.begin()),
                        std::make_move_iterator(source.texts.end()));
    source.texts.clear();
    // Keep-outs are not visible geometry, but a later layer's labels must still
    // know where an earlier layer put its planets and rings.
    target.labelObstacles.insert(
        target.labelObstacles.end(),
        std::make_move_iterator(source.labelObstacles.begin()),
        std::make_move_iterator(source.labelObstacles.end()));
    source.labelObstacles.clear();
    target.labelBoxes.insert(
        target.labelBoxes.end(),
        std::make_move_iterator(source.labelBoxes.begin()),
        std::make_move_iterator(source.labelBoxes.end()));
    source.labelBoxes.clear();
    target.labelTexts.insert(
        target.labelTexts.end(),
        std::make_move_iterator(source.labelTexts.begin()),
        std::make_move_iterator(source.labelTexts.end()));
    source.labelTexts.clear();
    target.textLabels.insert(
        target.textLabels.end(),
        std::make_move_iterator(source.textLabels.begin()),
        std::make_move_iterator(source.textLabels.end()));
    source.textLabels.clear();
    // Body records are audit evidence, not draw calls; they still have to reach
    // the frame-level audit across layer boundaries, so a scene assembled from
    // several layers reports every sphere it drew.
    target.bodies.insert(target.bodies.end(),
                         std::make_move_iterator(source.bodies.begin()),
                         std::make_move_iterator(source.bodies.end()));
    source.bodies.clear();
}

void PushSprite(std::vector<UiVertex>& sprites,
                const glm::vec2& position,
                const glm::vec4& color,
                float size,
                float viewDepth)
{
    sprites.push_back(
        {position, color, size, 0.0f, glm::vec2(0.0f), viewDepth});
}

void PushStarSprite(std::vector<UiVertex>& starSprites,
                    const glm::vec2& position,
                    const glm::vec4& color,
                    float size,
                    float cell,
                    float viewDepth)
{
    // local.x carries the atlas column through the shared UI vertex layout;
    // local.y stays free for a future rotation.
    starSprites.push_back(
        {position, color, size, 0.0f, glm::vec2(cell, 0.0f), viewDepth});
}

// Expands a segment into two screen-space triangles. GL line width is clamped
// to one pixel in a core profile, so every stroke is built as a ribbon.
void PushLine(std::vector<UiVertex>& lines,
              const glm::vec2& a,
              const glm::vec2& b,
              const glm::vec4& color,
              float width,
              float viewDepth)
{
    const glm::vec2 delta = b - a;
    const float length = glm::length(delta);
    if (length < 0.0001f)
    {
        return;
    }

    const glm::vec2 direction = delta / length;
    const glm::vec2 normal(-direction.y, direction.x);
    const float half = std::max(width, 1.0f) * 0.5f;
    const glm::vec2 offset = normal * half;

    const glm::vec2 p0 = a + offset;
    const glm::vec2 p1 = a - offset;
    const glm::vec2 p2 = b + offset;
    const glm::vec2 p3 = b - offset;

    lines.push_back({p0, color, 0.0f, 1.0f, glm::vec2(0.0f), viewDepth});
    lines.push_back({p1, color, 0.0f, -1.0f, glm::vec2(0.0f), viewDepth});
    lines.push_back({p2, color, 0.0f, 1.0f, glm::vec2(0.0f), viewDepth});
    lines.push_back({p1, color, 0.0f, -1.0f, glm::vec2(0.0f), viewDepth});
    lines.push_back({p3, color, 0.0f, -1.0f, glm::vec2(0.0f), viewDepth});
    lines.push_back({p2, color, 0.0f, 1.0f, glm::vec2(0.0f), viewDepth});
}

// A flat triangle with no edge falloff. Mesh faces use it for a faint surface
// tint; being additive, overlapping faces accumulate like layered glass.
void PushTriangle(std::vector<UiVertex>& lines,
                  const glm::vec2& a,
                  const glm::vec2& b,
                  const glm::vec2& c,
                  const glm::vec4& color)
{
    lines.push_back({a, color, 0.0f, 0.0f, glm::vec2(0.0f)});
    lines.push_back({b, color, 0.0f, 0.0f, glm::vec2(0.0f)});
    lines.push_back({c, color, 0.0f, 0.0f, glm::vec2(0.0f)});
}

// Elliptical variant of the radial glow, used for anamorphic lens streaks and
// star flares that are much wider than they are tall.
void PushGlowEllipse(std::vector<UiVertex>& glows,
                     const glm::vec2& center,
                     float radiusX,
                     float radiusY,
                     const glm::vec4& color,
                     float viewDepth)
{
    const float x0 = center.x - radiusX;
    const float x1 = center.x + radiusX;
    const float y0 = center.y - radiusY;
    const float y1 = center.y + radiusY;

    glows.push_back(
        {{x0, y0}, color, 0.0f, 0.0f, {-1.0f, -1.0f}, viewDepth});
    glows.push_back(
        {{x1, y0}, color, 0.0f, 0.0f, {1.0f, -1.0f}, viewDepth});
    glows.push_back(
        {{x1, y1}, color, 0.0f, 0.0f, {1.0f, 1.0f}, viewDepth});
    glows.push_back(
        {{x0, y0}, color, 0.0f, 0.0f, {-1.0f, -1.0f}, viewDepth});
    glows.push_back(
        {{x1, y1}, color, 0.0f, 0.0f, {1.0f, 1.0f}, viewDepth});
    glows.push_back(
        {{x0, y1}, color, 0.0f, 0.0f, {-1.0f, 1.0f}, viewDepth});
}

void PushGlow(std::vector<UiVertex>& glows,
              const glm::vec2& center,
              float radius,
              const glm::vec4& color,
              float viewDepth)
{
    PushGlowEllipse(glows, center, radius, radius, color, viewDepth);
}

// Canvas shadowBlur draws a blurred copy of the stroke in the shadow color
// behind it. Two wide, low-alpha ribbons behind the crisp stroke stand in for
// that Gaussian tail (one for the spread, one for the tight halo).
void PushShadowedLine(std::vector<UiVertex>& lines,
                      std::vector<UiVertex>& softLines,
                      const glm::vec2& a,
                      const glm::vec2& b,
                      const glm::vec4& color,
                      float width,
                      const glm::vec3& shadowRgb,
                      float shadowAlpha,
                      float blur,
                      float dpr)
{
    const float alpha = std::pow(shadowAlpha, 2.2f);
    PushLine(softLines, a, b, glm::vec4(shadowRgb, alpha),
             width + blur * 2.4f * dpr);
    PushLine(lines, a, b, color, width);
}

// --- Celestial style --------------------------------------------------------
//
// The palette and the recipe in HologramInternal.h are the single definition
// of how a planet or star looks. The ambient solar system, director-authored
// bodies3d layers and anything added later all render through here, so a Mars
// is the same red in every scene and a star is the same corona.

CelestialLook MatchCelestialBody(const std::string& text)
{
    std::string probe = text;
    for (char& ch : probe)
    {
        if (ch >= 'A' && ch <= 'Z')
        {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    struct Entry
    {
        const char* latin;
        const char* han;
        float r;
        float g;
        float b;
        bool ring;
        bool star;
    };
    // Ordered most specific first: a body named "saturn" must not be caught
    // by a shorter token in another name.
    static const Entry kPlanets[] = {
        {"mercury", "水星", 184.0f, 184.0f, 190.0f, false, false},
        {"venus", "金星", 255.0f, 206.0f, 120.0f, false, false},
        {"earth", "地球", 106.0f, 168.0f, 255.0f, false, false},
        {"mars", "火星", 240.0f, 116.0f, 72.0f, false, false},
        {"jupiter", "木星", 238.0f, 184.0f, 126.0f, false, false},
        {"saturn", "土星", 244.0f, 216.0f, 160.0f, true, false},
        {"uranus", "天王星", 138.0f, 224.0f, 236.0f, false, false},
        {"neptune", "海王星", 96.0f, 132.0f, 242.0f, false, false},
        {"moon", "月球", 198.0f, 198.0f, 202.0f, false, false},
        {"luna", "月亮", 198.0f, 198.0f, 202.0f, false, false},
        {"sun", "太阳", 255.0f, 214.0f, 150.0f, false, true},
    };
    for (const Entry& entry : kPlanets)
    {
        if (probe.find(entry.latin) != std::string::npos
            || probe.find(entry.han) != std::string::npos)
        {
            CelestialLook look;
            look.color = glm::vec3(entry.r, entry.g, entry.b);
            look.known = true;
            look.ring = entry.ring;
            look.star = entry.star;
            return look;
        }
    }
    return CelestialLook{};
}

void PushCelestialOrb(FrameGeometry& out,
                      const CelestialOrb& orb,
                      const Palette& palette,
                      const glm::vec3& accent,
                      float mix,
                      float dpr)
{
    constexpr float kTwoPi = 6.28318530717958647692f;
    if (mix <= 0.002f || orb.radius <= 0.0f)
    {
        return;
    }
    const float r = std::max(orb.radius, 1.2f * dpr);
    const glm::vec3 hot = palette.sparkleCore;
    // Planets keep their literal hue, nudged toward the palette accent so they
    // sit in the composition instead of looking pasted on.
    const glm::vec3 color = glm::mix(orb.color, accent, 0.16f);
    const glm::vec3 warm = glm::mix(accent, palette.particleWarm, 0.45f);

    if (orb.star)
    {
        // A star is a source: corona, slow rays, a white-hot core. The core
        // diameter is ~1.0 r so the star's disc stays visibly larger than a
        // planet of the same authored radius (a planet's rim sits at 0.94 r
        // while its hot core is only 0.92 r across); the wide corona at
        // 3.6 r is what makes it the light of the scene in the reference.
        PushGlow(out.glows, orb.center, r * 3.60f, C(warm, mix * 0.13f),
                 orb.depth);
        PushGlow(out.glows, orb.center, r * 1.90f, C(hot, mix * 0.22f),
                 orb.depth);
        PushGlow(out.glows, orb.center, r * 1.05f, C(hot, mix * 0.38f),
                 orb.depth);
        PushSprite(out.sprites, orb.center, C(hot, mix * 0.95f), r * 1.00f,
                   orb.depth);
        for (int ray = 0; ray < 12; ++ray)
        {
            const float a = kTwoPi * static_cast<float>(ray) / 12.0f
                + orb.time * 0.08f;
            const glm::vec2 dir(std::cos(a), std::sin(a));
            PushLine(out.lines, orb.center + dir * r * 1.35f,
                     orb.center + dir * r * (2.4f + 0.35f * std::sin(orb.time
                                                                   + static_cast<float>(ray))),
                     C(warm, mix * 0.14f), 1.1f * dpr);
        }
        PushScreenEllipseArc(out, orb.center, r * 1.55f, r * 1.55f,
                             orb.time * 0.20f, kTwoPi * 0.72f,
                             C(warm, mix * 0.30f), 1.3f * dpr, 40);
        PushScreenEllipseArc(out, orb.center, r * 1.85f, r * 1.85f,
                             -orb.time * 0.14f, kTwoPi * 0.55f,
                             C(hot, mix * 0.16f), 1.0f * dpr, 48);
        return;
    }

    if (orb.ring)
    {
        // Saturn's ring is one ellipse around the body: the near half crosses
        // in front of the disc and the far half behind it, exactly as the real
        // ring reads from this camera. The slow turn keeps it alive.
        const float tilt = orb.time * 0.05f;
        PushScreenEllipseArc(out, orb.center, r * kCelestialRingRadius,
                             r * kCelestialRingRadius
                                 * kCelestialRingSquash,
                             tilt, kTwoPi,
                             C(color, mix * kCelestialRingAlpha),
                             1.1f * dpr, 40);
        PushScreenEllipseArc(out, orb.center, r * 1.78f, r * 0.50f, tilt,
                             kTwoPi, C(color, mix * 0.16f), 0.9f * dpr, 36);
    }

    // A planet reads as a lit disc with its own halo, not a dot.
    PushGlow(out.glows, orb.center, r * kCelestialHaloRadius,
             C(color, mix * kCelestialHaloAlpha), orb.depth);
    PushGlow(out.glows, orb.center, r * kCelestialInnerRadius,
             C(color, mix * kCelestialInnerAlpha), orb.depth);
    // PushSprite's size is the sprite's diameter.
    PushSprite(out.sprites, orb.center,
               C(glm::mix(color, hot, kCelestialCoreWhiten),
                 mix * kCelestialCoreAlpha),
               r * kCelestialCoreDiameter, orb.depth);
    // A saturated rim keeps Mars red and Neptune blue where the additive core
    // washes toward white.
    PushScreenEllipseArc(out, orb.center, r * kCelestialRimRadius,
                         r * kCelestialRimRadius, 0.0f, kTwoPi,
                         C(color, mix * kCelestialRimAlpha),
                         kCelestialRimWidth * dpr, 24);
    // A narrow lit edge implies the sunward side.
    PushScreenEllipseArc(out, orb.center, r * 0.98f, r * 0.98f,
                         -kTwoPi * 0.30f, kTwoPi * 0.52f,
                         C(hot, mix * 0.20f), 0.9f * dpr, 20);
}

// Writes the current GL frame (read as RGB, bottom-up) to a 24-bit BMP.
void SaveBmp(const std::string& path, int width, int height,
             const std::vector<unsigned char>& rgb)
{
    const int rowSize = width * 3;
    const int padding = (4 - rowSize % 4) % 4;
    const int imageSize = (rowSize + padding) * height;

    unsigned char header[54] = {};
    header[0] = 'B';
    header[1] = 'M';

    const unsigned int fileSize =
        54u + static_cast<unsigned int>(imageSize);
    const unsigned int dataOffset = 54;
    const unsigned int infoSize = 40;
    const int w = width;
    const int h = height;
    const unsigned short planes = 1;
    const unsigned short bits = 24;
    const unsigned int rawSize = static_cast<unsigned int>(imageSize);

    std::memcpy(&header[2], &fileSize, 4);
    std::memcpy(&header[10], &dataOffset, 4);
    std::memcpy(&header[14], &infoSize, 4);
    std::memcpy(&header[18], &w, 4);
    std::memcpy(&header[22], &h, 4);
    std::memcpy(&header[26], &planes, 2);
    std::memcpy(&header[28], &bits, 2);
    std::memcpy(&header[34], &rawSize, 4);

    // Convert the whole image to BGR in one buffer. Writing three bytes at a
    // time meant one stream call per pixel (a 1440p frame needed 3.7M calls)
    // and capped frame-sequence capture at roughly 20 fps.
    std::vector<unsigned char> bgr(
        static_cast<std::size_t>(rowSize + padding)
        * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y)
    {
        const unsigned char* src =
            rgb.data() + static_cast<std::size_t>(y) * rowSize;
        unsigned char* dst =
            bgr.data()
            + static_cast<std::size_t>(y)
                * static_cast<std::size_t>(rowSize + padding);
        for (int x = 0; x < width; ++x)
        {
            dst[x * 3 + 0] = src[x * 3 + 2];
            dst[x * 3 + 1] = src[x * 3 + 1];
            dst[x * 3 + 2] = src[x * 3 + 0];
        }
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        LOG_WARN("Screenshot: cannot write " << path);
        return;
    }
    out.write(reinterpret_cast<const char*>(header), 54);
    out.write(reinterpret_cast<const char*>(bgr.data()),
              static_cast<std::streamsize>(bgr.size()));
}

} // namespace klina::hologram::detail
