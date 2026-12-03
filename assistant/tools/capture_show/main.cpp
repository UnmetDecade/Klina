// Offline hologram capture: renders a scripted idle/think/answer show at a
// fixed timestep and writes one BMP per frame plus a manifest.
//
// Why fixed timestep instead of a screen recording: the renderer is a pure
// function of HologramFrame::time, and on-device playback runs at whatever
// rate the GPU sustains (about 26 fps at 2560x1440). Sampling wall-clock time
// at 30 fps therefore drops and repeats frames. Stepping time by exactly
// 1/fps per saved frame makes the motion smooth by construction, no matter how
// long each GPU frame takes.
//
// The voice is not played through an audio device. The replies are synthesized
// beforehand with the same Kokoro voice the desktop uses; this tool only reads
// their level envelopes (the exact curve the on-device player computes) to
// drive the answer-state waveform. The caller lays the same WAV files onto the
// encoded video at the answer frames recorded in manifest.json.
//
// Script format (one command per line, '#' starts a comment):
//   fps 30
//   effects <core> <highlight> <brightness> <size> <streak> <pillar> <rays>
//   audio <id> <wav path>
//   idle <seconds>
//   listen <seconds>        // wake-word receiver state
//   think <seconds>
//   answer <id>             // length follows the WAV
//
// Usage:
//   KLINA_CAPTURE_DIR=out/frames KLINA_SHOW_SCRIPT=show.txt capture_show

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "apps/assistant/voice/AudioPlayer.h"
#include "engine/Window/Window.h"
#include "frontend/hologram/HologramRenderer.h"
#include "klina/common/Log.h"

namespace
{

// Same constants as InteractionSession: the show must reach the same weights a
// live session would for the same phase changes.
constexpr float kVisualSmoothing = 5.0f;
constexpr float kLevelSmoothing = 14.0f;

float Approach(float value, float target, float rate, float dt)
{
    const float k = 1.0f - std::exp(-rate * dt);
    return value + (target - value) * k;
}

std::string EnvOr(const char* name, const std::string& fallback)
{
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' ? value : fallback;
}

struct AudioClip
{
    std::string id;
    std::string path;
    klina::voice::AudioEnvelope envelope;
};

enum class StepKind
{
    Idle,
    Listen,
    Think,
    Answer,
};

struct Step
{
    StepKind kind = StepKind::Idle;
    int audio = -1;
    int startFrame = 0;
    int frames = 0;
};

struct Show
{
    float fps = 30.0f;
    klina::hologram::HologramEffects effects;
    std::vector<AudioClip> audio;
    std::vector<Step> steps;
};

int FindAudio(const Show& show, const std::string& id)
{
    for (std::size_t index = 0; index < show.audio.size(); ++index)
    {
        if (show.audio[index].id == id)
        {
            return static_cast<int>(index);
        }
    }
    return -1;
}

bool ParseScript(const std::string& path, Show& show)
{
    std::ifstream in(path);
    if (!in)
    {
        LOG_ERROR("Show: cannot open " << path);
        return false;
    }

    std::string line;
    int lineNumber = 0;
    while (std::getline(in, line))
    {
        ++lineNumber;
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos)
        {
            line.resize(comment);
        }
        std::istringstream tokens(line);
        std::string command;
        if (!(tokens >> command))
        {
            continue;
        }

        if (command == "fps")
        {
            tokens >> show.fps;
            if (!(show.fps > 0.0f))
            {
                LOG_ERROR("Show: fps must be positive (line " << lineNumber
                          << ")");
                return false;
            }
        }
        else if (command == "effects")
        {
            int core = 0;
            int highlight = 0;
            int streak = 0;
            int pillar = 0;
            int rays = 0;
            float brightness = 1.0f;
            float size = 1.0f;
            tokens >> core >> highlight >> brightness >> size >> streak
                >> pillar >> rays;
            show.effects.coreGlow = core != 0;
            show.effects.highlightCore = highlight != 0;
            show.effects.highlightBrightness = brightness;
            show.effects.highlightSize = size;
            show.effects.horizontalStreak = streak != 0;
            show.effects.verticalPillar = pillar != 0;
            show.effects.energyRays = rays != 0;
        }
        else if (command == "audio")
        {
            AudioClip clip;
            if (!(tokens >> clip.id >> clip.path))
            {
                LOG_ERROR("Show: audio needs an id and a path (line "
                          << lineNumber << ")");
                return false;
            }
            if (!klina::voice::LoadAudioEnvelope(clip.path, clip.envelope))
            {
                LOG_ERROR("Show: cannot read audio " << clip.path);
                return false;
            }
            LOG_INFO("Show: audio " << clip.id << " "
                     << clip.envelope.duration << " s, "
                     << clip.envelope.levels.size() << " level buckets");
            show.audio.push_back(std::move(clip));
        }
        else if (command == "idle" || command == "listen"
                 || command == "think")
        {
            float seconds = 0.0f;
            tokens >> seconds;
            Step step;
            step.kind = command == "idle" ? StepKind::Idle
                       : command == "listen" ? StepKind::Listen
                                             : StepKind::Think;
            step.frames = std::max(0, static_cast<int>(
                std::lround(seconds * show.fps)));
            show.steps.push_back(step);
        }
        else if (command == "answer")
        {
            std::string id;
            tokens >> id;
            const int index = FindAudio(show, id);
            if (index < 0)
            {
                LOG_ERROR("Show: unknown audio id '" << id << "' (line "
                          << lineNumber << ")");
                return false;
            }
            Step step;
            step.kind = StepKind::Answer;
            step.audio = index;
            step.frames = std::max(1, static_cast<int>(std::lround(
                show.audio[static_cast<std::size_t>(index)]
                    .envelope.duration * show.fps)));
            show.steps.push_back(step);
        }
        else
        {
            LOG_WARN("Show: ignoring unknown command '" << command
                     << "' (line " << lineNumber << ")");
        }
    }

    int frame = 0;
    for (Step& step : show.steps)
    {
        step.startFrame = frame;
        frame += step.frames;
    }
    return frame > 0;
}

const char* StepKindName(StepKind kind)
{
    switch (kind)
    {
    case StepKind::Listen: return "listen";
    case StepKind::Think: return "think";
    case StepKind::Answer: return "answer";
    default: return "idle";
    }
}

} // namespace

int main()
{
    using namespace klina;

    const std::string captureDir = EnvOr("KLINA_CAPTURE_DIR", "");
    const std::string scriptPath = EnvOr("KLINA_SHOW_SCRIPT", "");
    if (captureDir.empty() || scriptPath.empty())
    {
        std::cerr << "usage: KLINA_CAPTURE_DIR=<dir> "
                     "KLINA_SHOW_SCRIPT=<script> capture_show\n";
        return 2;
    }

    Show show;
    if (!ParseScript(scriptPath, show))
    {
        return 1;
    }

    std::error_code directoryError;
    std::filesystem::create_directories(captureDir, directoryError);
    if (directoryError)
    {
        LOG_ERROR("Show: cannot create " << captureDir << ": "
                  << directoryError.message());
        return 1;
    }

    const float fps = show.fps;
    const float dt = 1.0f / fps;
    int totalFrames = 0;
    for (const Step& step : show.steps)
    {
        totalFrames += step.frames;
    }
    LOG_INFO("Show: " << totalFrames << " frames at " << fps << " fps ("
             << static_cast<double>(totalFrames) / fps << " s)");

    // 1280x720 points is the desktop's window; on a Retina display that is a
    // 2560x1440 framebuffer, which downsamples cleanly to 1080p.
    // Offline capture: read back from an offscreen context, never show a
    // window over the desktop.
    Window window(1280, 720, "Klina - capture show", false, 4, false);
    window.SetCursorVisible(false);
    const int width = window.GetWidth();
    const int height = window.GetHeight();
    const float dpr = window.GetContentScale();
    LOG_INFO("Show: framebuffer " << width << "x" << height << " dpr " << dpr);

    hologram::HologramRenderer renderer(width, height);

    hologram::HologramFrame frame;
    frame.width = width;
    frame.height = height;
    frame.dpr = dpr;
    frame.effects = show.effects;

    float idleMix = 1.0f;
    float listenMix = 0.0f;
    float thinkMix = 0.0f;
    float speakMix = 0.0f;
    float audioLevel = 0.0f;

    int index = 0;
    int stepIndex = 0;
    for (; index < totalFrames; ++index)
    {
        while (stepIndex + 1 < static_cast<int>(show.steps.size())
               && index >= show.steps[static_cast<std::size_t>(stepIndex)]
                      .startFrame
                      + show.steps[static_cast<std::size_t>(stepIndex)].frames)
        {
            ++stepIndex;
        }
        const Step& step = show.steps[static_cast<std::size_t>(stepIndex)];
        const int local = index - step.startFrame;

        float targetIdle = 0.0f;
        float targetListen = 0.0f;
        float targetThink = 0.0f;
        float targetSpeak = 0.0f;
        float targetLevel = 0.0f;
        if (step.kind == StepKind::Idle)
        {
            targetIdle = 1.0f;
        }
        else if (step.kind == StepKind::Listen)
        {
            targetListen = 1.0f;
        }
        else if (step.kind == StepKind::Think)
        {
            targetThink = 1.0f;
        }
        else
        {
            targetSpeak = 1.0f;
            const voice::AudioEnvelope& envelope =
                show.audio[static_cast<std::size_t>(step.audio)].envelope;
            if (!envelope.levels.empty() && envelope.duration > 0.0f)
            {
                const float progress =
                    static_cast<float>(local) / fps / envelope.duration;
                const std::size_t bucket = std::min(
                    envelope.levels.size() - 1,
                    static_cast<std::size_t>(
                        progress * static_cast<float>(envelope.levels.size())));
                targetLevel = envelope.levels[bucket];
            }
        }

        idleMix = Approach(idleMix, targetIdle, kVisualSmoothing, dt);
        listenMix = Approach(listenMix, targetListen, kVisualSmoothing, dt);
        thinkMix = Approach(thinkMix, targetThink, kVisualSmoothing, dt);
        speakMix = Approach(speakMix, targetSpeak, kVisualSmoothing, dt);
        audioLevel = Approach(audioLevel, targetLevel, kLevelSmoothing, dt);

        frame.time = static_cast<float>(index) / fps;
        frame.idleMix = idleMix;
        frame.listenMix = listenMix;
        frame.thinkMix = thinkMix;
        frame.speakMix = speakMix;
        frame.audioLevel = audioLevel;
        frame.activityMix = 0.0f;
        frame.errorMix = 0.0f;

        renderer.Render(frame);

        char name[32] = {};
        std::snprintf(name, sizeof(name), "/frame_%05d.bmp", index);
        renderer.SaveScreenshot(captureDir + name);

        window.SwapBuffers();
        window.PollEvents();

        if (index % 60 == 0)
        {
            LOG_INFO("Show: captured " << index << "/" << totalFrames);
        }
    }

    // Manifest for the encoder: exact frame ranges and audio placement.
    // Written by hand so the tool has no JSON dependency.
    {
        std::ofstream out(captureDir + "/manifest.json");
        out << "{\n";
        out << "  \"fps\": " << fps << ",\n";
        out << "  \"width\": " << width << ",\n";
        out << "  \"height\": " << height << ",\n";
        out << "  \"frames\": " << totalFrames << ",\n";
        out << "  \"duration\": "
            << static_cast<double>(totalFrames) / fps << ",\n";
        out << "  \"steps\": [\n";
        for (std::size_t i = 0; i < show.steps.size(); ++i)
        {
            const Step& step = show.steps[i];
            out << "    {\"kind\": \"" << StepKindName(step.kind)
                << "\", \"start\": " << step.startFrame
                << ", \"frames\": " << step.frames
                << ", \"end\": " << step.startFrame + step.frames << "}";
            out << (i + 1 == show.steps.size() ? "\n" : ",\n");
        }
        out << "  ],\n";
        out << "  \"answers\": [\n";
        bool first = true;
        for (const Step& step : show.steps)
        {
            if (step.kind != StepKind::Answer)
            {
                continue;
            }
            const AudioClip& clip =
                show.audio[static_cast<std::size_t>(step.audio)];
            out << (first ? "    " : ",\n    ");
            first = false;
            out << "{\"id\": \"" << clip.id << "\", \"path\": \""
                << clip.path << "\", \"start\": " << step.startFrame
                << ", \"frames\": " << step.frames << "}";
        }
        out << "\n  ]\n";
        out << "}\n";
    }

    LOG_INFO("Show: done, " << totalFrames << " frames in " << captureDir);
    return 0;
}
