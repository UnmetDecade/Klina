#pragma once

// Label placement for the fixed scenes.
//
// The old annotation pass drew a leader from the anchor to the text box. The
// leader was the thing that flailed when a scene moved: a floating tag with a
// line back to a badge reads as noise the moment either end moves. Leaders are
// gone in this module.
//
// A label now takes one stable slot beside its anchor (the caller chooses the
// direction once, from the scene layout). If that slot overlaps another label,
// a badge or a reserved rectangle, the label is hidden for this frame; it is
// shown again as soon as the overlap clears. Nothing is nudged across the
// frame, so text never crawls from frame to frame.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "frontend/hologram/Palette.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/hologram/detail/PrimitiveDraw.h"
#include "frontend/hologram/detail/TextAtlas.h"
#include "frontend/scene/SceneJson.h"

namespace klina::hologram::detail
{

inline float FixedAnnotationFont(float tier, float dpr)
{
    const float clamped = std::clamp(tier, 0.0f, 1.0f);
    if (clamped < 0.34f)
    {
        return 18.0f * dpr;
    }
    if (clamped < 0.72f)
    {
        return 22.0f * dpr;
    }
    return 28.0f * dpr;
}

// Approximate advance width from codepoint classes, so placement works even
// when the dot-matrix fallback is the active font.
inline float FixedAnnotationWidth(const std::string& text, float font)
{
    const scene::json::Utf8Decoded decoded = scene::json::DecodeUtf8(text);
    float width = 0.0f;
    for (unsigned int codepoint : decoded.codepoints)
    {
        if (codepoint == ' ')
        {
            width += 0.32f * font;
        }
        else if (codepoint < 0x80)
        {
            if (codepoint == 'm' || codepoint == 'w' || codepoint == 'M'
                || codepoint == 'W')
            {
                width += 0.95f * font;
            }
            else if (std::strchr("iljtfrI.,:;'!|", static_cast<int>(codepoint))
                     != nullptr)
            {
                width += 0.38f * font;
            }
            else if (codepoint >= 'A' && codepoint <= 'Z')
            {
                width += 0.72f * font;
            }
            else
            {
                width += 0.62f * font;
            }
        }
        else
        {
            width += 1.02f * font;
        }
    }
    return std::max(width, 1.0f);
}

struct FixedLabelBox
{
    float left = 0.0f;
    float top = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float font = 22.0f;

    float right() const { return left + width; }
    float bottom() const { return top + height; }
    glm::vec2 center() const
    {
        return {left + width * 0.5f, top + height * 0.5f};
    }
};

// Where a label sits relative to its anchor. The caller picks the direction
// from the scene layout so it stays constant for the whole scene.
enum class FixedLabelSide
{
    Above,
    Below,
    Right,
    Left,
};

class FixedLabelPlacer
{
public:
    FixedLabelPlacer(int width, int height, float dpr)
        : m_Width(static_cast<float>(width))
        , m_Height(static_cast<float>(height))
        , m_Dpr(dpr)
        , m_Margin(16.0f * dpr)
        , m_Gap(10.0f * dpr)
        , m_Reserve(2.0f * dpr)
    {
    }

    void Reserve(float x0, float y0, float x1, float y1)
    {
        m_Occupied.push_back({x0, y0, x1, y1});
    }

    void ReserveCircle(const glm::vec2& center, float radius)
    {
        Reserve(center.x - radius, center.y - radius,
                center.x + radius, center.y + radius);
    }

    // Returns false when the label must be hidden this frame.
    bool Place(const std::string& text,
               const glm::vec2& anchor,
               FixedLabelSide side,
               float tier,
               FixedLabelBox& out)
    {
        if (text.empty())
        {
            return false;
        }
        FixedLabelBox box;
        box.font = FixedAnnotationFont(tier, m_Dpr);
        const float maxWidth = 260.0f * m_Dpr;
        const float padding = 4.0f * m_Dpr;
        const float natural = FixedAnnotationWidth(text, box.font) + padding;
        if (natural > maxWidth)
        {
            box.font = std::max(
                11.0f * m_Dpr,
                box.font * ((maxWidth - padding) / (natural - padding)));
        }
        box.width =
            std::min(FixedAnnotationWidth(text, box.font) + padding, maxWidth);
        box.height = box.font * 1.32f;

        switch (side)
        {
        case FixedLabelSide::Above:
            box.left = anchor.x - box.width * 0.5f;
            box.top = anchor.y - box.height - m_Gap;
            break;
        case FixedLabelSide::Below:
            box.left = anchor.x - box.width * 0.5f;
            box.top = anchor.y + m_Gap;
            break;
        case FixedLabelSide::Right:
            box.left = anchor.x + m_Gap;
            box.top = anchor.y - box.height * 0.5f;
            break;
        case FixedLabelSide::Left:
            box.left = anchor.x - box.width - m_Gap;
            box.top = anchor.y - box.height * 0.5f;
            break;
        }
        box.left = std::clamp(box.left, m_Margin,
                              m_Width - m_Margin - box.width);
        box.top = std::clamp(box.top, m_Margin,
                             m_Height - m_Margin - box.height);

        if (Overlaps(box))
        {
            // Hide, do not move: a label that keeps its slot either shows or
            // it does not, so text never crawls between positions.
            return false;
        }
        m_Occupied.push_back(
            {box.left - m_Reserve, box.top - m_Reserve,
             box.right() + m_Reserve, box.bottom() + m_Reserve});
        out = box;
        return true;
    }

private:
    bool Overlaps(const FixedLabelBox& test) const
    {
        for (const Box& box : m_Occupied)
        {
            const float x0 = std::max(box.x0, test.left - m_Reserve);
            const float x1 = std::min(box.x1, test.right() + m_Reserve);
            const float y0 = std::max(box.y0, test.top - m_Reserve);
            const float y1 = std::min(box.y1, test.bottom() + m_Reserve);
            if (x1 > x0 && y1 > y0)
            {
                return true;
            }
        }
        return false;
    }

    struct Box
    {
        float x0 = 0.0f;
        float y0 = 0.0f;
        float x1 = 0.0f;
        float y1 = 0.0f;
    };

    float m_Width = 0.0f;
    float m_Height = 0.0f;
    float m_Dpr = 1.0f;
    float m_Margin = 16.0f;
    float m_Gap = 10.0f;
    float m_Reserve = 2.0f;
    std::vector<Box> m_Occupied;
};

inline void SeedFixedLabelPlacer(FixedLabelPlacer& placer,
                                 const FrameGeometry& out)
{
    for (const LabelObstacle& obstacle : out.labelObstacles)
    {
        placer.Reserve(obstacle.x0, obstacle.y0, obstacle.x1, obstacle.y1);
    }
    for (const LabelObstacle& box : out.labelBoxes)
    {
        placer.Reserve(box.x0, box.y0, box.x1, box.y1);
    }
}

// Draws one label in its slot: glow backing, thin baseline and text. No
// leader, no anchor dot. Returns false when the label was hidden.
inline bool PushFixedLabel(FrameGeometry& out,
                           const TextAtlas& atlas,
                           FixedLabelPlacer& placer,
                           const std::string& text,
                           const glm::vec2& anchor,
                           FixedLabelSide side,
                           float tier,
                           float mix,
                           const Palette& palette,
                           const glm::vec3& accent)
{
    if (text.empty() || mix <= 0.001f)
    {
        return false;
    }
    FixedLabelBox box;
    if (!placer.Place(text, anchor, side, tier, box))
    {
        return false;
    }

    PushGlowEllipse(out.glows, box.center(), box.width * 0.58f,
                    box.height * 0.78f, C(accent, mix * 0.055f));
    PushLine(out.lines, {box.left, box.bottom()},
             {box.right(), box.bottom()}, C(accent, mix * 0.30f), 1.0f);

    TextRun run;
    run.utf8 = text;
    run.anchor = {box.left, box.top};
    run.align = scene::TextAlign::Left;
    run.pixelSize = box.font;
    run.maxWidth = box.width;
    run.maxLines = 1;
    run.color = C(glm::mix(palette.sparkleCore, palette.particleWarm, 0.20f),
                  mix * 0.90f);
    PushText(out, atlas, run);

    const float margin = 4.0f * (box.font / 22.0f);
    out.labelBoxes.push_back({box.left - margin, box.top - margin,
                              box.right() + margin, box.bottom() + margin});
    out.labelTexts.push_back(text);
    return true;
}

} // namespace klina::hologram::detail
