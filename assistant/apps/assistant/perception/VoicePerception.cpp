#include "apps/assistant/perception/VoicePerception.h"

#include <cctype>
#include <utility>

#include "klina/common/Uuid.h"

namespace klina::app
{

namespace
{

constexpr const char* kRecognizerUnavailableCode = "ASR_UNAVAILABLE";
constexpr const char* kRecognizerUnavailable =
    "语音识别不可用，请使用键盘输入。";
constexpr const char* kNothingHeardCode = "VOICE_EMPTY_UTTERANCE";
constexpr const char* kNothingHeard = "没有听清，请再说一遍。";

std::string Trim(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end
           && std::isspace(static_cast<unsigned char>(text[begin])))
    {
        ++begin;
    }
    while (end > begin
           && std::isspace(static_cast<unsigned char>(text[end - 1])))
    {
        --end;
    }
    return text.substr(begin, end - begin);
}

} // namespace

const char* VoiceStateName(VoiceState state)
{
    switch (state)
    {
    case VoiceState::Idle:
        return "idle";
    case VoiceState::AwaitingCommand:
        return "awaiting_command";
    case VoiceState::Capturing:
        return "capturing";
    }
    return "unknown";
}

common::Result<std::string> SimulatedVoiceRecognizer::Transcribe(
    const std::vector<AudioFrame>& segment)
{
    if (!m_Available)
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "simulated ASR is offline"));
    }
    if (!m_Scripted.empty())
    {
        std::string scripted = std::move(m_Scripted.front());
        m_Scripted.pop_front();
        return common::Result<std::string>::Ok(std::move(scripted));
    }

    std::string joined;
    for (const AudioFrame& frame : segment)
    {
        if (frame.transcript.empty())
        {
            continue;
        }
        if (!joined.empty())
        {
            joined += ' ';
        }
        joined += frame.transcript;
    }
    return common::Result<std::string>::Ok(std::move(joined));
}

VoicePerception::VoicePerception(IVoiceRecognizer& recognizer,
                                 VoicePerceptionConfig config,
                                 VoicePerceptionCallbacks callbacks)
    : m_Recognizer(recognizer)
    , m_Config(std::move(config))
    , m_Callbacks(std::move(callbacks))
{
}

std::string VoicePerception::Normalize(const std::string& text)
{
    std::string normalized;
    normalized.reserve(text.size());
    for (std::size_t i = 0; i < text.size();)
    {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80)
        {
            if (!std::isspace(c) && c != ',' && c != '.' && c != '!'
                && c != '?' && c != ';' && c != ':' && c != '"'
                && c != '\'' && c != '-')
            {
                normalized.push_back(static_cast<char>(std::tolower(c)));
            }
            ++i;
            continue;
        }

        // Strip the common full-width punctuation and ideographic space so
        // "嘿 克琳娜，" and "嘿，克琳娜" match the same wake phrase.
        if (i + 2 < text.size())
        {
            const unsigned char b = static_cast<unsigned char>(text[i + 1]);
            const unsigned char d = static_cast<unsigned char>(text[i + 2]);
            const bool fullwidth_punct =
                c == 0xEF && b == 0xBC
                && (d == 0x8C || d == 0x81 || d == 0x9F || d == 0x9B
                    || d == 0x9A || d == 0x8D);
            const bool cjk_punct =
                c == 0xE3 && b == 0x80
                && (d == 0x80 || d == 0x81 || d == 0x82);
            if (fullwidth_punct || cjk_punct)
            {
                i += 3;
                continue;
            }
        }
        normalized.push_back(text[i]);
        ++i;
    }
    return normalized;
}

bool VoicePerception::IsWakeFrame(const AudioFrame& frame) const
{
    if (frame.rms < m_Config.speech_threshold
        || frame.transcript.empty() || m_Config.wake_phrase.empty())
    {
        return false;
    }
    const std::string transcript = Normalize(frame.transcript);
    const std::string phrase = Normalize(m_Config.wake_phrase);
    return !phrase.empty() && transcript.find(phrase) != std::string::npos;
}

void VoicePerception::PushFrame(const AudioFrame& frame)
{
    switch (m_State)
    {
    case VoiceState::Idle:
        if (IsWakeFrame(frame))
        {
            m_Segment.clear();
            m_SilentFrames = 0;
            m_SpeechFrames = 0;
            m_State = VoiceState::AwaitingCommand;
            m_UtteranceId = common::Uuid::Generate().ToString();
            if (m_Callbacks.on_wake)
            {
                m_Callbacks.on_wake(m_UtteranceId);
            }
        }
        return;

    case VoiceState::AwaitingCommand:
        if (frame.rms >= m_Config.speech_threshold)
        {
            BeginCapture(frame);
        }
        return;

    case VoiceState::Capturing:
        if (frame.rms >= m_Config.silence_threshold)
        {
            m_Segment.push_back(frame);
            m_SilentFrames = 0;
            if (frame.rms >= m_Config.speech_threshold)
            {
                ++m_SpeechFrames;
            }
            if (static_cast<int>(m_Segment.size())
                >= m_Config.max_command_frames)
            {
                FinishCapture();
            }
        }
        else
        {
            ++m_SilentFrames;
            if (m_SilentFrames >= m_Config.hangover_frames)
            {
                FinishCapture();
            }
        }
        return;
    }
}

void VoicePerception::BeginCapture(const AudioFrame& frame)
{
    m_State = VoiceState::Capturing;
    m_Segment.clear();
    m_Segment.push_back(frame);
    m_SilentFrames = 0;
    m_SpeechFrames = 1;
}

void VoicePerception::FinishCapture()
{
    const std::vector<AudioFrame> segment = std::move(m_Segment);
    const int speech_frames = m_SpeechFrames;
    const std::string utterance_id = m_UtteranceId;
    m_Segment.clear();
    m_SilentFrames = 0;
    m_SpeechFrames = 0;

    // A cough or a door slam is not a command. Stay awake and keep listening.
    if (speech_frames < m_Config.min_speech_frames)
    {
        m_State = VoiceState::AwaitingCommand;
        return;
    }

    if (!m_Recognizer.Available())
    {
        EnterIdle();
        if (m_Callbacks.on_error)
        {
            m_Callbacks.on_error(kRecognizerUnavailableCode,
                                 kRecognizerUnavailable);
        }
        return;
    }

    const common::Result<std::string> transcribed =
        m_Recognizer.Transcribe(segment);
    if (!transcribed.ok())
    {
        EnterIdle();
        if (m_Callbacks.on_error)
        {
            m_Callbacks.on_error(kRecognizerUnavailableCode,
                                 kRecognizerUnavailable);
        }
        return;
    }

    // The simulator VAD owns utterance boundaries; only a completed segment
    // produces a final. Partial transcripts never reach the state machine.
    const std::string utterance = Trim(transcribed.Value());
    EnterIdle();
    if (utterance.empty())
    {
        if (m_Callbacks.on_error)
        {
            m_Callbacks.on_error(kNothingHeardCode, kNothingHeard);
        }
        return;
    }
    if (m_Callbacks.on_utterance)
    {
        m_Callbacks.on_utterance(utterance, utterance_id);
    }
}

void VoicePerception::EnterIdle()
{
    m_State = VoiceState::Idle;
    m_UtteranceId.clear();
    m_Segment.clear();
    m_SilentFrames = 0;
    m_SpeechFrames = 0;
}

void VoicePerception::Reset()
{
    EnterIdle();
}

} // namespace klina::app
