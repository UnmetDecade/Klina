// Sandboxed WKWebView display backend.
//
// Security posture (see docs/display-host/security.md):
//   * the page runs in WebKit's own content process, never in the desktop;
//   * only the custom `klina-display://` scheme is served, and only files that
//     the artifact manifest verified;
//   * a content rule list blocks http(s)/ws(s)/ftp/file loads, and top-level
//     navigation is cancelled unless it targets the artifact or vendor host;
//   * the page can reach the host only through one allow-listed message
//     handler; there is no generic RPC, path, token or device API;
//   * the page cannot open windows, navigate, or show native dialogs.

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

#include "frontend/display/ArtifactStore.h"
#include "frontend/display/WebDisplayBackend.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace fs = std::filesystem;

namespace
{

constexpr std::size_t kMaxVendorFileBytes = 8u * 1024u * 1024u;
constexpr std::size_t kMaxScriptMessageBytes = 16u * 1024u;
constexpr NSUInteger kMaxMessagesPerSecond = 60;

NSString* Ns(const std::string& value)
{
    return [NSString stringWithUTF8String:value.c_str()] ?: @"";
}

std::string Std(NSString* value)
{
    return value == nil ? std::string() : std::string([value UTF8String] ?: "");
}

// Only string field an input event carries. Escape it so a key name can never
// splice script into the injected call.
std::string JsonEscape(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 8);
    std::size_t written = 0;
    for (const char ch : text)
    {
        if (written++ >= 32)
        {
            break;
        }
        switch (ch)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(ch) < 0x20)
            {
                out += ' ';
            }
            else
            {
                out += ch;
            }
            break;
        }
    }
    return out;
}

double SteadyNow()
{
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

double WallNow()
{
    return std::chrono::duration<double>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

NSString* const kCsp =
    @"default-src 'self' klina-display: data: blob:; "
     "script-src 'self' klina-display: 'unsafe-inline' blob:; "
     "style-src 'self' klina-display: 'unsafe-inline'; "
     "img-src 'self' klina-display: data: blob:; "
     "connect-src 'self' klina-display: data: blob:; "
     "font-src 'self' klina-display: data:; "
     "media-src 'self' klina-display: data: blob:; "
     "worker-src blob:; frame-src 'none'; object-src 'none'; "
     "base-uri 'none'; form-action 'none'";

const char* kHostScript = R"JS(
(function () {
  if (window.__klina) { return; }
  function post(message) {
    try { window.webkit.messageHandlers.klina.postMessage(message); }
    catch (error) { /* host unavailable: stay silent */ }
  }
  const listeners = { resize: [], visibility: [], pause: [], resume: [] };
  let pointerTarget = null;
  function fire(name, args) {
    for (const callback of listeners[name]) {
      try { callback.apply(null, args); } catch (error) { }
    }
  }
  function elementAt(x, y) {
    return document.elementFromPoint(x, y) || document.body || document.documentElement;
  }
  // Host input arrives as coordinates and is replayed as DOM events, so a page
  // never needs a private input API: buttons, canvases and pointer handlers all
  // behave exactly as they do for a real mouse.
  function dispatchInput(event) {
    const type = String(event.type || "");
    const x = Number(event.x) || 0;
    const y = Number(event.y) || 0;
    const button = Number(event.button) || 0;
    const common = { bubbles: true, cancelable: true, clientX: x, clientY: y };
    const mouse = { pointerId: 1, pointerType: "mouse", isPrimary: true };
    if (type === "pointerdown") {
      pointerTarget = elementAt(x, y);
      pointerTarget.dispatchEvent(new PointerEvent("pointerdown",
        Object.assign({}, common, mouse, { button: button, buttons: 1 })));
    } else if (type === "pointermove") {
      const target = pointerTarget || elementAt(x, y);
      target.dispatchEvent(new PointerEvent("pointermove",
        Object.assign({}, common, mouse, { button: -1, buttons: pointerTarget ? 1 : 0 })));
    } else if (type === "pointerup") {
      const target = pointerTarget || elementAt(x, y);
      target.dispatchEvent(new PointerEvent("pointerup",
        Object.assign({}, common, mouse, { button: button, buttons: 0 })));
      const control = target.closest
        ? target.closest("input,select,textarea,summary,label,a")
        : null;
      if (control) {
        control.click();
      } else {
        target.dispatchEvent(new MouseEvent("click",
          Object.assign({}, common, { detail: 1, button: button })));
      }
      pointerTarget = null;
    } else if (type === "wheel") {
      elementAt(x, y).dispatchEvent(new WheelEvent("wheel",
        Object.assign({}, common, {
          deltaX: Number(event.delta_x) || 0,
          deltaY: Number(event.delta_y) || 0,
          deltaMode: 0
        })));
    } else if (type === "keydown" || type === "keyup") {
      document.dispatchEvent(new KeyboardEvent(type,
        Object.assign({}, common, { key: String(event.key || "") })));
    }
  }
  window.__klina = Object.freeze({
    version: "1.0",
    post: post,
    backend: "wkwebview"
  });
  // The page is the only authority on its CSS viewport: window.innerWidth is
  // the layout viewport the artifact actually designs against, while the host
  // only knows device pixels and DPR. Report on load/resize and once a second
  // so a missed event cannot leave the runtime context permanently stale.
  function reportViewport() {
    const width = Math.floor(Number(window.innerWidth) || 0);
    const height = Math.floor(Number(window.innerHeight) || 0);
    const dpr = Number(window.devicePixelRatio) || 0;
    if (!(width > 0) || !(height > 0)) { return; }
    post({
      action: "viewport",
      width: width,
      height: height,
      dpr: dpr,
      measured_at: Date.now() / 1000
    });
  }
  window.addEventListener("resize", reportViewport);
  window.addEventListener("load", reportViewport);
  setTimeout(reportViewport, 0);
  setInterval(reportViewport, 1000);
  window.__klinaHost = Object.freeze({
    onResize: function (callback) { if (typeof callback === "function") listeners.resize.push(callback); },
    onVisibility: function (callback) { if (typeof callback === "function") listeners.visibility.push(callback); },
    onPause: function (callback) { if (typeof callback === "function") listeners.pause.push(callback); },
    onResume: function (callback) { if (typeof callback === "function") listeners.resume.push(callback); },
    resize: function (width, height, dpr) { fire("resize", [width, height, dpr]); },
    visibility: function (visible) { fire("visibility", [!!visible]); },
    pause: function () { fire("pause", []); },
    resume: function () { fire("resume", []); },
    input: function (event) {
      try { dispatchInput(event || {}); } catch (error) { }
    }
  });
  window.addEventListener("error", function (event) {
    post({ action: "error", message: String(event.message || "script error").slice(0, 512) });
  });
  window.addEventListener("unhandledrejection", function (event) {
    post({ action: "error", message: ("unhandled rejection: " + String(event.reason)).slice(0, 512) });
  });
  // A lost WebGL context is reported, not guessed. The host reloads once and
  // then fails explicitly; the page may also restore on its own. The capture
  // phase is required because context events do not bubble.
  document.addEventListener("webglcontextlost", function (event) {
    // preventDefault is what allows a later restore at all. It grants the page
    // nothing; it only stops the browser from discarding the canvas forever.
    try { event.preventDefault(); } catch (error) { }
    post({ action: "context_lost" });
  }, true);
  document.addEventListener("webglcontextrestored", function () {
    post({ action: "context_restored" });
  }, true);
  // Escape is the one close affordance the host offers a page. The page keeps
  // its own shortcuts; this only tells the host to take the display down.
  document.addEventListener("keydown", function (event) {
    if (event.key === "Escape") { post({ action: "dismiss" }); }
  }, true);
  setInterval(function () {
    if (typeof window.__klinaStatus !== "function") { return; }
    try {
      const status = window.__klinaStatus();
      if (status && typeof status === "object") {
        status.action = "status";
        post(status);
      }
    } catch (error) { }
  }, 500);
  // Host-injected first-frame probe. A page-author telemetry hook is an
  // enhancement, not a requirement: the host runs its own
  // requestAnimationFrame probe after the view is made visible.
  //
  // What this proves: the document finished loading, the viewport is visible
  // and non-zero, and the compositor scheduled two consecutive animation
  // frames. That is render-scheduling evidence, not proof that pixels were
  // composited; the report says "raf_scheduled" and the host never upgrades
  // it. It starts on demand (not at document start) because a hidden
  // WKWebView may not schedule rendering at all. Each measurement epoch gets
  // exactly one probe, so late callbacks from an older epoch cannot be
  // mistaken for the current turn's evidence.
  let hostProbeEpoch = null;
  let hostProbeArmed = null;
  window.__klinaHostProbeStart = function (epoch) {
    // A candidate that was prepared while hidden can be activated before its
    // navigation finishes or before WebKit reports the document visible, so
    // the first call may find the page "not ready yet". Retry from inside the
    // page instead of dropping the measurement: a later epoch replaces this
    // one and stops the retries.
    hostProbeEpoch = epoch;
    if (hostProbeArmed === epoch) { return; }
    let tries = 0;
    const attempt = function () {
      if (hostProbeEpoch !== epoch) { return; }
      if (!document || document.readyState === "loading") {
        // keep waiting
      } else if (document.visibilityState
                 && document.visibilityState !== "visible") {
        // keep waiting
      } else if (!(window.innerWidth > 0) || !(window.innerHeight > 0)) {
        // keep waiting
      } else {
        hostProbeArmed = epoch;
        const clock = function () {
          return (window.performance && performance.now)
            ? performance.now() : Date.now();
        };
        const start = clock();
        let count = 0;
        const step = function (timestamp) {
          if (hostProbeEpoch !== epoch) { return; }
          count += 1;
          if (count === 2) {
            const at = (typeof timestamp === "number") ? timestamp : clock();
            post({
              action: "host_first_frame",
              epoch: Number(epoch),
              first_frame_ms: Math.max(0, at - start),
              frames: count,
              level: "raf_scheduled"
            });
          }
          // Keep animating a few more frames before asking the host for a
          // content snapshot: a page that paints asynchronously after load
          // gets a chance to show it, so the snapshot is not taken mid-black.
          if (count === 12) {
            post({ action: "host_raf_settled", epoch: Number(epoch) });
          }
          if (count < 12) { requestAnimationFrame(step); }
        };
        requestAnimationFrame(step);
        return;
      }
      if (++tries < 100) { setTimeout(attempt, 100); }
    };
    attempt();
  };
})();
)JS";

bool ResolveVendorFile(NSString* root, NSString* relative, std::string& out,
                       std::string& error)
{
    const std::string rel = Std(relative);
    if (!klina::display::IsSafeRelativePath(rel))
    {
        error = "unsafe vendor path";
        return false;
    }
    std::error_code ec;
    const fs::path root_path(Std(root));
    const fs::path candidate = root_path / rel;
    const std::string canonical_root =
        fs::canonical(root_path, ec).string();
    if (ec)
    {
        error = "vendor root is unavailable";
        return false;
    }
    fs::path cursor = root_path;
    for (const fs::path& part : fs::path(rel).parent_path())
    {
        cursor /= part;
        const fs::file_status parent_status = fs::symlink_status(cursor, ec);
        if (ec || !fs::is_directory(parent_status)
            || fs::is_symlink(parent_status))
        {
            error = "vendor path has a non-directory parent";
            return false;
        }
    }
    const std::string canonical_candidate =
        fs::canonical(candidate, ec).string();
    if (ec || canonical_candidate != candidate.string()
        || canonical_candidate.compare(0, canonical_root.size(),
                                       canonical_root) != 0)
    {
        error = "vendor file escapes the vendor root";
        return false;
    }
    const fs::file_status status = fs::symlink_status(candidate, ec);
    if (ec || !fs::is_regular_file(status) || fs::is_symlink(status))
    {
        error = "vendor file is not a regular file";
        return false;
    }
    const std::uintmax_t size = fs::file_size(candidate, ec);
    if (ec || size > kMaxVendorFileBytes)
    {
        error = "vendor file is over budget";
        return false;
    }
    out = candidate.string();
    return true;
}

bool ReadWholeFile(const std::string& path, std::string& bytes,
                   std::string& error)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        error = "cannot open display asset";
        return false;
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > kMaxVendorFileBytes)
    {
        error = "display asset is over budget";
        return false;
    }
    input.seekg(0, std::ios::beg);
    bytes.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0)
    {
        input.read(bytes.data(), size);
        if (!input)
        {
            error = "display asset read failed";
            return false;
        }
    }
    return true;
}

// A blank document can schedule animation frames without painting anything.
// The host takes a snapshot of the visible view and asks a narrow question:
// did it contain opaque pixels covering the surface, and do their luminances
// vary? That rejects an empty or fully transparent page; it still cannot
// distinguish "one uniform colour" from "nothing", and it does not prove the
// user saw the frame. Callers must keep the evidence wording honest.
bool SnapshotHasVisibleContent(NSImage* image)
{
    if (image == nil || image.size.width <= 0.0 || image.size.height <= 0.0)
    {
        return false;
    }
    CGImageRef cg_image =
        [image CGImageForProposedRect:NULL context:nil hints:nil];
    if (cg_image == NULL)
    {
        return false;
    }
    const std::size_t width = 64;
    const std::size_t height = 64;
    std::vector<std::uint8_t> pixels(width * height * 4u, 0u);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(
        pixels.data(), width, height, 8u, width * 4u, space,
        kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(space);
    if (context == NULL)
    {
        return false;
    }
    CGContextDrawImage(
        context,
        CGRectMake(0.0, 0.0, static_cast<CGFloat>(width),
                   static_cast<CGFloat>(height)),
        cg_image);
    CGContextRelease(context);
    std::size_t opaque = 0;
    int min_luma = 255;
    int max_luma = 0;
    for (std::size_t i = 0; i + 3u < pixels.size(); i += 4u)
    {
        if (pixels[i + 3u] < 8u)
        {
            continue;
        }
        ++opaque;
        const int luma = (pixels[i] * 299 + pixels[i + 1u] * 587
                          + pixels[i + 2u] * 114)
            / 1000;
        min_luma = std::min(min_luma, luma);
        max_luma = std::max(max_luma, luma);
    }
    const std::size_t total = width * height;
    if (opaque * 100u < total * 2u)
    {
        return false; // the surface was not painted
    }
    return max_luma - min_luma >= 12;
}

} // namespace

// ---------------------------------------------------------------------------
// WKWebView controller. The C++ backend below owns one of these and forwards
// the DisplayBackend contract; all WebKit API stays behind this class.
// ---------------------------------------------------------------------------
@interface KlinaDisplayController : NSObject <WKNavigationDelegate,
                                              WKUIDelegate,
                                              WKScriptMessageHandler,
                                              WKURLSchemeHandler>
{
@public
    std::string state;
    std::string lastError;
    std::string artifactId;
    std::uint64_t frames;
    double loadMs;
    double firstFrameMs;
    std::string firstFrameSource;
    std::string firstFrameEvidence;
    // Set only after a host snapshot of the visible view found opaque,
    // non-uniform content. rAF alone cannot tell a painted page from a blank
    // one, so the gate does not open without this.
    bool contentVerified;
    std::uint64_t evidenceEpoch;
    bool renderTelemetryAvailable;
    float fps;
    float frameP50;
    float frameP95;
    std::uint64_t droppedFrames;
    // Optional view state a page may report (the GLB viewer does). It is
    // advisory interaction evidence, never a capability: the host uses it to
    // show that input reached the page, not to control the page.
    std::uint64_t viewParts;
    std::uint64_t viewPartsVisible;
    bool viewWireframe;
    bool viewPlaying;
    bool viewStateReported;
    // Real OS input the host observed inside the web view. Counted only while
    // this instance is visible, so a hidden/preparing candidate never claims
    // interaction, and host-replayed synthetic input (no OS event) never
    // counts at all.
    std::uint64_t userInputEvents;
    std::string lastUserInput;
    bool visible;
    bool dismissed;
    // Security counters, observable from status so a probe page can prove the
    // sandbox refused something instead of silently pretending to.
    std::uint64_t ignoredActions;
    std::uint64_t blockedNavigations;
    std::uint64_t blockedDialogs;
    std::uint64_t blockedWindows;
    // Observed WebGL context losses. A loss sets state to "crashed" so the
    // Display Host's existing bounded reload path recovers once; a second
    // loss becomes an explicit failure, never a silent blank canvas.
    std::uint64_t contextLosses;
    // CSS viewport reported by the page itself. Native bounds are only a
    // fallback; these values are what the artifact actually lays out against.
    int viewportWidth;
    int viewportHeight;
    double viewportDpr;
    double viewportMeasuredAt;
    // Script errors reported by the page for the current document. Bounded so
    // a broken artifact cannot grow the record without limit. The last
    // message reuses the existing lastError field above.
    std::uint64_t errorCount;

@private
    WKWebView* _webView;
    WKUserContentController* _contentController;
    NSString* _vendorRoot;
    NSString* _instanceId;
    std::map<std::string, std::string> _artifactFiles;
    std::string _entry;
    std::string _backendId;
    klina::display::DisplayArtifact _pendingArtifact;
    bool _pendingLoad;
    bool _rulesReady;
    bool _loadStarted;
    bool _disposed;
    std::uint64_t _generation;
    // Evidence epoch the current document was loaded under. Page-reported
    // first-frame telemetry is only accepted within this epoch: after a
    // reactivation the page has not measured a new turn, so its original
    // first-frame number is stale evidence and must not open a new gate.
    std::uint64_t _loadEpoch;
    double _loadStartedAt;
    NSUInteger _messageCount;
    double _messageWindowStart;
    // Local event monitor used only as an input-evidence tap. It never
    // consumes or rewrites an event; `nil` means no tap is installed.
    id _inputMonitor;
    // Key-down tap for the host's Escape interrupt. It only exists while a
    // display is attached; `nil` means no tap is installed. Unlike the input
    // tap this one may swallow Escape, and only when the host reports that it
    // handled a running turn.
    id _escapeMonitor;
    std::function<bool()> _escapeHandler;
    // Epoch whose content snapshot was already attempted, so the probe's
    // settle report triggers at most one capture per measurement.
    std::uint64_t _contentSnapshotEpoch;
}

- (BOOL)attachToWindow:(NSWindow*)window
                  size:(klina::display::DisplaySize)size
            vendorRoot:(NSString*)vendorRoot
             instanceId:(NSString*)instanceId
              backendId:(NSString*)backendId
                 error:(std::string&)error;
- (BOOL)loadArtifact:(const klina::display::DisplayArtifact&)artifact
               files:(const std::map<std::string, std::string>&)files
               error:(std::string&)error;
- (void)resize:(klina::display::DisplaySize)size;
- (void)setVisible:(BOOL)visible;
- (BOOL)windowVerifiableWithReason:(std::string&)reason;
- (std::uint64_t)beginEvidenceEpoch;
- (void)pauseRendering;
- (void)resumeRendering;
- (BOOL)sendInput:(const klina::display::DisplayInput&)input
           error:(std::string&)error;
- (void)setEscapeHandler:(std::function<bool()>)handler;
- (BOOL)captureToPath:(NSString*)path error:(std::string&)error;
- (void)cancelLoading;
- (void)disposeBackend;
@end

@interface KlinaDisplayController ()
- (void)startPendingLoad;
- (void)beginNavigation;
- (void)noteUserInput:(NSEvent*)event;
- (NSEvent*)escapeKeyEvent:(NSEvent*)event;
- (void)verifyContentForEpoch:(std::uint64_t)epoch;
@end

@implementation KlinaDisplayController

- (BOOL)attachToWindow:(NSWindow*)window
                  size:(klina::display::DisplaySize)size
            vendorRoot:(NSString*)vendorRoot
             instanceId:(NSString*)instanceId
              backendId:(NSString*)backendId
                 error:(std::string&)error
{
    if (window == nil || window.contentView == nil)
    {
        error = "no host window";
        return NO;
    }
    _vendorRoot = [vendorRoot copy];
    _instanceId = [instanceId copy];
    _backendId = Std(backendId);
    _generation = 0;
    _messageCount = 0;
    _messageWindowStart = SteadyNow();
    _inputMonitor = nil;
    state = "created";
    visible = NO;
    frames = 0;
    loadMs = 0.0;
    firstFrameMs = 0.0;
    firstFrameSource.clear();
    firstFrameEvidence = "none";
    contentVerified = false;
    evidenceEpoch = 0;
    _loadEpoch = 0;
    _contentSnapshotEpoch = 0;
    renderTelemetryAvailable = false;
    fps = 0.0f;
    frameP50 = 0.0f;
    frameP95 = 0.0f;
    droppedFrames = 0;
    viewParts = 0;
    viewPartsVisible = 0;
    viewWireframe = false;
    viewPlaying = false;
    viewStateReported = false;
    userInputEvents = 0;
    lastUserInput.clear();
    ignoredActions = 0;
    blockedNavigations = 0;
    blockedDialogs = 0;
    blockedWindows = 0;
    contextLosses = 0;
    viewportWidth = 0;
    viewportHeight = 0;
    viewportDpr = 0.0;
    viewportMeasuredAt = 0.0;
    errorCount = 0;

    WKWebViewConfiguration* configuration = [[WKWebViewConfiguration alloc] init];
    configuration.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
    configuration.preferences.javaScriptCanOpenWindowsAutomatically = NO;
    configuration.defaultWebpagePreferences.allowsContentJavaScript = YES;
    configuration.suppressesIncrementalRendering = NO;
    _contentController = [[WKUserContentController alloc] init];
    WKUserScript* hostScript = [[WKUserScript alloc]
        initWithSource:[NSString stringWithUTF8String:kHostScript]
         injectionTime:WKUserScriptInjectionTimeAtDocumentStart
      forMainFrameOnly:YES];
    [_contentController addUserScript:hostScript];
    [_contentController addScriptMessageHandler:self name:@"klina"];
    configuration.userContentController = _contentController;
    [configuration setURLSchemeHandler:self forURLScheme:@"klina-display"];

    NSView* contentView = window.contentView;
    _webView = [[WKWebView alloc] initWithFrame:contentView.bounds
                                  configuration:configuration];
    _webView.navigationDelegate = self;
    _webView.UIDelegate = self;
    _webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _webView.allowsMagnification = NO;
    _webView.allowsBackForwardNavigationGestures = NO;
    _webView.wantsLayer = YES;
    _webView.layer.backgroundColor = NSColor.clearColor.CGColor;
    if (@available(macOS 12.0, *))
    {
        _webView.underPageBackgroundColor = NSColor.clearColor;
    }
    _webView.hidden = YES;
    [contentView addSubview:_webView positioned:NSWindowAbove relativeTo:nil];
    [self resize:size];

    // Input-evidence tap. The page is untrusted and its manifest may advertise
    // controls it never implements; only an OS event that actually lands on the
    // visible web view counts as a real interaction. The monitor returns the
    // event unchanged, so it changes no behaviour.
    __weak KlinaDisplayController* weakInput = self;
    _inputMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:
        (NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown
         | NSEventMaskScrollWheel)
        handler:^NSEvent*(NSEvent* event) {
            KlinaDisplayController* strong = weakInput;
            if (strong != nil)
            {
                [strong noteUserInput:event];
            }
            return event;
        }];

    // Escape is the page's own close affordance, but while a turn is running
    // it must interrupt the turn first (gate, speech and visual wait), even
    // though the unfocused web view is the one receiving the key. The host
    // callback decides; when it handles the turn this tap swallows the key so
    // the page never sees a dismissal. With no turn running the event is
    // returned unchanged and the page keeps its existing behaviour.
    __weak KlinaDisplayController* weakEscape = self;
    _escapeMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:
        NSEventMaskKeyDown
        handler:^NSEvent*(NSEvent* event) {
            KlinaDisplayController* strong = weakEscape;
            if (strong == nil)
            {
                return event;
            }
            return [strong escapeKeyEvent:event];
        }];

    // Compile the network-blocking rule list before any untrusted page loads.
    // If compilation fails the backend fails closed: it never runs a page with
    // unrestricted network access.
    NSString* ruleSource = @"["
        "{\"trigger\":{\"url-filter\":\"^https?://\"},\"action\":{\"type\":\"block\"}},"
        "{\"trigger\":{\"url-filter\":\"^wss?://\"},\"action\":{\"type\":\"block\"}},"
        "{\"trigger\":{\"url-filter\":\"^ftp://\"},\"action\":{\"type\":\"block\"}},"
        "{\"trigger\":{\"url-filter\":\"^file://\"},\"action\":{\"type\":\"block\"}}"
        "]";
    __weak KlinaDisplayController* weakSelf = self;
    [[WKContentRuleListStore defaultStore]
        compileContentRuleListForIdentifier:
            [@"klina-display-" stringByAppendingString:
                 (_instanceId ?: @"instance")]
                         encodedContentRuleList:ruleSource
                              completionHandler:^(WKContentRuleList* list,
                                                  NSError* ruleError) {
        KlinaDisplayController* strongSelf = weakSelf;
        if (strongSelf == nil)
        {
            return;
        }
        if (list == nil)
        {
            strongSelf->state = "failed";
            strongSelf->lastError = "network sandbox rule list failed to compile";
            return;
        }
        [strongSelf->_contentController addContentRuleList:list];
        strongSelf->_rulesReady = true;
        [strongSelf startPendingLoad];
    }];
    return YES;
}

- (void)startPendingLoad
{
    if (_disposed || !_pendingLoad || !_rulesReady)
    {
        return;
    }
    _pendingLoad = false;
    state = "loading";
    _loadStarted = true;
    _loadStartedAt = SteadyNow();
    [self beginNavigation];
}

- (BOOL)loadArtifact:(const klina::display::DisplayArtifact&)artifact
               files:(const std::map<std::string, std::string>&)files
               error:(std::string&)error
{
    if (_webView == nil || _disposed)
    {
        error = "web display is not attached";
        return NO;
    }
    const bool glb_mode = _backendId == "glb";
    if (glb_mode && artifact.kind != "glb_asset")
    {
        error = "glb backend cannot host artifact kind " + artifact.kind;
        return NO;
    }
    if (!glb_mode && artifact.kind != "web_bundle"
        && artifact.kind != "svg_document")
    {
        error = "web display backend cannot host artifact kind "
            + artifact.kind;
        return NO;
    }
    _artifactFiles = files;
    _pendingArtifact = artifact;
    artifactId = artifact.artifact_id;
    _entry = artifact.entry;
    _pendingLoad = true;
    _loadStarted = false;
    ++_generation;
    // A new document gets a new evidence epoch: a late message from the
    // previous document can never be credited to this one.
    ++evidenceEpoch;
    _loadEpoch = evidenceEpoch;
    state = "loading";
    lastError.clear();
    frames = 0;
    loadMs = 0.0;
    firstFrameMs = 0.0;
    firstFrameSource.clear();
    firstFrameEvidence = "none";
    contentVerified = false;
    renderTelemetryAvailable = false;
    fps = 0.0f;
    frameP50 = 0.0f;
    frameP95 = 0.0f;
    droppedFrames = 0;
    // A new document has not laid out yet; the old CSS viewport belongs to the
    // previous page and must not be reported as this one's measurement.
    viewportWidth = 0;
    viewportHeight = 0;
    viewportDpr = 0.0;
    viewportMeasuredAt = 0.0;
    errorCount = 0;
    if (_rulesReady)
    {
        [self startPendingLoad];
    }
    return YES;
}

- (void)beginNavigation
{
    NSString* entry = Ns(_entry);
    NSString* encoded = [entry stringByAddingPercentEncodingWithAllowedCharacters:
                                  [NSCharacterSet URLPathAllowedCharacterSet]];
    NSString* urlText = nil;
    if (_backendId == "glb")
    {
        // The viewer is trusted vendored code; the model stays on the artifact
        // host and is still only served if the manifest verified it.
        NSString* model = [@"klina-display://artifact/"
            stringByAppendingString:(encoded ?: @"")];
        NSString* modelParam = [model
            stringByAddingPercentEncodingWithAllowedCharacters:
                [NSCharacterSet URLQueryAllowedCharacterSet]];
        urlText = [@"klina-display://vendor/glb/viewer.html?model="
            stringByAppendingString:(modelParam ?: @"")];
    }
    else
    {
        urlText = [@"klina-display://artifact/"
            stringByAppendingString:(encoded ?: @"")];
    }
    NSURL* url = [NSURL URLWithString:urlText];
    if (url == nil)
    {
        state = "failed";
        lastError = "artifact entry is not a valid URL";
        return;
    }
    NSURLRequest* request =
        [NSURLRequest requestWithURL:url
                         cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                     timeoutInterval:15.0];
    [_webView loadRequest:request];
}

- (void)resize:(klina::display::DisplaySize)size
{
    if (_webView == nil || _webView.superview == nil)
    {
        return;
    }
    const CGFloat dpr = size.dpr > 0.0f ? size.dpr : 1.0;
    const CGFloat width = size.width / dpr;
    const CGFloat height = size.height / dpr;
    NSRect bounds = _webView.superview.bounds;
    bounds.size.width = width;
    bounds.size.height = height;
    _webView.frame = bounds;
    NSString* script = [NSString stringWithFormat:
        @"window.__klinaHost&&window.__klinaHost.resize(%d,%d,%.3f);",
        size.width, size.height, size.dpr];
    [_webView evaluateJavaScript:script completionHandler:nil];
}

- (void)setVisible:(BOOL)show
{
    visible = (show != NO);
    if (_webView == nil)
    {
        return;
    }
    _webView.hidden = !show;
    NSWindow* window = _webView.window;
    if (show)
    {
        if (window != nil)
        {
            [window makeFirstResponder:_webView];
        }
        [_webView evaluateJavaScript:
            @"window.__klinaHost&&window.__klinaHost.visibility(true);"
                   completionHandler:nil];
        // The host probe starts only now: a hidden view may never paint.
        NSString* probe = [NSString stringWithFormat:
            @"window.__klinaHostProbeStart&&window.__klinaHostProbeStart(%llu);",
            static_cast<unsigned long long>(evidenceEpoch)];
        [_webView evaluateJavaScript:probe completionHandler:nil];
        [self resumeRendering];
    }
    else
    {
        [_webView evaluateJavaScript:
            @"window.__klinaHost&&window.__klinaHost.visibility(false);"
                   completionHandler:nil];
        [self pauseRendering];
        if (window != nil && window.firstResponder == _webView)
        {
            [window makeFirstResponder:window.contentView];
        }
    }
}

// Whether a first-frame measurement made right now would be honest. The host
// rAF probe cannot run while WebKit suspends rendering for an occluded,
// minimised or hidden window, so a missing frame in that state says nothing
// about the artifact. The gate must pause, not fail. `reason` is the exact
// state so the failure note (if the wait stays paused too long) can say why.
- (BOOL)windowVerifiableWithReason:(std::string&)reason
{
    if (!visible || _webView == nil || _webView.hidden)
    {
        reason = "view_hidden";
        return NO;
    }
    NSWindow* window = _webView.window;
    if (window == nil)
    {
        reason = "window_absent";
        return NO;
    }
    if (NSApp.isHidden)
    {
        reason = "app_hidden";
        return NO;
    }
    if (!window.isVisible)
    {
        reason = "window_hidden";
        return NO;
    }
    if (window.isMiniaturized)
    {
        reason = "window_minimized";
        return NO;
    }
    // Visible means at least part of the window is on screen. A window on a
    // hidden Space, behind a fullscreen app, or fully covered by another
    // window is not verifiable: WebKit pauses its rendering loop there.
    if ((window.occlusionState & NSWindowOcclusionStateVisible) == 0)
    {
        reason = "window_occluded";
        return NO;
    }
    reason = "visible";
    return YES;
}

- (std::uint64_t)beginEvidenceEpoch
{
    // Same loaded document, new turn: discard every earlier measurement and
    // arm one probe for the new epoch. No WebView and no resource is recreated.
    ++evidenceEpoch;
    firstFrameMs = 0.0;
    firstFrameSource.clear();
    firstFrameEvidence = "none";
    contentVerified = false;
    frames = 0;
    renderTelemetryAvailable = false;
    if (visible && _webView != nil)
    {
        NSString* probe = [NSString stringWithFormat:
            @"window.__klinaHostProbeStart&&window.__klinaHostProbeStart(%llu);",
            static_cast<unsigned long long>(evidenceEpoch)];
        [_webView evaluateJavaScript:probe completionHandler:nil];
    }
    return evidenceEpoch;
}

// Records one real OS input event that landed on the visible web view. The
// event monitor is process-local and sees only this application's events, so
// a page cannot forge a count and programmatic/synthetic dispatches (including
// __klinaHost.input) never reach it. A hidden candidate is excluded.
- (void)noteUserInput:(NSEvent*)event
{
    if (!visible || _disposed || _webView == nil || _webView.window == nil
        || event.window != _webView.window)
    {
        return;
    }
    const NSPoint local = [_webView convertPoint:event.locationInWindow
                                         fromView:nil];
    if (!NSPointInRect(local, _webView.bounds))
    {
        return;
    }
    if (userInputEvents < 1000000u)
    {
        ++userInputEvents;
    }
    lastUserInput =
        event.type == NSEventTypeScrollWheel ? "wheel" : "pointer";
}

- (void)setEscapeHandler:(std::function<bool()>)handler
{
    _escapeHandler = std::move(handler);
}

- (NSEvent*)escapeKeyEvent:(NSEvent*)event
{
    if (_disposed || event.keyCode != 53)
    {
        return event;
    }
    // Only a key over this display's own window may interrupt its turn.
    if (_webView == nil || event.window != _webView.window)
    {
        return event;
    }
    if (_escapeHandler && _escapeHandler())
    {
        return nil;
    }
    return event;
}

- (void)pauseRendering
{
    [_webView evaluateJavaScript:
        @"window.__klinaHost&&window.__klinaHost.pause();"
               completionHandler:nil];
}

- (void)resumeRendering
{
    [_webView evaluateJavaScript:
        @"window.__klinaHost&&window.__klinaHost.resume();"
               completionHandler:nil];
}

- (BOOL)sendInput:(const klina::display::DisplayInput&)input
           error:(std::string&)error
{
    if (_webView == nil || _disposed)
    {
        error = "web display is not attached";
        return NO;
    }
    if (state != "ready" && state != "visible" && state != "paused")
    {
        error = std::string("display is not ready (") + state + ")";
        return NO;
    }
    std::ostringstream script;
    script << "window.__klinaHost&&window.__klinaHost.input({"
           << "\"type\":\"" << klina::display::DisplayInputTypeName(input.type)
           << "\",\"x\":" << input.x << ",\"y\":" << input.y
           << ",\"button\":" << input.button
           << ",\"delta_x\":" << input.delta_x
           << ",\"delta_y\":" << input.delta_y
           << ",\"key\":\"" << JsonEscape(input.key) << "\"});";
    [_webView evaluateJavaScript:Ns(script.str()) completionHandler:nil];
    return YES;
}

- (BOOL)captureToPath:(NSString*)path error:(std::string&)error
{
    if (_webView == nil || _disposed)
    {
        error = "web display is not attached";
        return NO;
    }
    if (![NSThread isMainThread])
    {
        __block BOOL result = NO;
        __block std::string nested;
        dispatch_sync(dispatch_get_main_queue(), ^{
            result = [self captureToPath:path error:nested];
        });
        error = nested;
        return result;
    }
    WKSnapshotConfiguration* configuration =
        [[WKSnapshotConfiguration alloc] init];
    configuration.rect = _webView.bounds;
    const CGFloat dpr = _webView.window != nil
        ? _webView.window.backingScaleFactor
        : 1.0;
    // WKSnapshotConfiguration.snapshotWidth is in points; WebKit already
    // multiplies by the backing scale, so the PNG matches the framebuffer.
    configuration.snapshotWidth = @(_webView.bounds.size.width);
    __block NSImage* image = nil;
    __block NSError* snapshotError = nil;
    __block BOOL done = NO;
    [_webView takeSnapshotWithConfiguration:configuration
                          completionHandler:^(NSImage* snapshot,
                                              NSError* captureError) {
        image = snapshot;
        snapshotError = captureError;
        done = YES;
    }];
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:3.0];
    while (!done && [deadline timeIntervalSinceNow] > 0.0)
    {
        [[NSRunLoop currentRunLoop]
            runMode:NSDefaultRunLoopMode
            beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
    }
    if (!done)
    {
        error = "web snapshot timed out";
        return NO;
    }
    if (image == nil)
    {
        error = snapshotError != nil
            ? Std([snapshotError localizedDescription])
            : "web snapshot returned no image";
        return NO;
    }
    NSBitmapImageRep* bitmap =
        [NSBitmapImageRep imageRepWithData:[image TIFFRepresentation]];
    NSData* png = bitmap != nil
        ? [bitmap representationUsingType:NSBitmapImageFileTypePNG
                               properties:@{}]
        : nil;
    if (png == nil)
    {
        error = "web snapshot PNG encoding failed";
        return NO;
    }
    const BOOL written = [png writeToFile:path atomically:YES];
    if (!written)
    {
        error = "web snapshot could not be written";
        return NO;
    }
    chmod([path fileSystemRepresentation], 0600);
    return YES;
}

// Takes one snapshot of the visible view and upgrades the first-frame
// evidence only if it contains opaque, non-uniform content. The snapshot runs
// at a small width because the analysis downsamples to 64x64 anyway. Every
// step re-checks that the epoch is still current and the view still visible:
// a snapshot taken across a hide/activate boundary proves nothing.
- (void)verifyContentForEpoch:(std::uint64_t)epoch
{
    if (_webView == nil || _disposed || !visible)
    {
        return;
    }
    WKSnapshotConfiguration* configuration =
        [[WKSnapshotConfiguration alloc] init];
    configuration.rect = _webView.bounds;
    configuration.snapshotWidth = @(64);
    __block NSImage* image = nil;
    __block BOOL done = NO;
    [_webView takeSnapshotWithConfiguration:configuration
                          completionHandler:^(NSImage* snapshot,
                                              NSError* captureError) {
        (void)captureError;
        image = snapshot;
        done = YES;
    }];
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:1.0];
    while (!done && [deadline timeIntervalSinceNow] > 0.0)
    {
        [[NSRunLoop currentRunLoop]
            runMode:NSDefaultRunLoopMode
            beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
    }
    if (!done || epoch != evidenceEpoch || !visible || _disposed
        || _webView == nil)
    {
        return;
    }
    if (SnapshotHasVisibleContent(image))
    {
        contentVerified = true;
        firstFrameEvidence = "snapshot_content";
    }
}

- (void)cancelLoading
{
    ++_generation;
    _pendingLoad = false;
    [_webView stopLoading];
    state = "cancelled";
}

- (void)disposeBackend
{
    if (_disposed)
    {
        return;
    }
    _disposed = true;
    ++_generation;
    _pendingLoad = false;
    if (_inputMonitor != nil)
    {
        [NSEvent removeMonitor:_inputMonitor];
        _inputMonitor = nil;
    }
    if (_escapeMonitor != nil)
    {
        [NSEvent removeMonitor:_escapeMonitor];
        _escapeMonitor = nil;
    }
    _escapeHandler = nullptr;
    if (_webView != nil)
    {
        [_webView stopLoading];
        _webView.navigationDelegate = nil;
        _webView.UIDelegate = nil;
        NSWindow* window = _webView.window;
        if (window != nil && window.firstResponder == _webView)
        {
            [window makeFirstResponder:window.contentView];
        }
        [_webView removeFromSuperview];
        _webView = nil;
    }
    if (_contentController != nil)
    {
        [_contentController removeScriptMessageHandlerForName:@"klina"];
        [_contentController removeAllUserScripts];
        _contentController = nil;
    }
    _artifactFiles.clear();
    state = "disposed";
}

// --- WKNavigationDelegate -------------------------------------------------

- (void)webView:(WKWebView*)webView
    didFinishNavigation:(WKNavigation*)navigation
{
    if (webView != _webView || _disposed)
    {
        return;
    }
    loadMs = (SteadyNow() - _loadStartedAt) * 1000.0;
    if (firstFrameMs <= 0.0)
    {
        // Navigation finished, but the page has not measured a frame. Keep
        // the number as an upper bound and say so in first_frame_source.
        firstFrameMs = loadMs;
        firstFrameSource = "load_fallback";
    }
    state = visible ? "visible" : "ready";
    if (visible)
    {
        // Show() may have made the view visible before this navigation began,
        // in which case the probe call ran in the previous, blank JS context.
        // Arm it again now that the page's document-start script exists. The
        // epoch is the one this document was loaded under; the JS probe dedupes
        // repeat calls for the same epoch.
        NSString* probe = [NSString stringWithFormat:
            @"window.__klinaHostProbeStart&&window.__klinaHostProbeStart(%llu);",
            static_cast<unsigned long long>(evidenceEpoch)];
        [webView evaluateJavaScript:probe completionHandler:nil];
    }
    NSWindow* host = webView.window;
    if (host != nil)
    {
        const CGFloat dpr = host.backingScaleFactor > 0.0
            ? host.backingScaleFactor
            : 1.0;
        klina::display::DisplaySize size;
        size.width = static_cast<int>(webView.bounds.size.width * dpr);
        size.height = static_cast<int>(webView.bounds.size.height * dpr);
        size.dpr = static_cast<float>(dpr);
        [self resize:size];
    }
}

- (void)webView:(WKWebView*)webView
    didFailNavigation:(WKNavigation*)navigation
            withError:(NSError*)error
{
    if (webView != _webView || _disposed)
    {
        return;
    }
    state = "failed";
    lastError = Std([error localizedDescription]);
}

- (void)webView:(WKWebView*)webView
    didFailProvisionalNavigation:(WKNavigation*)navigation
                       withError:(NSError*)error
{
    if (webView != _webView || _disposed)
    {
        return;
    }
    state = "failed";
    lastError = Std([error localizedDescription]);
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView*)webView
{
    if (webView != _webView || _disposed)
    {
        return;
    }
    state = "crashed";
    lastError = "web content process terminated";
}

- (void)webView:(WKWebView*)webView
    decidePolicyForNavigationAction:(WKNavigationAction*)navigationAction
                    decisionHandler:
                        (void (^)(WKNavigationActionPolicy))decisionHandler
{
    NSURL* url = navigationAction.request.URL;
    const bool allowed = url != nil
        && [url.scheme isEqualToString:@"klina-display"]
        && ([url.host isEqualToString:@"artifact"]
            || [url.host isEqualToString:@"vendor"]);
    if (!allowed)
    {
        ++blockedNavigations;
    }
    decisionHandler(allowed ? WKNavigationActionPolicyAllow
                            : WKNavigationActionPolicyCancel);
}

// --- WKUIDelegate ---------------------------------------------------------

- (WKWebView*)webView:(WKWebView*)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration*)configuration
               forNavigationAction:(WKNavigationAction*)navigationAction
                    windowFeatures:(WKWindowFeatures*)windowFeatures
{
    ++blockedWindows;
    return nil;
}

- (void)webView:(WKWebView*)webView
    runJavaScriptAlertPanelWithMessage:(NSString*)message
                      initiatedByFrame:(WKFrameInfo*)frame
                     completionHandler:(void (^)(void))completionHandler
{
    // Native dialogs are not part of the display contract; a page must not be
    // able to block the desktop or impersonate a system prompt.
    ++blockedDialogs;
    completionHandler();
}

- (void)webView:(WKWebView*)webView
    runJavaScriptConfirmPanelWithMessage:(NSString*)message
                        initiatedByFrame:(WKFrameInfo*)frame
                       completionHandler:(void (^)(BOOL))completionHandler
{
    ++blockedDialogs;
    completionHandler(NO);
}

- (void)webView:(WKWebView*)webView
    runJavaScriptTextInputPanelWithPrompt:(NSString*)prompt
                              defaultText:(NSString*)defaultText
                         initiatedByFrame:(WKFrameInfo*)frame
                        completionHandler:
                            (void (^)(NSString*))completionHandler
{
    ++blockedDialogs;
    completionHandler(nil);
}

// --- WKScriptMessageHandler ----------------------------------------------

- (void)userContentController:(WKUserContentController*)controller
      didReceiveScriptMessage:(WKScriptMessage*)message
{
    if (_disposed || ![message.name isEqualToString:@"klina"])
    {
        return;
    }
    const double now = SteadyNow();
    if (now - _messageWindowStart > 1.0)
    {
        _messageWindowStart = now;
        _messageCount = 0;
    }
    if (++_messageCount > kMaxMessagesPerSecond)
    {
        return;
    }
    if (![message.body isKindOfClass:[NSDictionary class]])
    {
        return;
    }
    NSDictionary* body = (NSDictionary*)message.body;
    NSString* action = [body[@"action"] isKindOfClass:[NSString class]]
        ? body[@"action"]
        : @"";
    if ([action isEqualToString:@"ready"])
    {
        if (firstFrameMs <= 0.0)
        {
            firstFrameMs = loadMs;
            firstFrameSource = "load_fallback";
        }
        state = visible ? "visible" : "ready";
        return;
    }
    if ([action isEqualToString:@"viewport"])
    {
        const auto number = [&](NSString* key) -> double {
            id value = body[key];
            return [value isKindOfClass:[NSNumber class]]
                ? [value doubleValue] : 0.0;
        };
        const int width = static_cast<int>(
            std::clamp(number(@"width"), 0.0, 100000.0));
        const int height = static_cast<int>(
            std::clamp(number(@"height"), 0.0, 100000.0));
        const double dpr = std::clamp(number(@"dpr"), 0.0, 16.0);
        if (width <= 0 || height <= 0 || dpr <= 0.0)
        {
            return;
        }
        // A repeated identical report is still a fresh measurement from the
        // page's own layout; keep the newest timestamp so the context can say
        // when this value was last observed.
        if (width != viewportWidth || height != viewportHeight
            || dpr != viewportDpr)
        {
            viewportWidth = width;
            viewportHeight = height;
            viewportDpr = dpr;
        }
        viewportMeasuredAt = WallNow();
        return;
    }
    if ([action isEqualToString:@"host_first_frame"])
    {
        // Measured by the host's own rAF probe, independent of page code.
        // This is real evidence even when the page defines no telemetry.
        // A probe report is only valid for the epoch it was armed for; a late
        // report from an earlier turn carries its old epoch and is discarded.
        id reportedEpoch = body[@"epoch"];
        if (![reportedEpoch isKindOfClass:[NSNumber class]]
            || [reportedEpoch unsignedLongLongValue] != evidenceEpoch
            || !visible)
        {
            // A hidden or superseded view never contributes first-frame
            // evidence; the epoch match alone is not enough.
            return;
        }
        id reported = body[@"first_frame_ms"];
        const double ms = [reported isKindOfClass:[NSNumber class]]
            ? [reported doubleValue] : 0.0;
        if (firstFrameSource != "page" || firstFrameMs <= 0.0)
        {
            firstFrameMs = (ms > 0.0 && ms < 600000.0) ? ms : loadMs;
            firstFrameSource = "host_raf";
            // rAF scheduling on a loaded, visible, non-empty page is
            // render-scheduling evidence. It does not prove the frame was
            // composited; that distinction is recorded verbatim.
            firstFrameEvidence = "raf_scheduled";
        }
        id reportedFrames = body[@"frames"];
        const double count = [reportedFrames isKindOfClass:[NSNumber class]]
            ? [reportedFrames doubleValue] : 1.0;
        frames = std::max<std::uint64_t>(
            frames, static_cast<std::uint64_t>(std::max(1.0, count)));
        renderTelemetryAvailable = frames > 0;
        return;
    }
    if ([action isEqualToString:@"host_raf_settled"])
    {
        // The probe has now run for a handful of frames. Ask the host's own
        // snapshot machinery whether anything opaque was painted. A blank or
        // fully transparent document can schedule rAF indefinitely, so this
        // is the step that separates "the loop runs" from "content exists".
        id reportedEpoch = body[@"epoch"];
        if (![reportedEpoch isKindOfClass:[NSNumber class]]
            || [reportedEpoch unsignedLongLongValue] != evidenceEpoch
            || !visible || contentVerified
            || _contentSnapshotEpoch == evidenceEpoch)
        {
            return;
        }
        _contentSnapshotEpoch = evidenceEpoch;
        [self verifyContentForEpoch:evidenceEpoch];
        return;
    }
    if ([action isEqualToString:@"status"])
    {
        const auto number = [&](NSString* key, double fallback) {
            id value = body[key];
            return [value isKindOfClass:[NSNumber class]]
                ? [value doubleValue]
                : fallback;
        };
        fps = static_cast<float>(std::clamp(number(@"fps", fps), 0.0, 10000.0));
        frameP50 = static_cast<float>(
            std::clamp(number(@"frame_p50_ms", frameP50), 0.0, 60000.0));
        frameP95 = static_cast<float>(
            std::clamp(number(@"frame_p95_ms", frameP95), 0.0, 60000.0));
        frames = static_cast<std::uint64_t>(
            std::max<double>(0.0, number(@"frames", static_cast<double>(frames))));
        droppedFrames = static_cast<std::uint64_t>(
            std::max<double>(0.0, number(@"dropped_frames",
                                         static_cast<double>(droppedFrames))));
        renderTelemetryAvailable = frames > 0;
        const double reportedFirst = number(@"first_frame_ms", 0.0);
        // Page telemetry describes the document's own load. After a
        // reactivation the document is unchanged and this number belongs to
        // the previous turn, so it must not become the new turn's evidence.
        if (evidenceEpoch == _loadEpoch && visible
            && reportedFirst > 0.0 && reportedFirst < 600000.0)
        {
            firstFrameMs = reportedFirst;
            firstFrameSource = "page";
            firstFrameEvidence = "page_reported";
        }
        if ([body[@"parts"] isKindOfClass:[NSNumber class]])
        {
            const auto flag = [&](NSString* key) {
                id value = body[key];
                return [value isKindOfClass:[NSNumber class]]
                    && [value boolValue];
            };
            viewParts = static_cast<std::uint64_t>(
                std::clamp(number(@"parts", 0.0), 0.0, 100000.0));
            viewPartsVisible = static_cast<std::uint64_t>(
                std::clamp(number(@"parts_visible", 0.0), 0.0, 100000.0));
            viewWireframe = flag(@"wireframe");
            viewPlaying = flag(@"playing");
            viewStateReported = true;
        }
        return;
    }
    if ([action isEqualToString:@"context_lost"])
    {
        ++contextLosses;
        lastError = "webgl context lost";
        // The Display Host reloads a crashed instance at most
        // max_crash_reloads times; a page that keeps losing its context then
        // fails visibly instead of showing a dead canvas.
        state = "crashed";
        return;
    }
    if ([action isEqualToString:@"context_restored"])
    {
        // A restore that arrives before the host noticed the loss clears the
        // crash; after a reload the navigation's own "ready" report decides.
        if (state == "crashed" && lastError == "webgl context lost")
        {
            lastError.clear();
            state = visible ? "visible" : "ready";
        }
        return;
    }
    if ([action isEqualToString:@"error"])
    {
        id text = body[@"message"];
        if ([text isKindOfClass:[NSString class]])
        {
            if (errorCount < 1000000)
            {
                ++errorCount;
            }
            lastError = Std([(NSString*)text substringToIndex:
                std::min<NSUInteger>([(NSString*)text length], 512)]);
        }
        return;
    }
    if ([action isEqualToString:@"dismiss"])
    {
        dismissed = true;
        [self setVisible:NO];
        return;
    }
    // Every other action is ignored; there is no generic RPC surface.
    ++ignoredActions;
}

// --- WKURLSchemeHandler ---------------------------------------------------

- (NSData*)assetForURL:(NSURL*)url mime:(NSString**)mime
{
    NSString* host = url.host;
    NSString* rawPath = url.path;
    NSString* decoded = [rawPath stringByRemovingPercentEncoding];
    if (decoded == nil || decoded.length < 2 || ![decoded hasPrefix:@"/"])
    {
        return nil;
    }
    const std::string relative = Std([decoded substringFromIndex:1]);
    if (relative.find('\0') != std::string::npos)
    {
        return nil;
    }
    if ([host isEqualToString:@"vendor"])
    {
        std::string absolute;
        std::string error;
        if (!ResolveVendorFile(_vendorRoot, Ns(relative), absolute, error))
        {
            return nil;
        }
        std::string bytes;
        if (!ReadWholeFile(absolute, bytes, error))
        {
            return nil;
        }
        *mime = Ns(klina::display::ArtifactStore::MimeFor(relative));
        return [NSData dataWithBytes:bytes.data() length:bytes.size()];
    }
    if ([host isEqualToString:@"artifact"])
    {
        const auto found = _artifactFiles.find(relative);
        if (found == _artifactFiles.end())
        {
            return nil;
        }
        std::string bytes;
        std::string error;
        if (!ReadWholeFile(found->second, bytes, error))
        {
            return nil;
        }
        *mime = Ns(klina::display::ArtifactStore::MimeFor(relative));
        return [NSData dataWithBytes:bytes.data() length:bytes.size()];
    }
    return nil;
}

- (BOOL)respondTask:(id<WKURLSchemeTask>)task
               data:(NSData*)data
               mime:(NSString*)mime
             status:(NSInteger)status
{
    NSURLResponse* response = [[NSHTTPURLResponse alloc]
        initWithURL:task.request.URL
         statusCode:status
        HTTPVersion:@"HTTP/1.1"
       headerFields:@{
           @"Content-Type": mime ?: @"application/octet-stream",
           @"Content-Length": [NSString stringWithFormat:@"%lu",
                               (unsigned long)data.length],
           @"Cache-Control": @"no-store",
           @"Content-Security-Policy": kCsp,
           @"X-Content-Type-Options": @"nosniff",
           // Entry and vendor share one custom scheme but not one host, so
           // module and font fetches are cross-origin; the sandbox (not CORS)
           // is what keeps them local. The artifact is immutable and hashed.
           @"Access-Control-Allow-Origin": @"*",
       }];
    @try
    {
        [task didReceiveResponse:response];
        if (data.length > 0)
        {
            [task didReceiveData:data];
        }
        [task didFinish];
    }
    @catch (NSException* exception)
    {
        return NO;
    }
    return YES;
}

- (void)webView:(WKWebView*)webView
    startURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask
{
    NSString* mime = nil;
    NSData* data = [self assetForURL:urlSchemeTask.request.URL mime:&mime];
    if (getenv("KLINA_DISPLAY_TRACE") != nullptr)
    {
        fprintf(stderr, "klina-display %s -> %s (%lu bytes)\n",
                [urlSchemeTask.request.URL.absoluteString UTF8String] ?: "",
                data != nil ? "ok" : "miss",
                (unsigned long)data.length);
    }
    if (data == nil)
    {
        [self respondTask:urlSchemeTask
                     data:[NSData data]
                     mime:@"text/plain"
                   status:404];
        return;
    }
    [self respondTask:urlSchemeTask data:data mime:mime status:200];
}

- (void)webView:(WKWebView*)webView
    stopURLSchemeTask:(id<WKURLSchemeTask>)urlSchemeTask
{
    // Reads are synchronous and bounded; there is nothing to cancel.
}

@end

// ---------------------------------------------------------------------------
// C++ backend adapter
// ---------------------------------------------------------------------------
namespace klina::display
{
namespace
{

// One declaration for the backend and its factory, so selection can read
// capabilities without constructing a WebView.
DisplayCapabilities WebCaps(const std::string& id)
{
    DisplayCapabilities caps;
    caps.backend = id;
    caps.version = "1.0";
    // The GLB viewer is the same sandboxed WebView, but it only accepts vetted
    // model assets; it never pretends to be a generic web backend.
    caps.input_formats = id == "glb" ? std::vector<std::string>{"glb_asset"}
                                     : std::vector<std::string>{"web_bundle",
                                                                "svg_document"};
    caps.render_apis = id == "glb"
        ? std::vector<std::string>{"webgl2", "webgl1"}
        : std::vector<std::string>{"webgl2", "webgl1", "canvas2d"};
    caps.interactive = true;
    caps.free_camera = true;
    caps.animation = true;
    caps.capture = true;
    caps.transparent_background = true;
    caps.offline_render = false;
    // The "canvas" id is the lightweight 2D path and says so; a Three.js
    // bundle can still be published to it, but the planner sees the marking.
    caps.screen_space_2d = id == "canvas";
    caps.cpu_budget_mb = 512;
    caps.gpu_budget_mb = 1024;
    caps.memory_budget_mb = 1024;
    caps.isolation = "wkwebview-content-process";
    caps.security_level = "sandboxed";
    caps.platform = "macos";
    return caps;
}

class WebDisplayBackend final : public IDisplayBackend
{
public:
    explicit WebDisplayBackend(std::string backend_id)
        : m_BackendId(std::move(backend_id))
    {
    }

    ~WebDisplayBackend() override
    {
        if (m_Controller != nil)
        {
            [m_Controller disposeBackend];
            m_Controller = nil;
        }
    }

    DisplayCapabilities Capabilities() const override
    {
        return WebCaps(m_BackendId);
    }

    bool Create(const DisplayContext& context, std::string& error) override
    {
        if (context.native_window == nullptr)
        {
            error = "web display needs a GLFW window handle";
            return false;
        }
        GLFWwindow* window = static_cast<GLFWwindow*>(context.native_window);
        NSWindow* cocoa = glfwGetCocoaWindow(window);
        if (cocoa == nil)
        {
            error = "GLFW window has no Cocoa NSWindow";
            return false;
        }
        m_Controller = [[KlinaDisplayController alloc] init];
        m_Size = context.size;
        m_Files = context.verified_files;
        return [m_Controller attachToWindow:cocoa
                                       size:context.size
                                 vendorRoot:Ns(context.vendor_root)
                                 instanceId:Ns(context.instance_id)
                                  backendId:Ns(m_BackendId)
                                      error:error];
    }

    bool Load(const DisplayArtifact& artifact, std::string& error) override
    {
        if (m_Controller == nil)
        {
            error = "web display is not attached";
            return false;
        }
        // The controller may serve only files the ArtifactStore verified. A
        // manifest path missing from the verified map is a hard error, not a
        // silent 404: the manifest and the filesystem disagree.
        std::map<std::string, std::string> files;
        for (const DisplayArtifactFile& file : artifact.files)
        {
            const auto found = m_Files.find(file.path);
            if (found == m_Files.end())
            {
                error = "artifact file was not verified by the store: "
                    + file.path;
                return false;
            }
            files[file.path] = found->second;
        }
        return [m_Controller loadArtifact:artifact files:files error:error];
    }

    void Resize(DisplaySize size) override
    {
        m_Size = size;
        if (m_Controller != nil)
        {
            [m_Controller resize:size];
        }
    }

    void SetVisible(bool visible) override
    {
        if (m_Controller != nil)
        {
            [m_Controller setVisible:visible ? YES : NO];
        }
    }

    void SetEscapeHandler(std::function<bool()> handler) override
    {
        if (m_Controller != nil)
        {
            [m_Controller setEscapeHandler:std::move(handler)];
        }
    }

    std::uint64_t BeginEvidenceEpoch() override
    {
        if (m_Controller == nil)
        {
            return 0;
        }
        return [m_Controller beginEvidenceEpoch];
    }

    void Pause() override
    {
        if (m_Controller != nil)
        {
            [m_Controller pauseRendering];
        }
    }

    void Resume() override
    {
        if (m_Controller != nil)
        {
            [m_Controller resumeRendering];
        }
    }

    bool Input(const DisplayInput& input) override
    {
        if (m_Controller == nil)
        {
            return false;
        }
        std::string error;
        return [m_Controller sendInput:input error:error] == YES;
    }

    bool Capture(const std::string& path, std::string& error) override
    {
        if (m_Controller == nil)
        {
            error = "web display is not attached";
            return false;
        }
        return [m_Controller captureToPath:Ns(path) error:error];
    }

    DisplayStatus Status() const override
    {
        DisplayStatus status;
        status.backend = m_BackendId;
        status.visible = m_Size.width > 0;
        if (m_Controller != nil)
        {
            status.state = m_Controller->state;
            status.error = m_Controller->lastError;
            status.artifact_id = m_Controller->artifactId;
            status.frames = m_Controller->frames;
            status.load_ms = m_Controller->loadMs;
            status.first_frame_ms = m_Controller->firstFrameMs;
            status.first_frame_source = m_Controller->firstFrameSource;
            status.first_frame_evidence = m_Controller->firstFrameEvidence;
            status.content_verified = m_Controller->contentVerified;
            status.evidence_epoch = m_Controller->evidenceEpoch;
            status.user_input_events = m_Controller->userInputEvents;
            status.last_user_input = m_Controller->lastUserInput;
            status.render_telemetry_available =
                m_Controller->renderTelemetryAvailable;
            status.fps = m_Controller->fps;
            status.frame_p50_ms = m_Controller->frameP50;
            status.frame_p95_ms = m_Controller->frameP95;
            status.dropped_frames = m_Controller->droppedFrames;
            status.context_losses = m_Controller->contextLosses;
            status.viewport_width = m_Controller->viewportWidth;
            status.viewport_height = m_Controller->viewportHeight;
            status.viewport_dpr = m_Controller->viewportDpr;
            status.viewport_measured_at = m_Controller->viewportMeasuredAt;
            status.error_count = m_Controller->errorCount;
            status.last_error = m_Controller->lastError;
            if (status.viewport_width > 0 && status.viewport_height > 0)
            {
                status.viewport_source = "wkwebview_js";
            }
            // WKWebView exposes no public API that counts live WebGL
            // contexts, so gpu_context stays empty (reported as unavailable).
            status.visible = m_Controller->visible;
            status.dismissed = m_Controller->dismissed;
            status.window_verifiable =
                [m_Controller windowVerifiableWithReason:
                    status.visibility_reason];
            status.details_json = "{\"web_content_process\":true"
                ",\"ignored_actions\":" + std::to_string(
                    m_Controller->ignoredActions)
                + ",\"blocked_navigations\":" + std::to_string(
                    m_Controller->blockedNavigations)
                + ",\"blocked_dialogs\":" + std::to_string(
                    m_Controller->blockedDialogs)
                + ",\"blocked_windows\":" + std::to_string(
                    m_Controller->blockedWindows)
                + (m_Controller->viewStateReported
                       ? ",\"view_parts\":" + std::to_string(
                             m_Controller->viewParts)
                           + ",\"view_parts_visible\":" + std::to_string(
                               m_Controller->viewPartsVisible)
                           + ",\"view_wireframe\":"
                           + (m_Controller->viewWireframe ? "true" : "false")
                           + ",\"view_playing\":"
                           + (m_Controller->viewPlaying ? "true" : "false")
                       : std::string())
                + "}";
        }
        else
        {
            status.state = "created";
            status.window_verifiable = false;
            status.visibility_reason = "not_created";
        }
        return status;
    }

    void Cancel() override
    {
        if (m_Controller != nil)
        {
            [m_Controller cancelLoading];
        }
    }

    void Dispose() override
    {
        if (m_Controller != nil)
        {
            [m_Controller disposeBackend];
            m_Controller = nil;
        }
    }

private:
    std::string m_BackendId;
    __strong KlinaDisplayController* m_Controller = nil;
    std::map<std::string, std::string> m_Files;
    DisplaySize m_Size;
};

class WebFactory final : public IBackendFactory
{
public:
    explicit WebFactory(std::string id) : m_Id(std::move(id)) {}
    std::string Id() const override { return m_Id; }
    DisplayCapabilities Capabilities() const override { return WebCaps(m_Id); }
    std::unique_ptr<IDisplayBackend> Create() const override
    {
        return std::make_unique<WebDisplayBackend>(m_Id);
    }

private:
    std::string m_Id;
};

} // namespace

std::unique_ptr<IBackendFactory> MakeWebBackendFactory(
    const std::string& backend_id)
{
    return std::make_unique<WebFactory>(backend_id);
}

std::string DefaultDisplayVendorRoot()
{
#ifdef KLINA_DISPLAY_VENDOR_DIR
    return KLINA_DISPLAY_VENDOR_DIR;
#else
    return std::string();
#endif
}

void DisplayWithAutoreleasePool(const std::function<void()>& body)
{
    @autoreleasepool
    {
        body();
    }
}

void DisplayPumpRunLoop(double seconds)
{
    if (seconds <= 0.0)
    {
        return;
    }
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while ([deadline timeIntervalSinceNow] > 0.0)
    {
        @autoreleasepool
        {
            [[NSRunLoop currentRunLoop]
                runMode:NSDefaultRunLoopMode
                beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
        }
    }
}

} // namespace klina::display
