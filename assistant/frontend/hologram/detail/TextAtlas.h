#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "frontend/scene/SceneText.h"

class Texture;

namespace klina::hologram::detail
{

struct FrameGeometry;

// One screen-space text quad vertex. Text has its own vertex layout (position,
// uv, color) because it samples the atlas rather than using the point/ribbon
// shader shared by the rest of the HUD.
struct TextVertex
{
    glm::vec2 position; // framebuffer pixels, top-left origin
    glm::vec2 uv;
    glm::vec4 color; // linear
};

struct GlyphMetrics
{
    float u0 = 0.0f; // image-space UVs, top-left origin
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
    float advance = 0.0f;
    float bearingX = 0.0f;
    float bearingY = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

struct TextAtlasMetrics
{
    std::string pack;
    std::string font;
    std::string license;
    std::string atlasFile;
    int size = 0;
    int lineHeight = 0;
    int ascent = 0;
    std::unordered_map<std::uint32_t, GlyphMetrics> glyphs;
    bool loaded = false;
};

// Parses the offline tool's metrics.json. Bounds are much larger than a scene
// plan's (thousands of glyphs), but still finite.
bool ParseTextAtlasMetricsJson(const std::string& text,
                               TextAtlasMetrics& out,
                               std::string& error);
bool LoadTextAtlasMetricsFile(const std::string& path,
                              TextAtlasMetrics& out,
                              std::string& error);

// The runtime ships several offline-baked atlases and
// selects one by a stable pack name. Anything unknown (a typo in assistant.json,
// KLINA_FONT, or a command line) selects the default, so text never disappears
// because of a bad preference. Noto Sans SC is the default because it has the
// widest CJK coverage of the shipped packs; an explicit WQY selection in an
// existing assistant.json is still honoured.
inline constexpr char kDefaultFontPack[] = "noto-sans-cjk-sc";
bool IsKnownFontPack(std::string_view pack);
std::string NormalizeFontPack(std::string_view pack);

// Reads <contentRoot>/fonts/<pack>/metrics.json without creating a texture.
// Unknown pack names fall back to kDefaultFontPack. Load() and the preview
// tool both use this; only Load() needs a GL context.
bool LoadTextAtlasMetricsForPack(const std::string& contentRoot,
                                 std::string_view fontPack,
                                 TextAtlasMetrics& out,
                                 std::string& error);

// Runtime atlas: metrics plus the GPU texture. Load() is cheap to fail: a
// missing metrics file or image leaves the atlas invalid, and every text run
// then falls back to the 5x7 dot matrix instead of crashing.
class TextAtlas
{
public:
    TextAtlas();
    ~TextAtlas();

    TextAtlas(const TextAtlas&) = delete;
    TextAtlas& operator=(const TextAtlas&) = delete;

    // fontPack empty means the default. A known pack that fails to load falls
    // back to the default pack before giving up.
    bool Load(const std::string& contentRoot,
              std::string_view fontPack = std::string_view());
    bool Valid() const { return m_Valid; }
    const TextAtlasMetrics& Metrics() const { return m_Metrics; }
    // The pack actually loaded, which may differ from the request after a
    // fallback.
    const std::string& FontPack() const { return m_FontPack; }
    const GlyphMetrics* FindGlyph(std::uint32_t codepoint) const;
    const Texture* GetTexture() const { return m_Texture.get(); }

private:
    bool LoadPack(const std::string& contentRoot, const std::string& pack);

    TextAtlasMetrics m_Metrics;
    std::unique_ptr<Texture> m_Texture;
    std::string m_FontPack;
    bool m_Valid = false;
};

struct TextRun
{
    std::string utf8;
    glm::vec2 anchor{0.0f, 0.0f};
    // Default: anchor.y is the top of the first line. Bottom-anchored runs
    // treat it as the bottom of the whole block, so a wrapped subtitle keeps
    // its last line inside the screen instead of growing past it.
    bool bottomAnchor = false;
    scene::TextAlign align = scene::TextAlign::Left;
    float pixelSize = 24.0f;
    float maxWidth = 0.0f; // 0 disables wrapping
    int maxLines = 3;
    glm::vec4 color{1.0f};
};

struct TextGlyph
{
    std::uint32_t codepoint = 0;
    float x = 0.0f; // relative to the line's left edge
    float advance = 0.0f;
    bool missing = false;
};

struct TextLayoutLine
{
    std::vector<TextGlyph> glyphs;
    float width = 0.0f;
    float offsetX = 0.0f; // alignment within maxWidth / around the anchor
};

struct TextLayout
{
    std::vector<TextLayoutLine> lines;
    float width = 0.0f;
    float height = 0.0f;
    bool truncated = false;
    int missingGlyphs = 0;
};

// Deterministic UTF-8 layout with explicit newlines, optional wrapping,
// alignment, and an ellipsis when maxLines is exceeded. Pure function; it
// needs no GL context.
TextLayout LayoutText(const TextAtlasMetrics& metrics,
                      const TextRun& run);

// Appends text quads to out.texts. Falls back to the 5x7 dot matrix when the
// atlas is missing. Missing code points draw a visible replacement box (the
// atlas's U+FFFD glyph when available), never a silent skip.
void PushText(FrameGeometry& out, const TextAtlas& atlas, const TextRun& run);

// The fallback used when the atlas is unavailable. Exposed so callers can
// confirm ASCII stays readable and CJK still produces a visible box.
void PushTextFallback(FrameGeometry& out, const TextRun& run);

} // namespace klina::hologram::detail
