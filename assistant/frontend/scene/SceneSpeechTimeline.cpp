#include "frontend/scene/SceneSpeechTimeline.h"

#include <algorithm>
#include <cmath>

namespace klina::scene
{

namespace
{

// Below this level a bucket is a pause, not speech. The envelope loader has
// already normalised the clip, so the gate is in the same units the answer
// waveform uses.
constexpr float kSpeechLevelGate = 0.08f;
// An envelope with fewer voiced seconds than this is treated as silence: the
// authored timeline is more honest than a four-bucket "explanation".
constexpr float kMinVoicedSeconds = 0.15f;

} // namespace

SpeechTimeline BuildSpeechTimeline(const std::vector<float>& levels,
                                   float durationSeconds,
                                   float fallbackDurationSeconds)
{
    SpeechTimeline timeline;
    timeline.levels = levels;
    timeline.durationSeconds = std::max(0.0f, durationSeconds);
    timeline.fallbackDurationSeconds =
        fallbackDurationSeconds > 0.0f ? fallbackDurationSeconds
                                       : timeline.durationSeconds;
    if (levels.empty() || !(timeline.durationSeconds > 0.0f))
    {
        return timeline;
    }

    timeline.bucketSeconds = timeline.durationSeconds
        / static_cast<float>(levels.size());

    timeline.cumulative.resize(levels.size() + 1u, 0.0);
    double voiced = 0.0;
    for (std::size_t i = 0; i < levels.size(); ++i)
    {
        const float level = std::clamp(levels[i], 0.0f, 1.0f);
        if (level > kSpeechLevelGate)
        {
            voiced += 1.0;
        }
        timeline.cumulative[i + 1u] = voiced;
    }

    const float voicedSeconds =
        static_cast<float>(voiced) * timeline.bucketSeconds;
    if (voicedSeconds < kMinVoicedSeconds || voiced <= 0.0)
    {
        timeline.cumulative.clear();
        return timeline;
    }

    for (double& value : timeline.cumulative)
    {
        value /= voiced;
    }
    timeline.voiced = true;
    return timeline;
}

float SpeechProgressAt(const SpeechTimeline& timeline,
                       float elapsedSeconds)
{
    if (!(elapsedSeconds > 0.0f))
    {
        return 0.0f;
    }
    if (!timeline.voiced)
    {
        const float fallback = timeline.fallbackDurationSeconds > 0.0f
            ? timeline.fallbackDurationSeconds
            : timeline.durationSeconds;
        if (!(fallback > 0.0f))
        {
            return 0.0f;
        }
        return std::clamp(elapsedSeconds / fallback, 0.0f, 1.0f);
    }

    const double count = static_cast<double>(timeline.levels.size());
    const double position = std::clamp(
        static_cast<double>(elapsedSeconds)
            / static_cast<double>(timeline.bucketSeconds),
        0.0, count);
    const std::size_t whole =
        std::min(static_cast<std::size_t>(position),
                 timeline.levels.size());
    if (whole >= timeline.levels.size())
    {
        return 1.0f;
    }
    const double fraction = position - static_cast<double>(whole);
    const double lower = timeline.cumulative[whole];
    const double upper = timeline.cumulative[whole + 1u];
    return static_cast<float>(std::clamp(
        lower + (upper - lower) * fraction, 0.0, 1.0));
}

float SpeechVoicedSeconds(const SpeechTimeline& timeline)
{
    if (!timeline.voiced || !(timeline.bucketSeconds > 0.0f))
    {
        return 0.0f;
    }
    std::size_t voiced = 0;
    for (float level : timeline.levels)
    {
        if (std::clamp(level, 0.0f, 1.0f) > kSpeechLevelGate)
        {
            ++voiced;
        }
    }
    return static_cast<float>(voiced) * timeline.bucketSeconds;
}

} // namespace klina::scene
