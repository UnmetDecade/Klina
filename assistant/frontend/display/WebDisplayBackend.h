#pragma once

#include "frontend/display/DisplayBackend.h"

#include <functional>
#include <memory>
#include <string>

namespace klina::display
{

// Web-family backends (Three.js, Canvas, SVG, later GLB viewer) share one
// sandboxed WKWebView implementation on macOS. The factory is always
// available so capability discovery can report honestly; Create() returns a
// backend whose Capabilities().platform is "unavailable" on other platforms
// and whose Create() fails with a clear reason.
std::unique_ptr<IBackendFactory> MakeWebBackendFactory(
    const std::string& backend_id);

// The vendored web dependencies root (three.js and friends). Empty means the
// backend will reject any page that imports them.
std::string DefaultDisplayVendorRoot();

// Runs `body` inside an autorelease pool. The desktop app's run loop drains
// pools on its own; a headless harness that drives WebKit in a loop must drain
// one per show/dispose cycle or WebKit's autoreleased objects read as a leak.
void DisplayWithAutoreleasePool(const std::function<void()>& body);

// Drains the host run loop for `seconds`. A headless harness that drives
// WKWebView without the desktop app still has to let WebKit's main-thread
// callbacks (navigation, script messages) run between lifecycle calls.
void DisplayPumpRunLoop(double seconds);

// Native OpenGL backend: binds the existing hologram renderer to the unified
// lifecycle without changing how it draws. Capture is delegated to a host
// callback because the renderer owns the framebuffer.
std::unique_ptr<IBackendFactory> MakeNativeOpenGlBackendFactory();

// Installed by the desktop (or the display check tool): renders the current
// native frame and writes a PNG. The native backend never touches GL directly,
// so the existing hologram renderer stays the only owner of its framebuffer.
using NativeCaptureHook =
    std::function<bool(const std::string& path, std::string& error)>;
void SetNativeCaptureHook(NativeCaptureHook hook);

} // namespace klina::display
