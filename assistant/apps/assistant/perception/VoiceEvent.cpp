#include "apps/assistant/perception/VoiceEvent.h"

#include <cstdint>
#include <string>

#include "klina/common/Json.h"

namespace klina::app
{

const char* VoiceEventTypeName(VoiceEventType type)
{
    switch (type)
    {
    case VoiceEventType::Hello:
        return "Hello";
    case VoiceEventType::AudioDeviceReady:
        return "AudioDeviceReady";
    case VoiceEventType::AudioDeviceLost:
        return "AudioDeviceLost";
    case VoiceEventType::AudioCaptureStarted:
        return "AudioCaptureStarted";
    case VoiceEventType::AudioFrameStats:
        return "AudioFrameStats";
    case VoiceEventType::WakeWordDetected:
        return "WakeWordDetected";
    case VoiceEventType::ListenTimeout:
        return "ListenTimeout";
    case VoiceEventType::SpeechStarted:
        return "SpeechStarted";
    case VoiceEventType::SpeechEnded:
        return "SpeechEnded";
    case VoiceEventType::UtteranceFinalized:
        return "UtteranceFinalized";
    case VoiceEventType::AsrStarted:
        return "ASRStarted";
    case VoiceEventType::AsrPartial:
        return "ASRPartial";
    case VoiceEventType::AsrFinal:
        return "ASRFinal";
    case VoiceEventType::AsrError:
        return "ASRError";
    case VoiceEventType::Unknown:
        return "Unknown";
    }
    return "Unknown";
}

VoiceEventType ParseVoiceEventType(std::string_view name)
{
    if (name == "Hello")
    {
        return VoiceEventType::Hello;
    }
    if (name == "AudioDeviceReady")
    {
        return VoiceEventType::AudioDeviceReady;
    }
    if (name == "AudioDeviceLost")
    {
        return VoiceEventType::AudioDeviceLost;
    }
    if (name == "AudioCaptureStarted")
    {
        return VoiceEventType::AudioCaptureStarted;
    }
    if (name == "AudioFrameStats")
    {
        return VoiceEventType::AudioFrameStats;
    }
    if (name == "WakeWordDetected")
    {
        return VoiceEventType::WakeWordDetected;
    }
    if (name == "ListenTimeout")
    {
        return VoiceEventType::ListenTimeout;
    }
    if (name == "SpeechStarted")
    {
        return VoiceEventType::SpeechStarted;
    }
    if (name == "SpeechEnded")
    {
        return VoiceEventType::SpeechEnded;
    }
    if (name == "UtteranceFinalized")
    {
        return VoiceEventType::UtteranceFinalized;
    }
    if (name == "ASRStarted")
    {
        return VoiceEventType::AsrStarted;
    }
    if (name == "ASRPartial")
    {
        return VoiceEventType::AsrPartial;
    }
    if (name == "ASRFinal")
    {
        return VoiceEventType::AsrFinal;
    }
    if (name == "ASRError")
    {
        return VoiceEventType::AsrError;
    }
    return VoiceEventType::Unknown;
}

bool ParseVoiceEvent(std::string_view line, VoiceEvent& out,
                     std::string* error)
{
    common::JsonValue value;
    common::Error parse_error;
    if (!common::JsonValue::TryParse(line, value, &parse_error))
    {
        if (error != nullptr)
        {
            *error = "invalid JSON: " + parse_error.message;
        }
        return false;
    }
    if (!value.IsObject())
    {
        if (error != nullptr)
        {
            *error = "event is not a JSON object";
        }
        return false;
    }

    const std::string type_name = value.StringOr("type", std::string());
    if (type_name.empty())
    {
        if (error != nullptr)
        {
            *error = "event has no type";
        }
        return false;
    }

    VoiceEvent event;
    event.type = ParseVoiceEventType(type_name);
    event.type_name = type_name;
    if (event.type == VoiceEventType::Unknown)
    {
        // Keep the name for a structured log; the caller may safely ignore it.
        out = std::move(event);
        return true;
    }

    event.event_id = value.StringOr("event_id", std::string());
    event.session_id = value.StringOr("session_id", std::string());
    event.utterance_id = value.StringOr("utterance_id", std::string());
    event.turn_id = value.StringOr("turn_id", std::string());
    event.source = value.StringOr("source", std::string());
    event.timestamp_monotonic_ms =
        value.IntOr("timestamp_monotonic_ms", 0);
    event.timestamp_wall_ms = value.IntOr("timestamp_wall_ms", 0);
    event.duration_ms = value.IntOr("duration_ms", 0);
    const std::int64_t sequence = value.IntOr("sequence", 0);
    event.sequence = sequence > 0
        ? static_cast<std::uint64_t>(sequence)
        : 0;
    event.protocol = static_cast<int>(value.IntOr("protocol", 0));
    event.text = value.StringOr("text", std::string());
    event.full_text = value.StringOr("full_text", event.text);
    event.reason = value.StringOr("reason", std::string());
    event.error_code = value.StringOr("error_code",
                                      value.StringOr("error", std::string()));
    event.message = value.StringOr("message", std::string());
    event.dropped_frames = value.IntOr("dropped_frames", 0);
    event.is_final = value.BoolOr("is_final", false);

    const common::JsonValue* rms = value.Find("rms");
    if (rms != nullptr && rms->IsNumber())
    {
        event.rms = rms->AsDouble(0.0);
        event.has_rms = true;
    }

    out = std::move(event);
    return true;
}

} // namespace klina::app
