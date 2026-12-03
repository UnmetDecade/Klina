#pragma once

#include <cstddef>
#include <vector>

namespace klina::scene
{

// A deterministic mapping from elapsed reply-audio time to "how much of the
// spoken explanation has been delivered". The renderer already accepts a
// speechProgress value; this module is what turns the TTS envelope that
// play-back uses into that value.
//
// The answer waveform loads an AudioEnvelope. The same
// envelope is reused here: a bucket counts as voiced when it clears a small
// gate, and progress is the fraction of voiced buckets that have elapsed.
// Pauses therefore hold the graphic on the step that is being spoken instead
// of advancing it on a wall clock, and the mapping is monotonic by
// construction.
//
// No audio (or an envelope that is entirely silence) yields voiced == false;
// callers then keep the renderer's authored scene-time timeline, which is the
// same deterministic fallback the recipes use when speechProgress < 0.
struct SpeechTimeline
{
    // One entry per envelope bucket. Empty when the envelope could not be
    // read; `voiced` is false in that case.
    std::vector<float> levels;
    // Normalised voiced time at every bucket boundary: cumulative[0] == 0,
    // cumulative.back() == 1 when voiced.
    std::vector<double> cumulative;
    float bucketSeconds = 0.0f;
    float durationSeconds = 0.0f;
    // Deterministic duration used by SpeechProgressAt when the envelope is
    // silent. The caller supplies the clip's advertised duration; zero falls
    // back to the envelope duration.
    float fallbackDurationSeconds = 0.0f;
    bool voiced = false;
};

// `levels` is exactly what LoadAudioEnvelope produces (0..1, ~30 ms
// buckets). `durationSeconds` is the clip length. `fallbackDurationSeconds`
// is only used when the envelope contains no usable speech.
SpeechTimeline BuildSpeechTimeline(const std::vector<float>& levels,
                                   float durationSeconds,
                                   float fallbackDurationSeconds);

// Fraction of the spoken content finished at `elapsedSeconds` after playback
// started. Returns a value in [0, 1]; non-decreasing in elapsed time.
float SpeechProgressAt(const SpeechTimeline& timeline,
                       float elapsedSeconds);

// Number of seconds of *voiced* audio in the envelope. Exposed for the
// evidence log; zero when the envelope is silent.
float SpeechVoicedSeconds(const SpeechTimeline& timeline);

} // namespace klina::scene
