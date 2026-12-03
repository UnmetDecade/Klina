#pragma once

// Shared screen-space language for the chart, gauge, timeline and node-graph
// primitives. They all sit in the same corner-bracket panel the
// readout already uses, so an answer built from several primitives still reads
// as one instrument instead of a collage.
//
// Everything here is presentation only: it lays out and draws the data it was
// given and never derives new data.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include <glm/glm.hpp>

#include "frontend/hologram/Palette.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/hologram/detail/NumberFormat.h"
#include "frontend/hologram/detail/TextAtlas.h"
#include "frontend/scene/SceneJson.h"
#include "frontend/scene/SceneText.h"

namespace klina::hologram::detail
{

struct LayerRegion
{
    float left = 0.0f;
    float top = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    float right() const { return left + width; }
    float bottom() const { return top + height; }
    glm::vec2 center() const
    {
        return {left + width * 0.5f, top + height * 0.5f};
    }
};

struct PanelLayout
{
    LayerRegion rect;
    LayerRegion content;
};

// Draws the shared panel frame and its title, and returns the content box the
// primitive may use. `title` may be empty.
inline PanelLayout PushLayerPanel(FrameGeometry& out,
                                 const LayerRegion& rect,
                                 const std::string& title,
                                 float mix,
                                 float time,
                                 float dpr,
                                 const Palette& palette,
                                 const glm::vec3& accent,
                                 const TextAtlas& atlas)
{
    const float bracket = 22.0f * dpr;
    const float borderWidth = 1.4f * dpr;
    const float borderAlpha = mix * 0.78f;
    const auto corner = [&](const glm::vec2& point, float sx, float sy)
    {
        PushLine(out.lines, point, {point.x + sx * bracket, point.y},
                 C(accent, borderAlpha), borderWidth);
        PushLine(out.lines, point, {point.x, point.y + sy * bracket},
                 C(accent, borderAlpha), borderWidth);
    };
    corner({rect.left, rect.top}, 1.0f, 1.0f);
    corner({rect.right(), rect.top}, -1.0f, 1.0f);
    corner({rect.left, rect.bottom()}, 1.0f, -1.0f);
    corner({rect.right(), rect.bottom()}, -1.0f, -1.0f);

    PushLine(out.lines, {rect.left, rect.top}, {rect.right(), rect.top},
             C(accent, mix * 0.18f), 0.9f * dpr);
    PushLine(out.lines, {rect.left, rect.bottom()},
             {rect.right(), rect.bottom()},
             C(accent, mix * 0.18f), 0.9f * dpr);
    PushLine(out.lines, {rect.left, rect.top}, {rect.left, rect.bottom()},
             C(accent, mix * 0.42f), 2.0f * dpr);
    PushGlowEllipse(out.glows, rect.center(), rect.width * 0.52f,
                    rect.height * 0.52f, C(accent, mix * 0.025f));

    const float scan = rect.top
        + std::fmod(time * 0.32f + 0.15f, 1.0f) * rect.height;
    PushLine(out.lines, {rect.left + 6.0f * dpr, scan},
             {rect.right() - 6.0f * dpr, scan},
             C(palette.sparkleCore, mix * 0.20f), 1.0f * dpr);

    const float pad = 20.0f * dpr;
    float titleHeight = 0.0f;
    if (!title.empty())
    {
        TextRun run;
        run.utf8 = title;
        run.anchor = {rect.left + pad, rect.top + pad};
        run.align = scene::TextAlign::Left;
        run.pixelSize = 26.0f * dpr;
        run.maxWidth = rect.width - pad * 2.0f;
        run.maxLines = 1;
        run.color = C(palette.sparkleCore, mix * 0.92f);
        PushText(out, atlas, run);
        titleHeight = 26.0f * dpr * 1.4f + 8.0f * dpr;

        const float lineY = rect.top + pad + titleHeight - 6.0f * dpr;
        PushLine(out.lines, {rect.left + pad, lineY},
                 {rect.right() - pad, lineY},
                 C(accent, mix * 0.30f), 1.0f * dpr);
    }

    PanelLayout layout;
    layout.rect = rect;
    layout.content.left = rect.left + pad;
    layout.content.top = rect.top + pad + titleHeight;
    layout.content.width = rect.width - pad * 2.0f;
    layout.content.height = rect.height - pad * 2.0f - titleHeight;
    return layout;
}

inline void PushPanelText(FrameGeometry& out,
                          const TextAtlas& atlas,
                          const std::string& text,
                          const glm::vec2& anchor,
                          float pixelSize,
                          float maxWidth,
                          int maxLines,
                          scene::TextAlign align,
                          const glm::vec4& color)
{
    if (text.empty())
    {
        return;
    }
    TextRun run;
    run.utf8 = text;
    run.anchor = anchor;
    run.align = align;
    run.pixelSize = pixelSize;
    run.maxWidth = maxWidth;
    run.maxLines = maxLines;
    run.color = color;
    PushText(out, atlas, run);
}

// Hard cap on HUD labels: at most `maxCodepoints` characters. When the cap
// actually cuts the text, the result ends in an ellipsis, so a shortened label
// never passes for the full value (the old behaviour printed "18:0" for
// "18:00"). Width is still the final bound: TextAtlas wraps/ellipsises to the
// run's maxWidth, so callers should size the cap to the layout, not to the
// first draft of the string.
inline std::string HudLabel(const std::string& text,
                            std::size_t maxCodepoints = 6u)
{
    if (text.empty())
    {
        return {};
    }
    const scene::json::Utf8Decoded decoded = scene::json::DecodeUtf8(text);
    const std::size_t limit = std::max<std::size_t>(1u, maxCodepoints);
    if (decoded.codepoints.size() <= limit)
    {
        return text;
    }
    std::string out;
    std::size_t count = 0;
    // One codepoint is spent on the ellipsis, so the visible prefix shrinks.
    for (unsigned int codepoint : decoded.codepoints)
    {
        if (count + 1 >= limit)
        {
            break;
        }
        scene::json::AppendUtf8(out, codepoint);
        ++count;
    }
    scene::json::AppendUtf8(out, 0x2026u); // horizontal ellipsis
    return out;
}

} // namespace klina::hologram::detail
