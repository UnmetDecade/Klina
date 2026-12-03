#pragma once

#include <memory>
#include <string>
#include <vector>

namespace klina::voice
{

// The exact loudness curve a reply produces on the answer-state waveform:
// ~30 ms RMS buckets, peak-normalised and gamma-shaped with fast attack and
// slow release. Exposed so offline capture can reproduce the on-device HUD
// without opening an audio device, and so the curve can be inspected.
struct AudioEnvelope
{
    float duration = 0.0f;
    std::vector<float> levels; // 0..1, one bucket per ~30 ms
};

// Reads a 16-bit PCM WAV and fills the same envelope the player uses.
bool LoadAudioEnvelope(const std::string& wavPath, AudioEnvelope& envelope);

// Playback side of the voice pipeline. Level() is the smoothed RMS envelope
// used to drive the answer-state waveform.
class IAudioPlayer
{
public:
    virtual ~IAudioPlayer() = default;

    virtual bool Play(const std::string& wavPath) = 0;
    virtual void Stop() = 0;
    virtual bool IsPlaying() const = 0;
    virtual float Level() const = 0;    // 0..1
    virtual float Progress() const = 0; // 0..1
    // Length of the loaded clip in seconds, 0 when the player cannot tell.
    // The interaction session derives its playback safety net from this so a
    // long reply is never cut off by a fixed timeout.
    virtual float Duration() const { return 0.0f; }
};

std::unique_ptr<IAudioPlayer> CreateAudioPlayer();

} // namespace klina::voice
