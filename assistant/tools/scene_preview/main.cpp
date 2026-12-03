// Renders one KHSE Scene Document 1.0 to a BMP without running the assistant.
// This is the visual harness for the scene layer: the same Validate ->
// Compile -> Prepare pipeline the desktop runs, one frame out, and the
// renderer stays a pure function of the document and time.
//
// Usage:
//   scene_preview <document.json> [out.bmp] [--time=2.5]
//                 [--width=1280] [--height=720]
//                 [--font=noto-sans-cjk-sc|wqy-micro-hei|ark-pixel]
//                 [--think] [--listen] [--no-animation]
//                 [--frame=out.jpg [--frame-max=1280] [--frame-quality=72]]
//                 [--frame-png=out.png] [--bench=N]
//                 [--trace=labels.csv [--trace-seconds=30] [--trace-step=0.0333]]
//   scene_preview --fixed=home_devices [out.bmp] [render flags]
//   scene_preview --asset-check
//
// There is one protocol: a file that is not a valid khse.scene document is
// rejected with its diagnostics and no frame is drawn. Canned template
// documents no longer exist; hand-written reference scenes live in
// assistant/assets/scenes/ and are passed as ordinary files.
//
// --asset-check walks every asset manifest, verifies license, LICENSE file,
// sha256, file sizes and the asset budgets, then exits non-zero on any
// violation. It never opens a window and never touches the network.

#include <glad/gl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "engine/Window/Window.h"
#include "frontend/hologram/HologramRenderer.h"
#include "frontend/hologram/detail/AssetRegistry.h"
#include "frontend/hologram/detail/KhseAssetGeometry.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/hologram/detail/KhseAdapter.h"
#include "frontend/hologram/detail/KhseAnnotations.h"
#include "frontend/hologram/detail/Scene3D.h"
#include "frontend/khse/KhseDocument.h"
#include "frontend/khse/KhseRuntime.h"
#include "frontend/khse/KhseTemplates.h"

namespace
{

bool ParseFloat(const char* text, float& out)
{
    char* end = nullptr;
    const float value = std::strtof(text, &end);
    // t=0 is the first frame of every scene and a legal QA sample point, so
    // only negatives are rejected here.
    if (end == text || *end != '\0' || !(value >= 0.0f))
    {
        return false;
    }
    out = value;
    return true;
}

bool ParseSize(const char* text, int& out)
{
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < 64 || value > 8192)
    {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

void PrintUsage()
{
    std::cerr
        << "usage: scene_preview <document.json> [out.bmp] "
           "[--time=2.5] [--width=1280] [--height=720] "
           "[--font=noto-sans-cjk-sc|wqy-micro-hei|ark-pixel] "
           "[--think] [--listen] [--no-animation] "
           "[--frame=out.jpg [--frame-max=1280] [--frame-quality=72]] "
           "[--frame-png=out.png] [--bench=8 [--bench-finish]] "
           "[--warmup=0]\n"
           "                 [--trace=labels.csv [--trace-seconds=30] "
           "[--trace-step=0.033333]]\n"
           "                 (keep --trace-step at 1/30 to reproduce playback)\n"
           "       scene_preview --fixed=home_devices "
           "[runtime flags] [out.bmp]\n"
           "       scene_preview --asset-check\n";
}

} // namespace

int main(int argc, char** argv)
{
    using namespace klina;

    if (argc < 2)
    {
        PrintUsage();
        return 2;
    }

    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--asset-check") != 0)
        {
            continue;
        }
        auto& registry = hologram::detail::AssetRegistry::Instance();
        std::string report;
        int failures = 0;
        const bool ok = registry.CheckAll(report, failures);
        std::printf("asset root: %s\n", registry.Root().c_str());
        std::printf("%s", report.c_str());
        std::printf("asset-check: %s\n", ok ? "ok" : "FAILED");
        return ok ? 0 : 1;
    }

    // A leading option means the caller names a template instead of a file.
    const std::string first = argv[1];
    const bool optionFirst = !first.empty() && first[0] == '-';
    const std::string specPath = optionFirst ? std::string() : first;

    std::string output = "/tmp/klina_scene.bmp";
    float time = 2.5f;
    int width = 1280;
    int height = 720;
    std::string fixedId;
    std::string framePath;
    std::string framePngPath;
    int frameMax = 1280;
    int frameQuality = 72;
    std::string fontPack;
    int benchFrames = 0;
    bool benchFinish = false;
    bool thinkState = false;
    bool listenState = false;
    bool animate = true;
    // Annotation stability trace: sample the scene on a fixed step through a
    // stateful manager and write every label's screen rect to CSV.
    std::string tracePath;
    float traceSeconds = 30.0f;
    float traceStep = 1.0f / 30.0f;
    // Stepping the annotation manager from t=0 to --time before the frame is
    // drawn reproduces the app's continuous playback state (locked slots,
    // hysteresis) instead of a fresh one-shot layout.
    float warmupSeconds = 0.0f;

    int positional = 0;
    for (int i = optionFirst ? 1 : 2; i < argc; ++i)
    {
        const char* arg = argv[i];
        if (std::strncmp(arg, "--fixed=", 8) == 0)
        {
            fixedId = arg + 8;
        }
        else if (std::strncmp(arg, "--font=", 7) == 0)
        {
            fontPack = arg + 7;
        }
        else if (std::strncmp(arg, "--frame=", 8) == 0)
        {
            framePath = arg + 8;
        }
        else if (std::strncmp(arg, "--frame-png=", 12) == 0)
        {
            framePngPath = arg + 12;
        }
        else if (std::strncmp(arg, "--frame-max=", 12) == 0)
        {
            if (!ParseSize(arg + 12, frameMax))
            {
                PrintUsage();
                return 2;
            }
        }
        else if (std::strncmp(arg, "--frame-quality=", 16) == 0)
        {
            char* end = nullptr;
            const long value = std::strtol(arg + 16, &end, 10);
            if (end == arg + 16 || *end != '\0' || value < 1 || value > 100)
            {
                PrintUsage();
                return 2;
            }
            frameQuality = static_cast<int>(value);
        }
        else if (std::strcmp(arg, "--think") == 0)
        {
            thinkState = true;
        }
        else if (std::strcmp(arg, "--listen") == 0)
        {
            listenState = true;
        }
        else if (std::strcmp(arg, "--no-animation") == 0)
        {
            animate = false;
        }
        else if (std::strncmp(arg, "--bench=", 8) == 0)
        {
            char* end = nullptr;
            const long value = std::strtol(arg + 8, &end, 10);
            if (end == arg + 8 || *end != '\0' || value < 1 || value > 600)
            {
                PrintUsage();
                return 2;
            }
            benchFrames = static_cast<int>(value);
        }
        else if (std::strcmp(arg, "--bench-finish") == 0)
        {
            // Render() + glFinish(): the frame is fully drawn without the
            // screenshot readback, which is QA-only and not part of playback.
            benchFinish = true;
        }
        else if (std::strncmp(arg, "--trace=", 8) == 0)
        {
            tracePath = arg + 8;
        }
        else if (std::strncmp(arg, "--trace-seconds=", 16) == 0)
        {
            if (!ParseFloat(arg + 16, traceSeconds) || traceSeconds <= 0.0f)
            {
                PrintUsage();
                return 2;
            }
        }
        else if (std::strncmp(arg, "--trace-step=", 13) == 0)
        {
            if (!ParseFloat(arg + 13, traceStep) || traceStep <= 0.0f)
            {
                PrintUsage();
                return 2;
            }
        }
        else if (std::strncmp(arg, "--time=", 7) == 0)
        {
            if (!ParseFloat(arg + 7, time))
            {
                PrintUsage();
                return 2;
            }
        }
        else if (std::strncmp(arg, "--warmup=", 9) == 0)
        {
            if (!ParseFloat(arg + 9, warmupSeconds) || warmupSeconds < 0.0f)
            {
                PrintUsage();
                return 2;
            }
        }
        else if (std::strncmp(arg, "--width=", 8) == 0)
        {
            if (!ParseSize(arg + 8, width))
            {
                PrintUsage();
                return 2;
            }
        }
        else if (std::strncmp(arg, "--height=", 9) == 0)
        {
            if (!ParseSize(arg + 9, height))
            {
                PrintUsage();
                return 2;
            }
        }
        else if (positional == 0)
        {
            output = arg;
            ++positional;
        }
        else
        {
            PrintUsage();
            return 2;
        }
    }

    // Resolve the one input: a fixed-scene sample or a document file.
    std::string documentText;
    if (!fixedId.empty())
    {
        // Fixed scenes normally need a turn's tool audit. The preview supplies
        // an explicitly generic sample so the frame can be inspected without a
        // live turn; no personal device or reading is ever encoded here.
        klina::khse::FixedSceneInput fixedInput;
        std::string fixedCommand;
        if (fixedId == "home_devices")
        {
            fixedCommand = "打开客厅灯";
            fixedInput.devices.push_back(klina::khse::FixedSceneDevice{
                "客厅灯", "on", "light", "客厅", true, true, true});
        }
        else
        {
            std::cerr << "scene_preview: unknown fixed scene '" << fixedId
                      << "'\n";
            return 2;
        }
        const klina::khse::FixedSceneResult fixed =
            klina::khse::ResolveFixedScene(fixedCommand, fixedInput);
        if (!fixed.matched || !fixed.document.ok)
        {
            std::cerr << "scene_preview: " << fixed.document.error << "\n";
            return 1;
        }
        std::printf("fixed: id=%s bytes=%zu\n", fixed.document.id.c_str(),
                    fixed.document.json.size());
        documentText = fixed.document.json;
    }
    else if (optionFirst)
    {
        PrintUsage();
        return 2;
    }
    else
    {
        std::ifstream in(specPath, std::ios::binary);
        if (!in)
        {
            std::cerr << "scene_preview: cannot read " << specPath << "\n";
            return 1;
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();
        documentText = buffer.str();
    }

    if (documentText.empty())
    {
        std::cerr << "scene_preview: empty document\n";
        return 1;
    }

    // One pipeline for every input: Validate -> Compile(domain registry) ->
    // Prepare. A rejection prints the validator's own diagnostics and exits
    // without drawing, because there is no other protocol to fall back to.
    klina::khse::Document khseDocument;
    const klina::khse::ValidationResult validation =
        klina::khse::Validate(documentText, &khseDocument);
    if (!validation.ok)
    {
        std::cerr << "scene_preview: khse document rejected:\n";
        for (const klina::khse::Diagnostic& diagnostic : validation.diagnostics)
        {
            std::cerr << "  " << klina::khse::CodeName(diagnostic.code) << " "
                      << diagnostic.path << ": " << diagnostic.message
                      << "\n";
        }
        return 1;
    }
    if (!animate)
    {
        khseDocument.animations.clear();
    }

    // Advisory audits never reject the scene: unreadable colours, a still
    // document, dangling anchors. Each line is machine-readable so the MCP
    // bridge can turn it into a mechanical fix for the brain; `khse: audit`
    // is the stable prefix.
    std::vector<klina::khse::Diagnostic> advisories =
        klina::khse::AuditVisualContrast(khseDocument);
    const std::vector<klina::khse::Diagnostic> directionWarnings =
        klina::khse::AuditSceneDirection(khseDocument);
    advisories.insert(advisories.end(), directionWarnings.begin(),
                      directionWarnings.end());
    for (const klina::khse::Diagnostic& warning : advisories)
    {
        std::printf("khse: audit %s %s: %s\n",
                    klina::khse::CodeName(warning.code),
                    warning.path.c_str(), warning.message.c_str());
    }

    klina::khse::GeometryRegistry geometryRegistry;
    std::string assetError;
    if (!hologram::detail::BuildKhseGeometryRegistry(khseDocument,
                                                     geometryRegistry,
                                                     assetError))
    {
        std::cerr << "scene_preview: khse asset refused: " << assetError
                  << "\n";
        return 1;
    }
    const klina::khse::CompileResult compiled =
        klina::khse::Compile(khseDocument, geometryRegistry);
    if (!compiled.ok)
    {
        // Same shape as the validator block: code, field path, message. The
        // compile message starts with its own path, so the model still gets
        // one exact line to fix.
        std::cerr << "scene_preview: khse compile failed:\n  "
                  << compiled.error.code << " " << compiled.error.message
                  << "\n";
        return 1;
    }
    const klina::khse::CompiledScene& khseScene = compiled.scene;
    hologram::detail::KhsePreparedScene khsePrepared;
    std::string prepareError;
    if (!PrepareKhseScene(khseScene, khsePrepared, &prepareError))
    {
        std::cerr << "scene_preview: khse prepare failed: " << prepareError
                  << "\n";
        return 1;
    }
    std::printf(
        "khse: scene=%s duration=%.2fs parts=%zu vertices=%zu "
        "triangles=%zu edges=%zu\n",
        khseScene.id.c_str(), static_cast<double>(khseScene.duration),
        khseScene.parts.size(), khseScene.totalVertices,
        khseScene.totalTriangles, khseScene.totalEdges);
    std::printf("scene: khse wireframe time=%.2f animation=%s\n",
                static_cast<double>(time),
                khseDocument.animations.empty() ? "off" : "on");

    // Headless: the frame is read back from the offscreen context, so the
    // preview window is never shown. A visible window here flashed over the
    // desktop every time the scene director asked for a screenshot.
    Window window(width, height, "Klina - scene preview", false, 4, false);

    hologram::HologramRenderer renderer(window.GetWidth(), window.GetHeight(),
                                        fontPack);

    hologram::HologramFrame frame;
    frame.time = time;
    frame.width = window.GetWidth();
    frame.height = window.GetHeight();
    frame.dpr = window.GetContentScale();
    frame.idleMix = 0.0f;
    frame.listenMix = listenState ? 1.0f : 0.0f;
    frame.thinkMix = thinkState ? 1.0f : 0.0f;
    frame.speakMix = (thinkState || listenState) ? 0.0f : 1.0f;
    frame.audioLevel = 0.55f;
    // KHSE wireframe owns a black field: the backdrop haze and stars are
    // production ambience, not part of the document's visual style. The orb
    // docks out of the way so the document owns the centre.
    frame.blackBackdrop = true;
    frame.orbDock = 1.0f;

    hologram::detail::Frame3D khseFrame;
    hologram::detail::KhseFrameOptions khseOptions;
    khseOptions.width = window.GetWidth();
    khseOptions.height = window.GetHeight();
    khseOptions.dpr = window.GetContentScale();
    khseOptions.quality = hologram::detail::KhseQualityFromEnvironment();
    std::string submitError;
    if (!SubmitKhseScene(khseDocument, khseScene, khsePrepared, time,
                         khseOptions, khseFrame, &submitError))
    {
        std::cerr << "scene_preview: khse submit failed: " << submitError
                  << "\n";
        return 1;
    }
    std::printf("khse: meshes=%zu wireframe=%s\n", khseFrame.meshes.size(),
                khseFrame.wireframe ? "yes" : "no");
    // Level-1 frame facts, from the same pose/camera/framing the frame used.
    // They are pure projection numbers, so the bridge can grade a scene
    // without a model and without reading pixels.
    {
        klina::khse::Pose metricsPose;
        klina::khse::CameraState metricsCamera;
        const float aspect = static_cast<float>(window.GetWidth())
            / static_cast<float>(std::max(window.GetHeight(), 1));
        if (klina::khse::EvaluatePose(khseDocument, time, metricsPose)
            && klina::khse::EvaluateCamera(khseDocument, time, aspect,
                                           metricsCamera))
        {
            klina::khse::ApplyAutoFraming(khseDocument, khseScene,
                                          metricsPose, aspect,
                                          metricsCamera);
            const klina::khse::FrameMetrics metrics =
                klina::khse::MeasureFrame(
                    khseDocument, khseScene, metricsPose, metricsCamera,
                    window.GetWidth(), window.GetHeight());
            std::printf(
                "khse: metrics coverage=%.4f offscreen=%d min_part_px=%.2f "
                "visible_parts=%d line_density=%.1f near_far=%s crop=%s\n",
                metrics.subjectCoverage, metrics.subjectOffscreen ? 1 : 0,
                metrics.minPartPx, metrics.visibleParts,
                metrics.lineDensity, metrics.nearFarValid ? "ok" : "bad",
                metrics.authoredCrop ? "authored" : "unexpected");
        }
    }
    frame.extra3d = &khseFrame;

    // KHSE annotations are laid out in screen space from the same
    // document time the geometry used. The metrics are loaded without GL; a
    // missing pack is a warning (every glyph then reports as missing) rather
    // than a reason to drop the whole scene.
    hologram::detail::KhseAnnotationFrame khseAnnotations;
    if (!khseScene.annotations.empty())
    {
        hologram::detail::TextAtlasMetrics khseMetrics;
        std::string metricsError;
        if (!hologram::detail::LoadTextAtlasMetricsForPack(
                hologram::detail::ContentRoot(), fontPack, khseMetrics,
                metricsError))
        {
            std::cerr << "scene_preview: text metrics unavailable: "
                      << metricsError << "\n";
        }
        hologram::detail::KhseAnnotationLayoutOptions annotationOptions;
        annotationOptions.width = window.GetWidth();
        annotationOptions.height = window.GetHeight();
        annotationOptions.dpr = window.GetContentScale();
        const float aspect = static_cast<float>(window.GetWidth())
            / static_cast<float>(std::max(window.GetHeight(), 1));
        const auto layoutAt =
            [&](float sampleTime,
                hologram::detail::KhseAnnotationManager& manager,
                hologram::detail::KhseAnnotationFrame& result,
                std::string& error) -> bool
        {
            // Keep labels off the subject: one box per visible compiled part
            // (runway and other background-sized parts are ignored inside the
            // helper). Recomputed per sample so the boxes follow the motion.
            if (!hologram::detail::KhseSubjectKeepOut(
                    khseDocument, khseScene, sampleTime, aspect,
                    window.GetWidth(), window.GetHeight(),
                    10.0f * annotationOptions.dpr,
                    annotationOptions.keepOut))
            {
                error = "khse keep-out failed";
                return false;
            }
            return manager.Layout(khseDocument, sampleTime, aspect,
                                  khseMetrics, annotationOptions, result,
                                  &error, &khseScene);
        };

        if (!tracePath.empty())
        {
            std::ofstream csv(tracePath);
            if (!csv)
            {
                std::cerr << "scene_preview: cannot write trace " << tracePath
                          << "\n";
                return 1;
            }
            csv << "time,scene_time,id,visible,on_screen,hidden_by_priority,"
                   "anchor_valid,clipped,moving,anchor_x,anchor_y,rect_x,rect_y,"
                   "rect_w,rect_h,relayout,severe_relayout\n";
            hologram::detail::KhseAnnotationManager traceManager;
            hologram::detail::KhseAnnotationFrame traceFrame;
            const float duration = khseDocument.scene.duration;
            int samples = 0;
            int drawnSamples = 0;
            int hiddenSamples = 0;
            int lastHidden = 0;
            int lastEpochs = 0;
            int lastSevere = 0;
            bool traceFailed = false;
            std::string traceError;
            for (int step = 0;; ++step)
            {
                // Continuous playback over the requested wall time; the
                // scene time loops like the app's player does.
                const float wallTime =
                    static_cast<float>(step) * traceStep;
                if (wallTime > traceSeconds + 1.0e-4f)
                {
                    break;
                }
                const float sampleTime = duration > 0.0f
                    ? std::fmod(wallTime, duration)
                    : wallTime;
                if (!layoutAt(sampleTime, traceManager, traceFrame,
                              traceError))
                {
                    traceFailed = true;
                    break;
                }
                ++samples;
                lastEpochs = traceFrame.relayoutCount;
                lastSevere = traceManager.SevereRelayoutCount();
                lastHidden = traceFrame.hiddenByPriorityCount;
                hiddenSamples += traceFrame.hiddenByPriorityCount;
                for (const hologram::detail::KhseAnnotationStatus& status :
                     traceFrame.items)
                {
                    const bool drawn = status.onScreen;
                    drawnSamples += drawn ? 1 : 0;
                    csv << wallTime << ',' << sampleTime << ','
                        << status.id << ','
                        << (status.visible ? 1 : 0) << ','
                        << (drawn ? 1 : 0) << ','
                        << (status.hiddenByPriority ? 1 : 0) << ','
                        << (status.anchorValid ? 1 : 0) << ','
                        << (status.clipped ? 1 : 0) << ','
                        << (status.moving ? 1 : 0) << ','
                        << status.anchor.x << ',' << status.anchor.y << ','
                        << status.rect.x << ',' << status.rect.y << ','
                        << status.rect.z << ',' << status.rect.w << ','
                        << traceFrame.relayoutCount << ',' << lastSevere
                        << '\n';
                }
            }
            csv.close();
            if (traceFailed)
            {
                std::cerr << "scene_preview: trace failed at t="
                          << samples * traceStep << ": " << traceError
                          << "\n";
                return 1;
            }
            std::printf(
                "trace: file=%s samples=%d steps=%.4f drawn_samples=%d "
                "hidden_samples=%d relayout=%d severe_relayout=%d "
                "hidden_last=%d\n",
                tracePath.c_str(), samples, traceStep, drawnSamples,
                hiddenSamples, lastEpochs, lastSevere, lastHidden);
        }

        hologram::detail::KhseAnnotationManager annotationManager;
        std::string annotationError;
        if (warmupSeconds > 0.0f)
        {
            const float duration = khseDocument.scene.duration;
            const float step = 1.0f / 30.0f;
            for (float t = 0.0f; t < warmupSeconds - 1.0e-4f; t += step)
            {
                const float sample = duration > 0.0f
                    ? std::fmod(t, duration)
                    : t;
                if (!layoutAt(sample, annotationManager, khseAnnotations,
                              annotationError))
                {
                    std::cerr << "scene_preview: khse warmup failed at t="
                              << t << ": " << annotationError << "\n";
                    return 1;
                }
            }
        }
        if (!layoutAt(time, annotationManager, khseAnnotations,
                      annotationError))
        {
            std::cerr << "scene_preview: khse annotations failed: "
                      << annotationError << "\n";
            return 1;
        }
        // A still has no later frame in which the hide/relayout hysteresis can
        // resolve. Settle those timers on the same scene time so the captured
        // frame matches what playback shows a moment later instead of freezing
        // a collision that is already being resolved.
        annotationManager.Settle(0.6f);
        if (!layoutAt(time, annotationManager, khseAnnotations,
                      annotationError))
        {
            std::cerr << "scene_preview: khse annotations settle failed: "
                      << annotationError << "\n";
            return 1;
        }
        std::printf(
            "khse: annotations visible=%d on_screen=%d clipped=%d "
            "overlapping=%d subject_overlap=%d missing_glyphs=%d "
            "hidden_by_priority=%d relayout=%d\n",
            khseAnnotations.visibleCount, khseAnnotations.onScreenCount,
            khseAnnotations.clippedCount, khseAnnotations.overlappingCount,
            khseAnnotations.subjectOverlapCount,
            khseAnnotations.missingGlyphCount,
            khseAnnotations.hiddenByPriorityCount,
            khseAnnotations.relayoutCount);
        if (khseAnnotations.onScreenCount > 0)
        {
            frame.khseText = &khseAnnotations;
        }
    }

    if (benchFrames > 0)
    {
        // One warm-up frame primes the GPU upload caches. Without
        // --bench-finish each measured frame is Render() plus a full-resolution
        // glReadPixels (which forces the GPU to finish) downsampled to a 64 px
        // JPEG so the encode does not pollute the number; that readback is a
        // QA-only cost playback never pays. With --bench-finish the frame is
        // Render() + glFinish(), the same work the window presents.
        renderer.Render(frame);
        if (benchFinish)
        {
            glFinish();
        }
        else
        {
            renderer.SaveFrameJpeg("/tmp/klina_bench_warmup.jpg", 64, 40);
        }
        double total = 0.0;
        double best = 0.0;
        for (int i = 0; i < benchFrames; ++i)
        {
            const auto started = std::chrono::steady_clock::now();
            renderer.Render(frame);
            if (benchFinish)
            {
                glFinish();
            }
            else
            {
                renderer.SaveFrameJpeg("/tmp/klina_bench.jpg", 64, 40);
            }
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - started)
                                  .count();
            total += ms;
            best = i == 0 || ms < best ? ms : best;
        }
        std::printf(
            "bench%s: frames=%d mean_ms=%.1f min_ms=%.1f size=%dx%d\n",
            benchFinish ? "-finish" : "", benchFrames,
            total / static_cast<double>(benchFrames), best, window.GetWidth(),
            window.GetHeight());
    }

    renderer.Render(frame);
    renderer.SaveScreenshot(output);
    if (!framePath.empty())
    {
        const auto started = std::chrono::steady_clock::now();
        const bool encoded = renderer.SaveFrameJpeg(framePath, frameMax,
                                                    frameQuality);
        const double elapsedMs =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started)
                .count();
        if (encoded)
        {
            std::ifstream frameIn(framePath,
                                  std::ios::binary | std::ios::ate);
            const long long bytes = frameIn
                ? static_cast<long long>(frameIn.tellg()) : -1;
            std::printf("wrote %s (jpeg max=%d q=%d bytes=%lld encode_ms=%.1f)\n",
                        framePath.c_str(), frameMax, frameQuality, bytes,
                        elapsedMs);
        }
        else
        {
            std::fprintf(stderr, "frame encode failed: %s\n",
                         framePath.c_str());
            window.SwapBuffers();
            return 1;
        }
    }
    if (!framePngPath.empty())
    {
        const auto started = std::chrono::steady_clock::now();
        if (!renderer.SaveFramePng(framePngPath, frameMax))
        {
            std::fprintf(stderr, "frame png encode failed: %s\n",
                         framePngPath.c_str());
            window.SwapBuffers();
            return 1;
        }
        const double elapsedMs =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started)
                .count();
        std::printf("wrote %s (png max=%d encode_ms=%.1f)\n",
                    framePngPath.c_str(), frameMax, elapsedMs);
    }
    window.SwapBuffers();
    window.PollEvents();

    std::printf("wrote %s (%dx%d)\n", output.c_str(),
                window.GetWidth(), window.GetHeight());
    return 0;
}
