#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "klina/artifacts/ArtifactTypes.h"

// Display Host contracts. The host unifies lifecycle, input routing, sizing,
// capture and security; it deliberately does NOT unify scene formats. A
// backend keeps whatever internal representation it needs (Three.js scene,
// SVG document, KHSE compiled scene) and only implements this contract.

namespace klina::display
{

enum class DisplayState
{
    Created,
    Loading,
    Ready,
    Visible,
    Paused,
    Disposing,
    Disposed,
    Failed,
    Cancelled,
    Crashed,
    ResourceLimited,
};

const char* DisplayStateName(DisplayState state);

struct DisplaySize
{
    int width = 1280;   // framebuffer pixels
    int height = 720;
    float dpr = 1.0f;
};

enum class DisplayInputType
{
    PointerDown,
    PointerMove,
    PointerUp,
    Wheel,
    KeyDown,
    KeyUp,
};

const char* DisplayInputTypeName(DisplayInputType type);

// Input the host routes to one display instance. Coordinates are CSS pixels
// inside the display surface (the same space the page uses), so a backend that
// owns a web view and a backend that owns a native scene can share one event
// vocabulary without either one learning the other's coordinate system.
struct DisplayInput
{
    DisplayInputType type = DisplayInputType::PointerMove;
    double x = 0.0;
    double y = 0.0;
    int button = 0;          // 0 left, 1 middle, 2 right
    double delta_x = 0.0;    // wheel only
    double delta_y = 0.0;
    std::string key;         // keydown/keyup only, e.g. "Escape"
};

struct DisplayCapabilities
{
    std::string backend;          // stable id: threejs | web | native_opengl ...
    std::string version;
    std::vector<std::string> input_formats;  // web_bundle, svg_document, ...
    std::vector<std::string> render_apis;    // webgl2, webgpu, opengl, none
    bool interactive = false;
    bool free_camera = false;
    bool animation = false;
    bool capture = false;
    bool transparent_background = false;
    bool offline_render = false;
    // Screen-space content that must never be described as a rotatable 3D
    // scene. The backend declares it; the planner reads it.
    bool screen_space_2d = false;
    std::size_t cpu_budget_mb = 512;
    std::size_t gpu_budget_mb = 0;
    std::size_t memory_budget_mb = 512;
    std::string isolation;        // e.g. "wkwebview-content-process"
    std::string security_level;   // e.g. "sandboxed", "trusted-native"
    std::string platform;         // "macos", "headless"
};

// Artifact manifests are verified by the shared klina_artifacts module so the
// DisplayHost and the daemon's read-only Visual Project service cannot drift
// apart. These aliases keep the display vocabulary while sharing one parser.
using DisplayArtifactFile = ::klina::artifacts::ArtifactFile;
using DisplayArtifact = ::klina::artifacts::Artifact;
using DisplayArtifactParseResult = ::klina::artifacts::ParseResult;
using ::klina::artifacts::DefaultDisplayRoot;
using ::klina::artifacts::IsSafeArtifactId;
using ::klina::artifacts::IsSafeRelativePath;
using ::klina::artifacts::ParseArtifactManifest;

// Parses the manifest object the brain publishes. Structural checks only:
// sizes, path shape and required fields. File existence/hash is ArtifactStore's
// job because it owns the root directory.
inline DisplayArtifactParseResult ParseDisplayArtifact(
    const std::string& manifest, std::size_t max_manifest_bytes,
    std::size_t max_files, std::uint64_t max_total_bytes)
{
    return ::klina::artifacts::ParseArtifactManifest(manifest, max_manifest_bytes, max_files,
                                 max_total_bytes);
}

struct DisplayStatus
{
    std::string instance_id;
    std::string task_id;
    std::string backend;          // backend that actually renders
    std::string requested_backend;
    std::string state;            // DisplayStateName
    std::string error;            // last failure, empty when healthy
    std::string artifact_id;
    std::string artifact_version;
    // "active" | "prepared" | "retired": one visible version, one hidden
    // candidate, and the replaced version inside its stability window.
    std::string instance_role;
    // How the active version reached the screen. Empty before activation.
    //   page_first_frame        the page measured a real rendered frame
    //   host_first_frame        the host rAF probe measured a rendered frame
    //   backend_ready_fallback  no measured frame; readiness only
    //   immediate_show          compatibility Show(), which does not await
    //                           readiness (never reported as a real first frame)
    std::string switch_basis;
    // True only for page_first_frame/host_first_frame with frames > 0.
    bool real_first_frame = false;
    // True when the requested backend was unavailable and the host picked a
    // different backend that declares the artifact kind. The reason names both
    // sides; a fallback is never silent and never changes the artifact's kind.
    bool fallback = false;
    std::string fallback_reason;
    bool visible = false;
    // True when the backend's window can currently produce honest first-frame
    // evidence: on screen, not minimized, app and view not hidden. Backends
    // whose evidence does not depend on window visibility keep the default
    // true. While this is false the visual gate pauses its first-frame
    // deadline instead of counting an occluded window as a failed render.
    bool window_verifiable = true;
    // "visible" | "window_occluded" | "window_minimized" | "window_hidden" |
    // "view_hidden" | "window_absent" | "app_hidden" | "not_created"; empty
    // when the backend does not report window visibility.
    std::string visibility_reason;
    // The content itself asked to be dismissed (Esc inside the page, a close
    // affordance). The host decides what that means; it never lets a page
    // close another instance or the application.
    bool dismissed = false;
    std::uint64_t frames = 0;
    double load_ms = 0.0;
    // first_frame_ms is only meaningful when first_frame_source says how it
    // was obtained: "page" (the page measured it), "host_raf" (the host's own
    // requestAnimationFrame probe), "load_fallback" (the navigation finished;
    // not a real first-frame sample) or "" (none).
    double first_frame_ms = 0.0;
    std::string first_frame_source;
    // How strong the first-frame evidence is, kept separate from the source:
    //   none             no measurement
    //   raf_scheduled    two consecutive host rAF callbacks on a loaded,
    //                    visible, non-zero viewport. This proves the render
    //                    loop is running; it does not prove pixels were
    //                    composited.
    //   snapshot_content the host also captured the view's rendered snapshot
    //                    and found non-uniform, opaque content. Stronger than
    //                    rAF, still not proof the user saw it.
    //   page_reported    the page's own first-frame telemetry (enhancement).
    // A true on-screen presentation proof is not available to the host on
    // WKWebView; the gate requires the strongest available level and never
    // upgrades it in words.
    std::string first_frame_evidence;
    // True only after the host's own snapshot probe found opaque, non-uniform
    // content in the current evidence epoch. A blank or fully transparent
    // document can schedule animation frames without painting anything; the
    // web gate does not open on raf_scheduled alone. An artifact that paints
    // one uniform colour is indistinguishable from an empty draw here, so it
    // does not verify either.
    bool content_verified = false;
    // Increments for every fresh measurement request (new load or same-artifact
    // reactivation). Evidence from an older epoch can never satisfy a newer
    // turn: the host probe stamps each report with the epoch it was started for.
    std::uint64_t evidence_epoch = 0;
    // Real user input the host itself observed on the visible display surface
    // (pointer down / scroll wheel inside the web view). This is not a page
    // claim and not the manifest's advertised `interaction.controls`: it
    // counts only when an OS event actually landed on the artifact. The last
    // kind is "pointer", "wheel" or empty when nothing was seen yet.
    std::uint64_t user_input_events = 0;
    std::string last_user_input;
    // Frame counters come from an optional page status probe. Without that
    // probe frames/fps/p50/p95 are unavailable, not zero.
    bool render_telemetry_available = false;
    float fps = 0.0f;
    float frame_p50_ms = 0.0f;
    float frame_p95_ms = 0.0f;
    std::uint64_t dropped_frames = 0;
    // WebGL context losses observed from the page. A loss is reported so the
    // host can reload once; this counter is evidence, not a recovery claim.
    std::uint64_t context_losses = 0;
    // The context API the backend can actually observe ("webgl2", "webgl1").
    // Empty means the platform exposes no reliable GPU/context counter; the
    // report then says unavailable instead of inventing a number.
    std::string gpu_context;
    // CSS viewport measured inside the page. Zero width/height means the page
    // has not reported one yet; callers must fall back to native bounds and
    // label the source instead of presenting zero as a real size.
    int viewport_width = 0;
    int viewport_height = 0;
    double viewport_dpr = 0.0;
    // Unix seconds of the last CSS viewport report. Kept separate from the
    // context heartbeat: a repeated identical report does not reset it unless
    // the page actually re-measured.
    double viewport_measured_at = 0.0;
    std::string viewport_source;  // "wkwebview_js" or empty
    // Page-reported script errors for the current document. A bounded counter
    // and the last sanitized message are facts the next turn may read; they
    // are evidence only and never trigger an automatic screenshot.
    std::uint64_t error_count = 0;
    std::string last_error;
    std::string details_json;     // backend-defined, bounded

    // Deterministic JSON for MCP/IPC/status dumps.
    std::string ToJson() const;
};

struct DisplayLimits
{
    // One visible version, one hidden candidate, and the replaced version
    // during its stability window may all exist at once.
    std::size_t max_instances = 3;
    std::size_t max_foreground = 1;
    std::size_t max_manifest_bytes = 32u * 1024u;
    std::size_t max_files = 64;
    std::uint64_t max_artifact_bytes = 8u * 1024u * 1024u;
    std::uint64_t max_file_bytes = 4u * 1024u * 1024u;
    double load_timeout_seconds = 20.0;
    int max_crash_reloads = 1;
    // A replaced version is released only after the new one has stayed up
    // this long. A crash inside the window rolls back to the old version.
    double stability_seconds = 2.0;
    // While the new version has not yet produced a measured, content-verified
    // first frame, the version it replaced is kept alive (past the normal
    // stability window) so a failure can restore it. The cap bounds how long
    // that extra copy may live; it sits beyond the output gate's first-frame
    // deadline so the gate can fail while the old picture is still available.
    double first_frame_hold_seconds = 24.0;
};

} // namespace klina::display
