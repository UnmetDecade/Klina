#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "apps/assistant/perception/VoiceEvent.h"
#include "apps/assistant/perception/VoiceEventQueue.h"
#include "apps/assistant/perception/WakeDetector.h"

namespace klina::common
{
class JsonValue;
}

namespace klina::app
{

// Real microphone input backed by a signed macOS helper app (Speech framework,
// on-device zh-CN). The helper is launched through LaunchServices so macOS can
// attribute microphone/speech permission to it; it connects back over a Unix
// socket and streams protocol-v2 JSON events plus legacy rms/text fields.
//
// Wake phrase and command capture run here, on the helper's read thread. The
// helper's VAD/recognition final is the only utterance boundary: partials may
// trigger a wake (wake_mode=asr_fallback) but never become a command. Events
// are queued and delivered to the UI thread by Drain(), so InteractionSession
// is never called from a background thread.
class MicrophoneVoice
{
public:
    struct Callbacks
    {
        // Wake is always transcript based (wake_mode=asr_fallback). The
        // utterance id comes from the helper; a local fallback is generated
        // when a legacy helper omits it.
        std::function<void(const std::string&)> on_wake;
        std::function<void(const std::string&, const std::string&)>
            on_utterance;
        std::function<void(const std::string&, const std::string&)> on_error;
        // True when the helper's VAD starts hearing speech, false when the
        // utterance ends. The session keeps its listen window open while
        // this is true.
        std::function<void(bool)> on_speech_activity;
        // Called once when the helper reports its audio device ready. Arming
        // before this point would be sent before the helper can listen.
        std::function<void()> on_ready;
    };

    // `wake_detector` is injectable so wake detection stays separate from
    // command recognition; the default is the ASR transcript fallback.
    MicrophoneVoice(Callbacks callbacks, std::string helper_app_path,
                    std::string socket_path,
                    std::unique_ptr<WakeDetector> wake_detector = nullptr);
    ~MicrophoneVoice();

    MicrophoneVoice(const MicrophoneVoice&) = delete;
    MicrophoneVoice& operator=(const MicrophoneVoice&) = delete;

    // Creates the socket, launches the helper and starts the reader thread.
    // Non-blocking; permission dialogs may appear on first launch.
    bool Start();
    void Stop();

    // Main-thread pump.
    void Drain();

    // Push-to-talk: the next reader tick arms command capture without waiting
    // for the wake phrase. Used when SPACE wakes the assistant.
    void ArmForCommand();

    // Drops any arm/capture and asks the helper to reset. Safe to call from
    // the UI thread; the reader thread performs the state change.
    void Reset();

    // While the assistant speaks, the microphone is ignored so the reply is
    // not recognized as a new command.
    void SetMuted(bool muted);

    // <exe_dir>/klina_speech_helper.app unless KLINA_SPEECH_HELPER overrides.
    static std::string LocateHelperApp();

    // Per-kind drop counters for diagnostics ("Wake=0,..."). Safe to call
    // from any thread.
    std::string QueueDiagnostics() const;

private:
    void ReaderLoop();
    void ProcessLine(const std::string& line);
    void ProcessLegacyLine(const common::JsonValue& value);
    void ProcessVoiceEvent(const VoiceEvent& event);
    void ProcessText(const std::string& delta);
    void HandleFinalText(const std::string& text,
                         const std::string& utterance_id);
    void CheckSilence();
    void Queue(VoiceEventKind kind, VoiceEvent event, bool speaking = false);
    void QueueSpeechActivity(bool speaking, const VoiceEvent* cause);
    void QueueError(std::string code, std::string message,
                    const VoiceEvent* cause = nullptr);
    void ReportProtocolError(std::string message);
    void TrackHelperSequence(const VoiceEvent& event);
    void RetireUtterance(const std::string& utterance_id);
    void RetireCurrentUtterance();
    bool IsRetired(const std::string& utterance_id) const;
    // Writes the whole command or reports a connection error. Never assumes
    // one write is one message.
    bool SendControl(const char* command);
    void SendStart();
    void SendReset();
    static std::string Normalize(const std::string& text);
    static std::string TrimEdge(const std::string& text);

    Callbacks m_Callbacks;
    std::string m_HelperAppPath;
    std::string m_SocketPath;
    std::unique_ptr<WakeDetector> m_WakeDetector;

    int m_ListenFd = -1;
    // UI-thread state: on_ready fires once per connection generation. Start()
    // bumps the generation and clears the queue, so a reconnect reports
    // readiness again and stale events from the old helper are ignored.
    std::uint64_t m_ReadyGeneration = 0;
    // Written by the reader thread and read by Stop/SendControl. Keep it
    // atomic so shutdown/close never races with accept/read.
    std::atomic<int> m_ClientFd{-1};
    std::atomic<bool> m_Running{false};
    std::atomic<bool> m_ArmRequested{false};
    std::atomic<bool> m_ResetRequested{false};
    std::atomic<bool> m_Muted{false};
    std::atomic<std::uint64_t> m_ConnectionGeneration{0};
    // Set when a control write fails; the reader loop turns it into a
    // specific HELPER_WRITE_FAILED event.
    std::atomic<bool> m_WriteFailed{false};
    std::thread m_Reader;

    VoiceEventQueue m_Queue;

    // Reader-thread only.
    bool m_Armed = false;
    bool m_MuteApplied = false;
    int m_HeardLogged = 0;
    int m_LevelLogged = 0;
    std::string m_Buffer;
    std::string m_SessionId;
    std::string m_CurrentUtteranceId;
    std::string m_WakeUtteranceId;
    // Utterance ids from a session that has already ended. Late helper
    // events carrying one of these are dropped before they can wake or
    // submit into the next session.
    std::vector<std::string> m_RetiredUtteranceIds;
    std::uint64_t m_LastHelperSequence = 0;
    std::uint64_t m_LocalSequence = 0;
    std::uint64_t m_OutOfOrderEvents = 0;
    std::uint64_t m_SequenceGaps = 0;
    std::uint64_t m_ProtocolErrors = 0;
};

} // namespace klina::app
