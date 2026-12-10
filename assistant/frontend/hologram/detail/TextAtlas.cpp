#include "frontend/hologram/detail/TextAtlas.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

#include "engine/Renderer/Texture.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/scene/SceneJson.h"
#include "klina/common/Log.h"

namespace klina::hologram::detail
{

namespace json = klina::scene::json;

namespace
{

constexpr std::size_t kMaxMetricsBytes = 4u * 1024u * 1024u;
constexpr std::size_t kMaxGlyphs = 8192u;
constexpr std::size_t kMaxTextQuads = 2048u;
constexpr char kFontsDir[] = "/fonts/";

// Baked packs shipped under assistant/assets/fonts/. Adding a pack means
// baking its atlas and adding its name here (one line).
constexpr std::string_view kKnownFontPacks[] = {
    "noto-sans-cjk-sc",
    "wqy-micro-hei",
    "ark-pixel",
};

bool ParseCodepointKey(const std::string& key, std::uint32_t& codepoint)
{
    const char* text = key.c_str();
    if (key.size() > 2 && text[0] == '0'
        && (text[1] == 'x' || text[1] == 'X'))
    {
        text += 2;
    }
    else if (key.size() > 2 && (text[0] == 'U' || text[0] == 'u')
             && text[1] == '+')
    {
        text += 2;
    }
    if (*text == '\0')
    {
        return false;
    }

    char* end = nullptr;
    errno = 0;
    const unsigned long parsed = std::strtoul(text, &end, 16);
    if (end == text || *end != '\0' || errno == ERANGE
        || parsed > 0x10FFFFul)
    {
        return false;
    }
    codepoint = static_cast<std::uint32_t>(parsed);
    return true;
}

bool ReadGlyphNumber(const json::Value& object,
                     const char* key,
                     float& out)
{
    double number = 0.0;
    if (!json::ReadNumber(object, key, number))
    {
        return false;
    }
    out = static_cast<float>(number);
    return std::isfinite(out);
}

bool ParseGlyph(const json::Value& object, GlyphMetrics& out)
{
    if (object.type != json::Value::Type::Object)
    {
        return false;
    }
    if (!ReadGlyphNumber(object, "u0", out.u0)
        || !ReadGlyphNumber(object, "v0", out.v0)
        || !ReadGlyphNumber(object, "u1", out.u1)
        || !ReadGlyphNumber(object, "v1", out.v1)
        || !ReadGlyphNumber(object, "advance", out.advance)
        || !ReadGlyphNumber(object, "w", out.w)
        || !ReadGlyphNumber(object, "h", out.h))
    {
        return false;
    }
    // bearing_x/bearing_y are advisory; the tool bakes the ink into a cell, so
    // they are allowed to be absent.
    ReadGlyphNumber(object, "bearing_x", out.bearingX);
    ReadGlyphNumber(object, "bearing_y", out.bearingY);

    const bool uvValid = out.u0 >= 0.0f && out.v0 >= 0.0f && out.u1 <= 1.0f
                      && out.v1 <= 1.0f && out.u1 >= out.u0
                      && out.v1 >= out.v0;
    const bool sizeValid = out.advance >= 0.0f && out.advance <= 512.0f
                        && out.w > 0.0f && out.w <= 512.0f
                        && out.h > 0.0f && out.h <= 512.0f;
    return uvValid && sizeValid;
}

float MissingAdvance(const TextAtlasMetrics& metrics, float scale)
{
    const auto replacement = metrics.glyphs.find(0xFFFDu);
    if (replacement != metrics.glyphs.end()
        && replacement->second.advance > 0.0f)
    {
        return replacement->second.advance * scale;
    }
    const int size = metrics.size > 0 ? metrics.size : 24;
    return static_cast<float>(size) * scale;
}

float EllipsisAdvance(const TextAtlasMetrics& metrics, float scale)
{
    const auto ellipsis = metrics.glyphs.find(0x2026u);
    if (ellipsis != metrics.glyphs.end() && ellipsis->second.advance > 0.0f)
    {
        return ellipsis->second.advance * scale;
    }
    return MissingAdvance(metrics, scale);
}

void LogMissingOnce(std::uint32_t codepoint)
{
    static std::set<std::uint32_t> warned;
    if (warned.insert(codepoint).second)
    {
        std::ostringstream label;
        label << "U+" << std::uppercase << std::hex << codepoint;
        LOG_WARN("TextAtlas: missing glyph " << label.str()
                 << ", drawing a replacement box");
    }
}

} // namespace

bool IsKnownFontPack(std::string_view pack)
{
    for (const std::string_view known : kKnownFontPacks)
    {
        if (pack == known)
        {
            return true;
        }
    }
    return false;
}

std::string NormalizeFontPack(std::string_view pack)
{
    return IsKnownFontPack(pack) ? std::string(pack)
                                 : std::string(kDefaultFontPack);
}

bool LoadTextAtlasMetricsForPack(const std::string& contentRoot,
                                 std::string_view fontPack,
                                 TextAtlasMetrics& out,
                                 std::string& error)
{
    const std::string pack = NormalizeFontPack(fontPack);
    return LoadTextAtlasMetricsFile(
        contentRoot + kFontsDir + pack + "/metrics.json", out, error);
}

bool ParseTextAtlasMetricsJson(const std::string& text,
                               TextAtlasMetrics& out,
                               std::string& error)
{
    error.clear();
    if (text.size() > kMaxMetricsBytes)
    {
        error = "font metrics file is too large";
        return false;
    }

    json::ParseLimits limits;
    limits.maxBytes = kMaxMetricsBytes;
    limits.maxDepth = 16;
    limits.maxArrayElements = 64;
    limits.maxObjectMembers = kMaxGlyphs + 16;

    json::Value root;
    if (!json::Parse(text, limits, root, error))
    {
        return false;
    }
    if (root.type != json::Value::Type::Object)
    {
        error = "font metrics must be a JSON object";
        return false;
    }

    TextAtlasMetrics metrics;
    json::ReadString(root, "pack", metrics.pack);
    json::ReadString(root, "font", metrics.font);
    json::ReadString(root, "license", metrics.license);
    if (!json::ReadString(root, "atlas", metrics.atlasFile)
        || metrics.atlasFile.empty() || metrics.atlasFile.size() > 128)
    {
        error = "font metrics must name an atlas file";
        return false;
    }

    double number = 0.0;
    if (!json::ReadNumber(root, "size", number) || number <= 0.0
        || number > 512.0)
    {
        error = "font metrics has an invalid size";
        return false;
    }
    metrics.size = static_cast<int>(std::lround(number));
    if (!json::ReadNumber(root, "line_height", number) || number <= 0.0
        || number > 1024.0)
    {
        error = "font metrics has an invalid line height";
        return false;
    }
    metrics.lineHeight = static_cast<int>(std::lround(number));
    if (json::ReadNumber(root, "ascent", number) && number >= 0.0
        && number <= 1024.0)
    {
        metrics.ascent = static_cast<int>(std::lround(number));
    }

    const json::Value* glyphs = json::Find(root, "glyphs");
    if (glyphs == nullptr || glyphs->type != json::Value::Type::Object
        || glyphs->members.empty())
    {
        error = "font metrics has no glyphs";
        return false;
    }
    if (glyphs->members.size() > kMaxGlyphs)
    {
        error = "font metrics has too many glyphs";
        return false;
    }

    for (const auto& member : glyphs->members)
    {
        std::uint32_t codepoint = 0;
        if (!ParseCodepointKey(member.first, codepoint))
        {
            continue;
        }
        GlyphMetrics glyph;
        if (!ParseGlyph(member.second, glyph))
        {
            continue;
        }
        metrics.glyphs.emplace(codepoint, glyph);
    }

    if (metrics.glyphs.empty())
    {
        error = "font metrics has no valid glyphs";
        return false;
    }

    metrics.loaded = true;
    out = std::move(metrics);
    return true;
}

bool LoadTextAtlasMetricsFile(const std::string& path,
                              TextAtlasMetrics& out,
                              std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = "cannot open " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (!in.good() && !in.eof())
    {
        error = "cannot read " + path;
        return false;
    }
    std::string parseError;
    if (!ParseTextAtlasMetricsJson(buffer.str(), out, parseError))
    {
        error = path + ": " + parseError;
        return false;
    }
    return true;
}

TextAtlas::TextAtlas() = default;

TextAtlas::~TextAtlas() = default;

bool TextAtlas::Load(const std::string& contentRoot, std::string_view fontPack)
{
    m_Valid = false;
    m_Texture.reset();
    m_FontPack.clear();

    std::string selected = NormalizeFontPack(fontPack);
    if (!fontPack.empty() && fontPack != selected)
    {
        LOG_WARN("TextAtlas: unknown font pack '" << std::string(fontPack)
                 << "'; using " << selected);
    }

    if (!LoadPack(contentRoot, selected))
    {
        if (selected == kDefaultFontPack)
        {
            return false;
        }
        // A known but missing/corrupt pack must not take text down with it.
        LOG_WARN("TextAtlas: font pack " << selected
                 << " failed; falling back to " << kDefaultFontPack);
        selected = kDefaultFontPack;
        if (!LoadPack(contentRoot, selected))
        {
            return false;
        }
    }

    m_FontPack = selected;
    return true;
}

bool TextAtlas::LoadPack(const std::string& contentRoot,
                         const std::string& pack)
{
    const std::string directory = contentRoot + kFontsDir + pack;
    std::string error;
    TextAtlasMetrics metrics;
    if (!LoadTextAtlasMetricsFile(directory + "/metrics.json", metrics,
                                  error))
    {
        LOG_WARN("TextAtlas: " << error << "; falling back to dot text");
        return false;
    }

    const std::string atlasPath = directory + "/" + metrics.atlasFile;
    std::ifstream probe(atlasPath, std::ios::binary);
    if (!probe)
    {
        LOG_WARN("TextAtlas: cannot open " << atlasPath
                 << "; falling back to dot text");
        return false;
    }
    probe.close();

    std::unique_ptr<Texture> texture;
    try
    {
        texture = std::make_unique<Texture>(atlasPath);
    }
    catch (const std::exception& exception)
    {
        LOG_WARN("TextAtlas: " << exception.what()
                 << "; falling back to dot text");
        return false;
    }

    m_Metrics = std::move(metrics);
    m_Texture = std::move(texture);
    m_Valid = true;
    LOG_INFO("TextAtlas: loaded " << pack << " (" << m_Metrics.font << ", "
             << m_Metrics.glyphs.size() << " glyphs, "
             << m_Metrics.size << " px)");
    return true;
}

const GlyphMetrics* TextAtlas::FindGlyph(std::uint32_t codepoint) const
{
    const auto found = m_Metrics.glyphs.find(codepoint);
    return found != m_Metrics.glyphs.end() ? &found->second : nullptr;
}

namespace
{

// The baked Noto SC subset has no Unicode sub/superscript digits (the 16
// missing code points in its manifest), yet physics and chemistry answers
// label with them constantly: F₁, L₂, x², CO₂, m³. The renderer used to draw
// a tofu box for every one of those. Fall back to the plain ASCII digit or
// sign, which the same font does have, so the label stays readable.
std::uint32_t FallbackCodepoint(std::uint32_t codepoint)
{
    if (codepoint >= 0x2080u && codepoint <= 0x2089u)
    {
        return '0' + (codepoint - 0x2080u); // ₀..₉
    }
    if (codepoint >= 0x2074u && codepoint <= 0x2079u)
    {
        return '4' + (codepoint - 0x2074u); // ⁴..⁹
    }
    switch (codepoint)
    {
    case 0x2070u: return '0'; // ⁰
    case 0x00B9u: return '1'; // ¹
    case 0x00B2u: return '2'; // ²
    case 0x00B3u: return '3'; // ³
    case 0x207Au: return '+'; // ⁺
    case 0x207Bu: return '-'; // ⁻
    case 0x208Au: return '+'; // ₊
    case 0x208Bu: return '-'; // ₋
    default: return codepoint;
    }
}

} // namespace

TextLayout LayoutText(const TextAtlasMetrics& metrics, const TextRun& run)
{
    TextLayout layout;

    const float scale =
        run.pixelSize / static_cast<float>(std::max(1, metrics.size));
    const float lineHeight = metrics.lineHeight > 0
        ? static_cast<float>(metrics.lineHeight) * scale
        : run.pixelSize * 1.25f;
    const int maxLines = std::max(1, run.maxLines);

    const json::Utf8Decoded decoded = json::DecodeUtf8(run.utf8);
    if (decoded.codepoints.empty())
    {
        return layout;
    }

    TextLayoutLine current;
    float currentWidth = 0.0f;

    const auto finishLine = [&]()
    {
        current.width = currentWidth;
        layout.lines.push_back(std::move(current));
        current = TextLayoutLine{};
        currentWidth = 0.0f;
    };

    for (std::uint32_t codepoint : decoded.codepoints)
    {
        if (codepoint == '\n')
        {
            finishLine();
            continue;
        }
        if (codepoint == '\r')
        {
            continue;
        }

        std::uint32_t drawn = codepoint;
        const GlyphMetrics* glyph = nullptr;
        auto found = metrics.glyphs.find(codepoint);
        if (found == metrics.glyphs.end())
        {
            const std::uint32_t fallback = FallbackCodepoint(codepoint);
            if (fallback != codepoint)
            {
                found = metrics.glyphs.find(fallback);
                if (found != metrics.glyphs.end())
                {
                    drawn = fallback;
                }
            }
        }
        if (found != metrics.glyphs.end())
        {
            glyph = &found->second;
        }

        const bool missing = glyph == nullptr;
        float advance = 0.0f;
        if (glyph != nullptr)
        {
            advance = glyph->advance * scale;
        }
        else
        {
            advance = MissingAdvance(metrics, scale);
            ++layout.missingGlyphs;
        }

        if (run.maxWidth > 0.0f && !current.glyphs.empty()
            && currentWidth + advance > run.maxWidth)
        {
            finishLine();
        }

        TextGlyph placed;
        placed.codepoint = drawn;
        placed.x = currentWidth;
        placed.advance = advance;
        placed.missing = missing;
        current.glyphs.push_back(placed);
        currentWidth += advance;
    }

    if (!current.glyphs.empty() || layout.lines.empty())
    {
        finishLine();
    }

    if (static_cast<int>(layout.lines.size()) > maxLines)
    {
        layout.lines.resize(static_cast<std::size_t>(maxLines));
        layout.truncated = true;

        TextLayoutLine& last = layout.lines.back();
        float ellipsisAdvance = EllipsisAdvance(metrics, scale);
        if (run.maxWidth > 0.0f)
        {
            while (!last.glyphs.empty()
                   && last.width + ellipsisAdvance > run.maxWidth)
            {
                last.width -= last.glyphs.back().advance;
                last.glyphs.pop_back();
            }
        }

        const bool ellipsisMissing =
            metrics.glyphs.find(0x2026u) == metrics.glyphs.end();
        if (ellipsisMissing)
        {
            ++layout.missingGlyphs;
        }
        TextGlyph ellipsis;
        ellipsis.codepoint = 0x2026u;
        ellipsis.x = last.width;
        ellipsis.advance = ellipsisAdvance;
        ellipsis.missing = ellipsisMissing;
        last.glyphs.push_back(ellipsis);
        last.width += ellipsisAdvance;
    }

    float widest = 0.0f;
    for (TextLayoutLine& line : layout.lines)
    {
        switch (run.align)
        {
        case scene::TextAlign::Center:
            line.offsetX = run.maxWidth > 0.0f
                ? (run.maxWidth - line.width) * 0.5f
                : -line.width * 0.5f;
            break;
        case scene::TextAlign::Right:
            line.offsetX = run.maxWidth > 0.0f
                ? run.maxWidth - line.width
                : -line.width;
            break;
        case scene::TextAlign::Left:
            line.offsetX = 0.0f;
            break;
        }
        widest = std::max(widest, line.width);
    }

    layout.width = run.maxWidth > 0.0f ? run.maxWidth : widest;
    layout.height = lineHeight * static_cast<float>(layout.lines.size());
    return layout;
}

void PushText(FrameGeometry& out, const TextAtlas& atlas, const TextRun& run)
{
    // Record the string before layout: the QC evidence is what the frame was
    // asked to draw, including HUD panel text (titles, bar values, axis
    // names) that never becomes an attached label. Clipping is a separate
    // visual defect, not a reason to hide the text from the evidence.
    out.textLabels.push_back(run.utf8);
    if (!atlas.Valid())
    {
        PushTextFallback(out, run);
        return;
    }

    const TextAtlasMetrics& metrics = atlas.Metrics();
    const TextLayout layout = LayoutText(metrics, run);
    if (layout.lines.empty())
    {
        return;
    }

    const float scale =
        run.pixelSize / static_cast<float>(std::max(1, metrics.size));
    const float lineHeight = metrics.lineHeight > 0
        ? static_cast<float>(metrics.lineHeight) * scale
        : run.pixelSize * 1.25f;

    const auto emitGlyph = [&](const GlyphMetrics& glyph,
                               float glyphX,
                               float glyphLineTop)
    {
        if (out.texts.size() / 6u >= kMaxTextQuads)
        {
            return false;
        }
        const float w = glyph.w > 0.0f ? glyph.w * scale : run.pixelSize;
        const float h = glyph.h > 0.0f ? glyph.h * scale : lineHeight;
        // The engine Texture flips images vertically on load, so image-
        // space v (top-left origin) maps to 1 - v in the atlas texture.
        const glm::vec2 uvTopLeft(glyph.u0, 1.0f - glyph.v0);
        const glm::vec2 uvTopRight(glyph.u1, 1.0f - glyph.v0);
        const glm::vec2 uvBottomRight(glyph.u1, 1.0f - glyph.v1);
        const glm::vec2 uvBottomLeft(glyph.u0, 1.0f - glyph.v1);

        const glm::vec2 topLeft(glyphX, glyphLineTop);
        const glm::vec2 topRight(glyphX + w, glyphLineTop);
        const glm::vec2 bottomRight(glyphX + w, glyphLineTop + h);
        const glm::vec2 bottomLeft(glyphX, glyphLineTop + h);

        const auto vertex = [&](const glm::vec2& position,
                                const glm::vec2& uv)
        {
            out.texts.push_back({position, uv, run.color});
        };
        vertex(topLeft, uvTopLeft);
        vertex(topRight, uvTopRight);
        vertex(bottomRight, uvBottomRight);
        vertex(topLeft, uvTopLeft);
        vertex(bottomRight, uvBottomRight);
        vertex(bottomLeft, uvBottomLeft);
        return true;
    };

    for (std::size_t lineIndex = 0; lineIndex < layout.lines.size();
         ++lineIndex)
    {
        const TextLayoutLine& line = layout.lines[lineIndex];
        const float blockTop =
            run.bottomAnchor ? run.anchor.y - layout.height : run.anchor.y;
        const float lineTop =
            blockTop + static_cast<float>(lineIndex) * lineHeight;
        for (const TextGlyph& placed : line.glyphs)
        {
            const float x = run.anchor.x + line.offsetX + placed.x;

            // The bundled atlas has no U+2026. Layout truncation and the plan
            // both use it, so draw three periods instead of a tofu box.
            if (placed.codepoint == 0x2026u
                && atlas.FindGlyph(0x2026u) == nullptr)
            {
                const GlyphMetrics* dot = atlas.FindGlyph(0x002Eu);
                if (dot != nullptr)
                {
                    LogMissingOnce(placed.codepoint);
                    const float dotWidth =
                        dot->w > 0.0f ? dot->w * scale : dot->advance * scale;
                    const float step = placed.advance > 0.0f
                        ? placed.advance / 3.0f : dotWidth;
                    for (int i = 0; i < 3; ++i)
                    {
                        const float offset =
                            std::max(0.0f, (step - dotWidth) * 0.5f);
                        if (!emitGlyph(*dot,
                                       x + static_cast<float>(i) * step
                                           + offset,
                                       lineTop))
                        {
                            return;
                        }
                    }
                    continue;
                }
            }

            const GlyphMetrics* glyph = atlas.FindGlyph(placed.codepoint);
            if (glyph == nullptr)
            {
                glyph = atlas.FindGlyph(0xFFFDu);
            }
            if (glyph != nullptr && placed.missing)
            {
                LogMissingOnce(placed.codepoint);
            }

            if (glyph == nullptr)
            {
                // No atlas fallback glyph either: draw an explicit box so a
                // missing character is visible instead of a silent gap.
                LogMissingOnce(placed.codepoint);
                const float box = run.pixelSize * 0.78f;
                const glm::vec4 color(run.color.r, run.color.g, run.color.b,
                                      run.color.a * 0.70f);
                const float width = std::max(1.0f, run.pixelSize * 0.05f);
                const glm::vec2 topLeft(x, lineTop);
                const glm::vec2 topRight(x + box, lineTop);
                const glm::vec2 bottomRight(x + box, lineTop + box);
                const glm::vec2 bottomLeft(x, lineTop + box);
                PushLine(out.lines, topLeft, topRight, color, width);
                PushLine(out.lines, topRight, bottomRight, color, width);
                PushLine(out.lines, bottomRight, bottomLeft, color, width);
                PushLine(out.lines, bottomLeft, topLeft, color, width);
                continue;
            }

            if (!emitGlyph(*glyph, x, lineTop))
            {
                return;
            }
        }
    }
}

void PushTextFallback(FrameGeometry& out, const TextRun& run)
{
    const json::Utf8Decoded decoded = json::DecodeUtf8(run.utf8);
    if (decoded.codepoints.empty())
    {
        return;
    }

    const float dot = std::max(1.0f, run.pixelSize / 9.0f);
    const float asciiAdvance = 6.0f * dot;
    const float lineHeight = run.pixelSize * 1.4f;
    const int maxLines = std::max(1, run.maxLines);
    const auto isAscii = [](std::uint32_t codepoint)
    {
        return codepoint >= 0x20u && codepoint <= 0x7Eu;
    };
    const auto advanceOf = [&](std::uint32_t codepoint)
    {
        return isAscii(codepoint) ? asciiAdvance : run.pixelSize;
    };

    // Lay the fallback out first: alignment needs each finished line's width,
    // and max_lines truncation needs to know where the last line ends.
    std::vector<std::vector<std::uint32_t>> lines(1);
    std::vector<float> widths(1, 0.0f);
    for (std::uint32_t codepoint : decoded.codepoints)
    {
        if (codepoint == '\r')
        {
            continue;
        }
        if (codepoint == '\n')
        {
            lines.emplace_back();
            widths.push_back(0.0f);
            continue;
        }
        if (run.maxWidth > 0.0f && !lines.back().empty()
            && widths.back() + advanceOf(codepoint) > run.maxWidth)
        {
            lines.emplace_back();
            widths.push_back(0.0f);
        }
        lines.back().push_back(codepoint);
        widths.back() += advanceOf(codepoint);
    }
    if (lines.size() > 1 && lines.back().empty())
    {
        lines.pop_back();
        widths.pop_back();
    }

    if (static_cast<int>(lines.size()) > maxLines)
    {
        lines.resize(static_cast<std::size_t>(maxLines));
        widths.resize(static_cast<std::size_t>(maxLines));
        std::vector<std::uint32_t>& last = lines.back();
        float& lastWidth = widths.back();
        const float ellipsisAdvance = asciiAdvance * 3.0f;
        if (run.maxWidth > 0.0f)
        {
            while (!last.empty()
                   && lastWidth + ellipsisAdvance > run.maxWidth)
            {
                lastWidth -= advanceOf(last.back());
                last.pop_back();
            }
        }
        // The dot font has no U+2026, so the fallback truncation marker is
        // three ASCII dots.
        last.push_back('.');
        last.push_back('.');
        last.push_back('.');
        lastWidth += ellipsisAdvance;
    }

    for (std::size_t line = 0; line < lines.size(); ++line)
    {
        float offsetX = 0.0f;
        switch (run.align)
        {
        case scene::TextAlign::Center:
            offsetX = run.maxWidth > 0.0f
                ? (run.maxWidth - widths[line]) * 0.5f
                : -widths[line] * 0.5f;
            break;
        case scene::TextAlign::Right:
            offsetX = run.maxWidth > 0.0f
                ? run.maxWidth - widths[line]
                : -widths[line];
            break;
        case scene::TextAlign::Left:
            break;
        }

        const float blockTop =
            run.bottomAnchor
                ? run.anchor.y
                      - lineHeight * static_cast<float>(lines.size())
                : run.anchor.y;
        const float y = blockTop + static_cast<float>(line) * lineHeight;
        float x = run.anchor.x + offsetX;
        const std::vector<std::uint32_t>& glyphs = lines[line];
        for (std::size_t i = 0; i < glyphs.size(); ++i)
        {
            const std::uint32_t codepoint = glyphs[i];
            if (isAscii(codepoint))
            {
                std::size_t length = 0;
                std::string ascii;
                while (i + length < glyphs.size()
                       && isAscii(glyphs[i + length]))
                {
                    ascii.push_back(static_cast<char>(glyphs[i + length]));
                    ++length;
                }
                PushDotText(out, ascii, {x, y}, dot, run.color);
                x += asciiAdvance * static_cast<float>(ascii.size());
                i += length - 1;
                continue;
            }

            // A visible replacement box: the atlas is unavailable, so there is
            // no CJK glyph, but silently skipping the character is not
            // acceptable.
            LogMissingOnce(codepoint);
            const float box = run.pixelSize * 0.72f;
            const float inset = (lineHeight - box) * 0.5f;
            const glm::vec4 color(run.color.r, run.color.g, run.color.b,
                                  run.color.a * 0.70f);
            const float width = std::max(1.0f, run.pixelSize * 0.05f);
            const glm::vec2 a(x, y + inset);
            const glm::vec2 b(x + box, y + inset);
            const glm::vec2 c(x + box, y + inset + box);
            const glm::vec2 d(x, y + inset + box);
            PushLine(out.lines, a, b, color, width);
            PushLine(out.lines, b, c, color, width);
            PushLine(out.lines, c, d, color, width);
            PushLine(out.lines, d, a, color, width);
            x += run.pixelSize;
        }
    }
}

} // namespace klina::hologram::detail
