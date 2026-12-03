#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace klina::app
{

// Events emitted by the macOS speech helper. The wire format is one JSON
// object per line. Keep this parser independent of the socket so protocol
// compatibility can be tested without launching the helper or touching a
// microphone.
enum class VoiceEventType
{
    Unknown,
    Hello,
    AudioDeviceReady,
    AudioDeviceLost,
    AudioCaptureStarted,
    AudioFrameStats,
    WakeWordDetected,
    ListenTimeout,
    SpeechStarted,
    SpeechEnded,
    UtteranceFinalized,
    AsrStarted,
    AsrPartial,
    AsrFinal,
    AsrError,
};

const char* VoiceEventTypeName(VoiceEventType type);
VoiceEventType ParseVoiceEventType(std::string_view name);

struct VoiceEvent
{
    VoiceEventType type = VoiceEventType::Unknown;
    std::string type_name;

    std::string event_id;
    std::string session_id;
    std::string utterance_id;
    std::string turn_id;
    std::string source;

    std::int64_t timestamp_monotonic_ms = 0;
    std::int64_t timestamp_wall_ms = 0;
    std::int64_t duration_ms = 0;
    std::uint64_t sequence = 0;
    int protocol = 0;

    // ASR text is split into two fields:
    // - text: the new delta since the previous partial (for command assembly)
    // - full_text: the latest complete candidate (for diagnostics/display)
    // Final events carry the complete final text in both fields.
    std::string text;
    std::string full_text;
    std::string reason;
    std::string error_code;
    std::string message;

    double rms = 0.0;
    std::int64_t dropped_frames = 0;
    bool has_rms = false;
    bool is_final = false;
};

// Parses one JSON line emitted by the helper. Returns false only for malformed
// input or a missing/invalid `type`; unknown event names are returned as
// VoiceEventType::Unknown so callers can ignore them without failing.
bool ParseVoiceEvent(std::string_view line, VoiceEvent& out,
                     std::string* error = nullptr);

} // namespace klina::app
