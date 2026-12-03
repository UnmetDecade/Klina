// Target-environment Display lifecycle harness.
//
// It drives the real WKWebView backend through load -> show -> dispose cycles
// and reports process RSS, live display resources, staging directories and
// the GPU/context facts the platform can actually observe. A hidden GLFW
// window is used so the harness does not flash over the user's desktop; that
// also means it does not attempt to prove a first frame, and the report says
// so instead of borrowing the desktop gate's evidence.
//
// Usage:
//   KLINA_DISPLAY_CYCLE_CYCLES=100 \
//   KLINA_DISPLAY_CYCLE_REPORT=/tmp/klina-display-cycle.json \
//   ./build-super/assistant/display_cycle

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include <mach/mach.h>

#include "engine/Window/Window.h"
#include "frontend/display/ArtifactStore.h"
#include "frontend/display/DisplayBackend.h"
#include "frontend/display/DisplayHost.h"
#include "frontend/display/WebDisplayBackend.h"
#include "klina/artifacts/Sha256.h"

namespace fs = std::filesystem;

namespace
{

using klina::display::ArtifactStore;
using klina::display::BackendRegistry;
using klina::display::DisplayArtifact;
using klina::display::DisplayArtifactFile;
using klina::display::DisplayHost;
using klina::display::DisplayLifecycleKind;
using klina::display::DisplayLimits;

std::uint64_t ResidentBytes()
{
    mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
    {
        return 0;
    }
    return info.resident_size;
}

int EnvironmentInt(const char* name, int fallback)
{
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0')
    {
        return fallback;
    }
    char* end = nullptr;
    const long parsed = std::strtol(value, &end, 10);
    if (end == value || parsed <= 0 || parsed > 10000)
    {
        return fallback;
    }
    return static_cast<int>(parsed);
}

fs::path RootDirectory()
{
    if (const char* configured = std::getenv("KLINA_DISPLAY_ROOT"))
    {
        if (*configured != '\0')
        {
            return fs::path(configured) / ".cycle-check";
        }
    }
    if (const char* runtime = std::getenv("KLINA_RUNTIME_DIR"))
    {
        if (*runtime != '\0')
        {
            return fs::path(runtime) / "display-cycle";
        }
    }
    return fs::temp_directory_path() / "klina-display-cycle";
}

std::string CycleHtml()
{
    // A real WebGL context and a short render loop: the point is to make the
    // backend allocate its renderer resources, not to validate a picture.
    return R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><style>
html,body{margin:0;height:100%;background:#081018}
canvas{display:block;width:100%;height:100%}
</style></head><body><canvas id="stage"></canvas><script>
const canvas = document.getElementById('stage');
const gl = canvas.getContext('webgl2') || canvas.getContext('webgl');
let frame = 0;
function draw() {
  frame++;
  if (gl) {
    gl.viewport(0, 0, canvas.width, canvas.height);
    gl.clearColor(0.03, 0.06, 0.1, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
  }
  requestAnimationFrame(draw);
}
requestAnimationFrame(draw);
</script></body></html>
)HTML";
}

std::size_t CountStaging(const fs::path& root)
{
    std::size_t entries = 0;
    std::error_code ignored;
    const fs::path staging = root / ".staging";
    if (fs::is_directory(staging, ignored))
    {
        for (const auto& entry : fs::directory_iterator(staging, ignored))
        {
            (void)entry;
            ++entries;
        }
    }
    const fs::path parent = root.parent_path();
    if (!parent.empty() && fs::is_directory(parent, ignored))
    {
        for (const auto& entry : fs::directory_iterator(parent, ignored))
        {
            const std::string name = entry.path().filename().string();
            if (name.rfind(".publish-", 0) == 0)
            {
                ++entries;
            }
        }
    }
    return entries;
}

struct LifecycleTotals
{
    std::uint64_t created = 0;
    std::uint64_t loaded = 0;
    std::uint64_t activated = 0;
    std::uint64_t disposed = 0;
    std::uint64_t failed = 0;
    std::uint64_t reloaded = 0;
};

void Drain(DisplayHost& host, LifecycleTotals& totals)
{
    for (const auto& event : host.TakeLifecycleEvents())
    {
        switch (event.kind)
        {
        case DisplayLifecycleKind::Created: ++totals.created; break;
        case DisplayLifecycleKind::Loaded: ++totals.loaded; break;
        case DisplayLifecycleKind::Activated: ++totals.activated; break;
        case DisplayLifecycleKind::Disposed: ++totals.disposed; break;
        case DisplayLifecycleKind::Failed: ++totals.failed; break;
        case DisplayLifecycleKind::Reloaded: ++totals.reloaded; break;
        case DisplayLifecycleKind::Retired:
        case DisplayLifecycleKind::Paused:
        case DisplayLifecycleKind::Resumed:
            break;
        }
    }
}

DisplayArtifact WriteArtifact(const fs::path& root)
{
    const std::string body = CycleHtml();
    const fs::path directory = root / "dcyclecheck";
    std::error_code ignored;
    fs::create_directories(directory, ignored);
    {
        std::ofstream file(directory / "index.html",
                           std::ios::binary | std::ios::trunc);
        file.write(body.data(), static_cast<std::streamsize>(body.size()));
    }
    DisplayArtifact artifact;
    artifact.kind = "web_bundle";
    artifact.backend = "web";
    artifact.version = "1.0";
    artifact.artifact_id = "dcyclecheck";
    artifact.entry = "index.html";
    DisplayArtifactFile file;
    file.path = "index.html";
    file.bytes = body.size();
    file.sha256 = klina::artifacts::Sha256Hex(body);
    artifact.files.push_back(file);
    return artifact;
}

std::string JsonReport(
    int cycles, int warmup, std::uint64_t baseline_rss,
    std::uint64_t final_rss, std::uint64_t threshold,
    std::size_t staging_before, std::size_t staging_after,
    const klina::display::DisplayResourceUsage& usage,
    const LifecycleTotals& totals, int failures)
{
    const std::uint64_t growth =
        final_rss > baseline_rss ? final_rss - baseline_rss : 0;
    const bool rss_pass = growth <= threshold;
    const bool instances_pass = usage.instances == 0
        && usage.backends == 0 && usage.foreground == 0
        && usage.artifact_bytes == 0;
    const bool staging_pass = staging_after == staging_before;
    const std::uint64_t total_cycles =
        static_cast<std::uint64_t>(cycles + warmup);
    const bool lifecycle_pass = totals.created == total_cycles
        && totals.loaded == total_cycles
        && totals.disposed == total_cycles
        && usage.lifecycle_events_dropped == 0;
    const bool pass = rss_pass && instances_pass && staging_pass
        && lifecycle_pass && failures == 0
        && usage.failed_total == 0;
    std::ostringstream out;
    out << "{"
        << "\"schema\":\"klina.display-cycle.v1\","
        << "\"backend\":\"web\","
        << "\"cycles\":" << cycles << ","
        << "\"warmup\":" << warmup << ","
        << "\"total_cycles\":" << cycles + warmup << ","
        << "\"window_visible\":false,"
        << "\"load_strategy\":\"Show() then one 200 ms run-loop turn per "
           "cycle; first-frame proof is not attempted on a hidden window\","
        << "\"rss_bytes_baseline\":" << baseline_rss << ","
        << "\"rss_bytes_final\":" << final_rss << ","
        << "\"growth_bytes\":" << growth << ","
        << "\"threshold_bytes\":" << threshold << ","
        << "\"rss_pass\":" << (rss_pass ? "true" : "false") << ","
        << "\"instances\":{\"after\":" << usage.instances
        << ",\"active\":" << usage.active
        << ",\"prepared\":" << usage.prepared
        << ",\"retired\":" << usage.retired
        << ",\"foreground\":" << usage.foreground
        << ",\"backends\":" << usage.backends
        << ",\"artifact_bytes\":" << usage.artifact_bytes
        << ",\"peak\":" << usage.peak_instances
        << ",\"pass\":" << (instances_pass ? "true" : "false") << "},"
        << "\"temp_resources\":{\"staging_entries_baseline\":"
        << staging_before << ",\"staging_entries_after\":" << staging_after
        << ",\"pass\":" << (staging_pass ? "true" : "false") << "},"
        << "\"gpu_context\":{\"available\":false,"
           "\"reason\":\"WKWebView exposes no public live-WebGL-context "
           "counter; context loss events are observable\","
           "\"webgl_probe\":\"not-measured\","
           "\"webgl_probe_reason\":\"a hidden WKWebView does not report the "
           "page's getContext() result back to the host, so this run proves "
           "renderer-process lifecycle and reclaim, not GPU allocation\","
           "\"context_losses\":" << usage.context_losses_total << "},"
        << "\"lifecycle\":{\"created\":" << totals.created
        << ",\"loaded\":" << totals.loaded
        << ",\"activated\":" << totals.activated
        << ",\"disposed\":" << totals.disposed
        << ",\"failed\":" << totals.failed
        << ",\"reloaded\":" << totals.reloaded
        << ",\"dropped\":" << usage.lifecycle_events_dropped
        << ",\"pass\":" << (lifecycle_pass ? "true" : "false") << "},"
        << "\"failures\":" << failures << ","
        << "\"pass\":" << (pass ? "true" : "false")
        << "}";
    return out.str();
}

} // namespace

int main()
{
    const int cycles = EnvironmentInt("KLINA_DISPLAY_CYCLE_CYCLES", 100);
    const int warmup = std::min(10, cycles / 10);
    const fs::path root = RootDirectory();
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root, ignored);
    const std::size_t staging_before = CountStaging(root);

    Window window(640, 360, "Klina display cycle", false, 0, false);
    BackendRegistry registry;
    registry.Register(klina::display::MakeWebBackendFactory("web"));

    DisplayLimits limits;
    limits.max_instances = 3;
    limits.load_timeout_seconds = 5.0;
    limits.max_crash_reloads = 1;
    ArtifactStore store(root.string(), limits);
    DisplayHost host(registry, store, limits,
                     klina::display::DefaultDisplayVendorRoot());
    const DisplayArtifact artifact = WriteArtifact(root);

    LifecycleTotals totals;
    int failures = 0;
    std::uint64_t baseline_rss = 0;
    const auto run_cycle = [&]() {
        klina::display::DisplayWithAutoreleasePool([&]() {
            std::string error;
            const std::string id = host.Show(
                artifact, "cycle-check", window.GetNativeHandle(),
                {640, 360}, error);
            if (id.empty())
            {
                ++failures;
                Drain(host, totals);
                return;
            }
            klina::display::DisplayPumpRunLoop(0.2);
            host.Poll(window.GetTime());
            host.Dispose(id);
            Drain(host, totals);
        });
    };

    for (int index = 0; index < warmup; ++index)
    {
        run_cycle();
    }
    // Let WebKit finish the work it queued before measuring the baseline.
    klina::display::DisplayPumpRunLoop(1.0);
    host.Poll(window.GetTime());
    Drain(host, totals);
    baseline_rss = ResidentBytes();

    for (int index = warmup; index < warmup + cycles; ++index)
    {
        run_cycle();
    }
    // Settle window: give WebKit and the system a chance to reclaim caches.
    for (int index = 0; index < 60; ++index)
    {
        klina::display::DisplayPumpRunLoop(0.05);
        host.Poll(window.GetTime());
        Drain(host, totals);
    }

    const std::uint64_t final_rss = ResidentBytes();
    const std::uint64_t threshold = std::max<std::uint64_t>(
        64ull * 1024ull * 1024ull,
        static_cast<std::uint64_t>(baseline_rss * 0.15));
    const auto usage = host.Resources();
    const std::size_t staging_after = CountStaging(root);
    const std::string report = JsonReport(
        cycles, warmup, baseline_rss, final_rss, threshold,
        staging_before, staging_after, usage, totals, failures);

    const char* configured = std::getenv("KLINA_DISPLAY_CYCLE_REPORT");
    fs::path report_path = configured != nullptr && *configured != '\0'
        ? fs::path(configured)
        : root / "display-cycle-report.json";
    {
        std::ofstream file(report_path, std::ios::trunc);
        file << report << '\n';
    }
    std::cout << report << std::endl;

    host.DisposeAll();
    fs::remove_all(root, ignored);
    const bool pass = report.find("\"pass\":true}") != std::string::npos;
    return pass ? 0 : 1;
}
