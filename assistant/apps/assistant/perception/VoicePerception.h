#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "klina/common/Result.h"

namespace klina::app
{

// One capture frame. Real backends fill rms from the microphone; the offline
// simulator also fills transcript so the whole wake/VAD/ASR chain can run with
// no audio device, network or model.
struct AudioFrame
{
    float rms = 0.0f;
    std::string transcript;
};

enum class VoiceState
{
    Idle = 0,
    AwaitingCommand,
    Capturing,
};

const char* VoiceStateName(VoiceState state);

struct VoicePerceptionConfig
{
    std::string wake_phrase = "嘿，克琳娜";
    // VAD opens on speech_threshold and closes after hangover_frames below
    // silence_threshold. Both are normalized 0..1 energies.
    float speech_threshold = 0.18f;
    float silence_threshold = 0.06f;
    int min_speech_frames = 2;
    int hangover_frames = 3;
    int max_command_frames = 400;
};

// Speech recognition is a separate, swappable dependency. An unavailable
// recognizer never blocks the keyboard: VoicePerception reports an error and
// returns to idle, while InteractionSession keeps accepting typed commands.
class IVoiceRecognizer
{
public:
    virtual ~IVoiceRecognizer() = default;

    virtual bool Available() const = 0;
    virtual common::Result<std::string> Transcribe(
        const std::vector<AudioFrame>& segment) = 0;
};

// Offline recognizer: it returns scripted transcripts, or the transcripts the
// simulator frames already carry. It never opens a device or a socket.
class SimulatedVoiceRecognizer final : public IVoiceRecognizer
{
public:
    bool Available() const override { return m_Available; }
    void SetAvailable(bool available) { m_Available = available; }

    // FIFO consumed before segment text. Used by deterministic demos.
    void EnqueueTranscript(std::string transcript)
    {
        m_Scripted.push_back(std::move(transcript));
    }

    common::Result<std::string> Transcribe(
        const std::vector<AudioFrame>& segment) override;

private:
    bool m_Available = true;
    std::deque<std::string> m_Scripted;
};

struct VoicePerceptionCallbacks
{
    // The simulated detector is also transcript based, so its wake mode is
    // "asr_fallback" and every wake starts a new utterance id.
    std::function<void(const std::string&)> on_wake;
    std::function<void(const std::string&, const std::string&)> on_utterance;
    std::function<void(const std::string&, const std::string&)> on_error;
};

// Offline wake-word + VAD + ASR front end. It never drives presentation
// state itself: it reports a wake id, then only a completed segment as a
// final utterance. Partials are swallowed inside the simulator, matching the
// real helper's final-only contract.
class VoicePerception
{
public:
    VoicePerception(IVoiceRecognizer& recognizer,
                    VoicePerceptionConfig config,
                    VoicePerceptionCallbacks callbacks);

    VoicePerception(const VoicePerception&) = delete;
    VoicePerception& operator=(const VoicePerception&) = delete;

    // Feeds one capture frame. Safe to call at the audio callback rate.
    void PushFrame(const AudioFrame& frame);

    // Drops any capture in progress and returns to idle. The wake word is
    // required again afterwards.
    void Reset();

    VoiceState State() const { return m_State; }
    bool RecognitionAvailable() const { return m_Recognizer.Available(); }

private:
    bool IsWakeFrame(const AudioFrame& frame) const;
    static std::string Normalize(const std::string& text);
    void BeginCapture(const AudioFrame& frame);
    void FinishCapture();
    void EnterIdle();

    IVoiceRecognizer& m_Recognizer;
    VoicePerceptionConfig m_Config;
    VoicePerceptionCallbacks m_Callbacks;
    VoiceState m_State = VoiceState::Idle;
    std::string m_UtteranceId;
    std::vector<AudioFrame> m_Segment;
    int m_SilentFrames = 0;
    int m_SpeechFrames = 0;
};

} // namespace klina::app
