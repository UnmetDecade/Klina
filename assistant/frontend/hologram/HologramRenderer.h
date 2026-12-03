#pragma once

#include <memory>
#include <string>
#include <vector>

#include "frontend/hologram/Palette.h"

namespace klina::hologram
{

namespace detail
{
struct FixedSceneSpec;
struct Frame3D;
struct KhseAnnotationFrame;
struct TextRun;
}


// Kernel accents that the web console can switch on and off. They are
// presentation preferences, not part of a palette, so they stay data on the
// frame instead of branching inside the renderer.
struct HologramEffects
{
    bool coreGlow = true;          // soft orange kernel bloom
    bool highlightCore = false;    // white-hot core disk
    bool horizontalStreak = false; // anamorphic horizontal lens line
    bool verticalPillar = false;   // vertical light pillar
    bool energyRays = false;       // rotating flickering rays

    // Highlight-core tuning (1.0 is the original look). The console exposes
    // these as two sliders so the white core is not an all-or-nothing bloom.
    float highlightBrightness = 1.0f; // 0.1..2.0
    float highlightSize = 1.0f;       // 0.3..3.0
};

// One frame of presentation state. Every mix is 0..1 and the renderer blends
// the matching layers, so state changes fade instead of popping.
struct HologramFrame
{
    float time = 0.0f;      // seconds since start
    float idleMix = 1.0f;
    float listenMix = 0.0f;
    float thinkMix = 0.0f;
    float speakMix = 0.0f;
    float audioLevel = 0.0f; // smoothed RMS of the current reply, 0..1
    // Optional fixed scene: the home-device constellation or the weather
    // diorama. The caller supplies the facts; the renderer draws the scene
    // because it owns the text atlas. Kept alive by the caller for the call.
    const detail::FixedSceneSpec* fixedScene = nullptr;
    // Optional emphasis layers. Zero by default, so existing themes and
    // screenshots render exactly as before.
    float activityMix = 0.0f; // device/task activity, 0..1
    float errorMix = 0.0f;    // decaying error impulse, 0..1
    // Optional true-3D frame built by the caller (the KHSE adapter). Its
    // meshes join the renderer's true-3D channel as depth occluders and its
    // `wireframe` flag switches the colour pass to structural edges only; the
    // edges themselves are generated once inside Render. The caller owns the
    // storage and must keep it alive for the call.
    const detail::Frame3D* extra3d = nullptr;
    // Optional KHSE annotations laid out by the caller (screen-space runs
    // and per-label diagnostics). The renderer only uploads the runs; all
    // placement and hiding happened before the call.
    const detail::KhseAnnotationFrame* khseText = nullptr;
    // Optional live reply subtitle. The caller owns the run for the duration
    // of Render. It is drawn after scene labels, so streaming text is visible
    // before the turn's first speech or artifact is ready.
    const detail::TextRun* replyText = nullptr;
    // Pure wireframe presentation (KHSE): black background, no star field.
    // The orb and HUD keep drawing; only the ambient haze is removed.
    bool blackBackdrop = false;
    // How far the main orb has travelled to its resting corner, 0..1. The
    // caller smooths it; the renderer stages it (shrink first, then move) and
    // uses it to hand the center over to the scene.
    float orbDock = 0.0f;
    // Kernel accents selected in the console. The defaults keep the restrained
    // look (only the soft bloom), so an older caller renders unchanged.
    HologramEffects effects;
    int width = 1;           // framebuffer pixels
    int height = 1;
    float dpr = 1.0f;
};

// Low-level hologram renderer. Owns the whole GPU pipeline (UI primitives,
// HDR scene, bloom, final grade) and the deterministic world. It knows nothing
// about input, assistant state or audio; callers pass a HologramFrame.
class HologramRenderer
{
public:
    // fontPack selects one of the baked text atlases. Empty or
    // unknown names use the default; switching requires a new renderer because
    // the atlas texture is owned here.
    HologramRenderer(int width, int height,
                     const std::string& fontPack = std::string());
    ~HologramRenderer();

    HologramRenderer(const HologramRenderer&) = delete;
    HologramRenderer& operator=(const HologramRenderer&) = delete;

    void Resize(int width, int height);

    // Draws one frame into the default framebuffer. Call before SwapBuffers.
    void Render(const HologramFrame& frame);

    // Reads the just-rendered default framebuffer into a BMP. Call after
    // Render() and before SwapBuffers().
    void SaveScreenshot(const std::string& path) const;

    // Reads the same final composite into a JPEG, downscaled so its longest
    // edge is at most `maxEdge` pixels. Used by the MCP audit so the brain can
    // look at the frame it just wrote; `quality` is 1..100 (72 keeps labels
    // legible under the 256 KB target). Returns false if the file could not
    // be written. Call after Render() and before SwapBuffers().
    bool SaveFrameJpeg(const std::string& path, int maxEdge,
                       int quality) const;

    // Same final composite and same downsample, written losslessly as PNG.
    // The visual regression suite diffs these pixels; JPEG artefacts would
    // make an unchanged frame look changed.
    bool SaveFramePng(const std::string& path, int maxEdge) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

} // namespace klina::hologram
