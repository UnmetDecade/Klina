#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>

#include "frontend/hologram/detail/HologramInternal.h"

namespace klina::hologram::detail
{

namespace
{


struct IconCanvas
{
    FrameGeometry& out;
    glm::vec2 center{0.0f};
    float radius = 1.0f;
    glm::vec4 color{1.0f};
    float width = 1.0f;

    glm::vec2 P(float x, float y) const
    {
        return center + glm::vec2(x, y) * radius;
    }

    void Line(float x1, float y1, float x2, float y2,
              float scale = 1.0f) const
    {
        PushLine(out.lines, P(x1, y1), P(x2, y2), color, width * scale);
    }

    void Poly(std::initializer_list<glm::vec2> points, bool closed) const
    {
        const glm::vec2* first = points.begin();

        const std::size_t count = points.size();
        for (std::size_t i = 1; i < count; ++i)
        {
            PushLine(out.lines, center + first[i - 1] * radius,
                     center + first[i] * radius, color, width);
        }
        if (closed && count > 2)
        {
            PushLine(out.lines, center + first[count - 1] * radius,
                     center + first[0] * radius, color, width);
        }
    }

    void Circle(float x, float y, float rad, int segments = 64) const
    {
        PushScreenEllipseArc(out, P(x, y), rad * radius, rad * radius,
                             0.0f, kTau, color, width, segments);
    }

    void Arc(float x, float y, float rad, float start, float span,
             int segments = 48) const
    {
        PushScreenEllipseArc(out, P(x, y), rad * radius, rad * radius,
                             start, span, color, width, segments);
    }

    void Dot(float x, float y, float rad) const
    {
        PushSprite(out.sprites, P(x, y), color, std::max(rad * radius, 1.0f));
    }
};

bool DrawGlyph(const std::string& name, const IconCanvas& canvas)
{
    if (name == "home")
    {
        canvas.Poly({{-0.62f, -0.02f}, {0.0f, -0.56f}, {0.62f, -0.02f}},
                    false);
        canvas.Poly({{-0.42f, -0.02f}, {-0.42f, 0.54f}, {0.42f, 0.54f},
                     {0.42f, -0.02f}}, false);
        canvas.Line(0.0f, 0.54f, 0.0f, 0.14f);
        return true;
    }
    if (name == "search")
    {
        canvas.Circle(-0.10f, -0.10f, 0.36f);
        canvas.Line(0.16f, 0.16f, 0.56f, 0.56f, 1.15f);
        return true;
    }
    if (name == "settings")
    {
        canvas.Circle(0.0f, 0.0f, 0.34f);
        canvas.Circle(0.0f, 0.0f, 0.12f, 32);
        for (int i = 0; i < 8; ++i)
        {
            const float angle = kTau * static_cast<float>(i) / 8.0f;
            canvas.Line(std::cos(angle) * 0.42f, std::sin(angle) * 0.42f,
                        std::cos(angle) * 0.58f, std::sin(angle) * 0.58f,
                        1.15f);
        }
        return true;
    }
    if (name == "wifi")
    {
        canvas.Arc(0.0f, 0.42f, 0.20f, 3.75f, 1.93f);
        canvas.Arc(0.0f, 0.42f, 0.38f, 3.75f, 1.93f);
        canvas.Arc(0.0f, 0.42f, 0.56f, 3.75f, 1.93f);
        canvas.Dot(0.0f, 0.52f, 0.055f);
        return true;
    }
    if (name == "battery")
    {
        canvas.Poly({{-0.62f, -0.28f}, {-0.62f, 0.28f}, {0.38f, 0.28f},
                     {0.38f, -0.28f}}, true);
        canvas.Poly({{0.38f, -0.13f}, {0.56f, -0.13f}, {0.56f, 0.13f},
                     {0.38f, 0.13f}}, false);
        canvas.Line(-0.48f, 0.13f, -0.12f, 0.13f, 1.3f);
        canvas.Line(-0.12f, 0.13f, -0.12f, -0.13f, 1.3f);
        canvas.Line(-0.12f, -0.13f, -0.48f, -0.13f, 1.3f);
        canvas.Line(-0.48f, -0.13f, -0.48f, 0.13f, 1.3f);
        return true;
    }
    if (name == "sun")
    {
        canvas.Circle(0.0f, 0.0f, 0.27f);
        for (int i = 0; i < 8; ++i)
        {
            const float angle = kTau * static_cast<float>(i) / 8.0f
                              + kTau / 16.0f;
            canvas.Line(std::cos(angle) * 0.40f, std::sin(angle) * 0.40f,
                        std::cos(angle) * 0.62f, std::sin(angle) * 0.62f);
        }
        return true;
    }
    if (name == "cloud")
    {
        canvas.Circle(-0.24f, 0.10f, 0.22f, 40);
        canvas.Circle(0.02f, -0.02f, 0.30f, 48);
        canvas.Circle(0.30f, 0.12f, 0.20f, 40);
        canvas.Line(-0.46f, 0.32f, 0.50f, 0.32f);
        return true;
    }
    if (name == "warning")
    {
        canvas.Poly({{0.0f, -0.58f}, {0.60f, 0.52f}, {-0.60f, 0.52f}}, true);
        canvas.Line(0.0f, -0.18f, 0.0f, 0.18f, 1.2f);
        canvas.Dot(0.0f, 0.37f, 0.055f);
        return true;
    }
    if (name == "check")
    {
        canvas.Poly({{-0.54f, 0.03f}, {-0.12f, 0.42f}, {0.56f, -0.42f}},
                    false);
        return true;
    }
    if (name == "close")
    {
        canvas.Line(-0.46f, -0.46f, 0.46f, 0.46f, 1.1f);
        canvas.Line(-0.46f, 0.46f, 0.46f, -0.46f, 1.1f);
        return true;
    }
    if (name == "play")
    {
        canvas.Poly({{-0.36f, -0.52f}, {0.56f, 0.0f}, {-0.36f, 0.52f}}, true);
        return true;
    }
    if (name == "pause")
    {
        canvas.Line(-0.22f, -0.50f, -0.22f, 0.50f, 3.2f);
        canvas.Line(0.22f, -0.50f, 0.22f, 0.50f, 3.2f);
        return true;
    }
    if (name == "mic")
    {
        canvas.Line(-0.20f, -0.34f, -0.20f, 0.04f);
        canvas.Line(0.20f, -0.34f, 0.20f, 0.04f);
        canvas.Arc(0.0f, -0.34f, 0.20f, 3.14159265f, 3.14159265f, 32);
        canvas.Arc(0.0f, 0.04f, 0.20f, 0.0f, 3.14159265f, 32);
        canvas.Arc(0.0f, 0.12f, 0.40f, 0.0f, 3.14159265f, 48);
        canvas.Line(0.0f, 0.54f, 0.0f, 0.68f);
        canvas.Line(-0.18f, 0.68f, 0.18f, 0.68f);
        return true;
    }
    if (name == "clock")
    {
        canvas.Circle(0.0f, 0.0f, 0.55f);
        canvas.Line(0.0f, 0.0f, 0.0f, -0.32f, 1.1f);
        canvas.Line(0.0f, 0.0f, 0.24f, 0.10f, 1.1f);
        return true;
    }
    if (name == "folder")
    {
        canvas.Poly({{-0.56f, -0.36f}, {0.56f, -0.36f}, {0.56f, 0.38f},
                     {-0.56f, 0.38f}}, true);
        canvas.Poly({{-0.56f, -0.36f}, {-0.56f, -0.52f}, {-0.16f, -0.52f},
                     {-0.04f, -0.36f}}, false);
        return true;
    }
    if (name == "star")
    {
        glm::vec2 points[10];
        for (int i = 0; i < 10; ++i)
        {
            const float rad = (i % 2 == 0) ? 0.62f : 0.27f;
            const float angle = -1.57079633f
                              + 3.14159265f * static_cast<float>(i) / 5.0f;
            points[i] = {std::cos(angle) * rad, std::sin(angle) * rad};
        }
        for (int i = 0; i < 10; ++i)
        {
            PushLine(canvas.out.lines,
                     canvas.center + points[i] * canvas.radius,
                     canvas.center + points[(i + 1) % 10] * canvas.radius,
                     canvas.color, canvas.width);
        }
        return true;
    }
    return false;
}

void PushUnknownIcon(FrameGeometry& out,
                     const glm::vec2& center,
                     float size,
                     const glm::vec4& color)
{
    const float half = size * 0.30f;
    const glm::vec2 corners[4] = {
        center + glm::vec2(-half, -half),
        center + glm::vec2(half, -half),
        center + glm::vec2(half, half),
        center + glm::vec2(-half, half),
    };
    const float width = std::max(1.2f, size * 0.028f);
    for (int i = 0; i < 4; ++i)
    {
        PushLine(out.lines, corners[i], corners[(i + 1) % 4], color, width);
    }
    PushLine(out.lines, corners[0], corners[2], color, width);
    PushLine(out.lines, corners[1], corners[3], color, width);
    PushSprite(out.sprites, center, color, std::max(2.0f, size * 0.05f));
}

} // namespace

void PushGlyphAt(FrameGeometry& out,
                 const std::string& name,
                 const glm::vec2& center,
                 float radius,
                 const glm::vec4& color,
                 float width)
{
    IconCanvas canvas{out, center, radius, color, width};
    if (!DrawGlyph(name, canvas))
    {
        PushUnknownIcon(out, center, radius * 2.6f, color);
    }
}
} // namespace klina::hologram::detail
