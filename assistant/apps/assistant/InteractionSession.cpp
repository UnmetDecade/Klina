#include "apps/assistant/InteractionSession.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <string>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Log.h"
#include "klina/common/Utf8.h"
#include "klina/common/Uuid.h"

#include "apps/assistant/ReplyHonesty.h"
#include "frontend/scene/CourtesyGate.h"

namespace klina::app
{

namespace
{

constexpr float kListenTimeout = 8.0f;
constexpr float kAcceptanceTimeout = 2.0f;
// The synthesizer is pre-warmed at start-up, but a cold worker still loads
// the model in front of the first reply (roughly 6-9 s). Long answers take
// roughly real time to synthesize, so the deadline starts at 30 s and grows
// with the text; the worker itself gives up after 180 s.
constexpr float kSynthesisTimeout = 30.0f;
constexpr float kSynthesisSecondsPerByte = 0.2f;
constexpr float kMaxSynthesisTimeout = 180.0f;
constexpr float kPlaybackGrace = 5.0f;
// Between chunks the player is silent while the worker finishes the next
// sentence. One Kokoro pass costs seconds, so allow a generous gap before the
// reply is abandoned; the wait is mid-answer, not before it, so it is rare.
constexpr float kChunkWaitTimeout = 20.0f;
// The daemon keeps one event queue that every front end drains. TurnAccepted
// is therefore not guaranteed to arrive here: the console (klina_say) may take
// it while this desktop takes the Progress/Reply/Completed that follow. Adopt
// the first recent event seen for an unknown turn instead of requiring the
// accepted event. A visual turn can take minutes, and the window may only be
// opened after it started, so the age window must cover a whole long turn
// rather than just a hand-off. Older history is still refused.
constexpr std::chrono::minutes kAdoptMaxEventAge{5};
// After a reply the session stays reachable without a wake word: two seconds
// of silence first (so the tail of the answer is never captured as a
// command), then a five-second listening window before standby.
constexpr float kFollowUpDelay = 2.0f;
constexpr float kFollowUpWindow = 5.0f;
// StartListening would log a fresh voice session; the follow-up reuses this
// synthetic mode so logs and diagnostics can tell the two apart.
constexpr const char* kFollowUpMode = "follow_up";
constexpr float kVisualSmoothing = 5.0f;
constexpr float kLevelSmoothing = 14.0f;
constexpr std::size_t kMaxPresentationEvents = 16;
constexpr float kErrorDecayPerSecond = 0.55f;
constexpr const char* kReplyWavPrefix = "/tmp/klina_reply_";
constexpr const char* kFailureSpeech = "抱歉，处理失败了。";
constexpr const char* kCancelSpeech = "已取消。";
// Visual-first output gate. The decision window is short because the desktop
// shell answers on the next frame; a shell that never answers must not leave
// the answer invisible forever. The first-frame deadline is generous because a
// cold web load or a large KHSE document is compiled in front of the user.
constexpr float kVisualGateDecisionTimeout = 0.5f;
constexpr float kVisualGateWarnAt = 5.0f;
constexpr float kVisualGateTimeout = 20.0f;
// A window that cannot show the artifact is not a failed render. While the
// shell reports the surface unverifiable (hidden, minimised, occluded), the
// first-frame deadline pauses, but the wait stays bounded: at most this much
// paused time and this much wall-clock time. Either ceiling fails open with a
// note that says the visual is unverified, never that a frame was shown.
constexpr float kVisualGateMaxPaused = 45.0f;
constexpr float kVisualGateWallTimeout = 60.0f;
// Text is released on the first rendered frame; audio follows one frame later
// so the front stage is always visual -> text -> voice.
constexpr float kVisualGateSpeechLead = 0.15f;
constexpr const char* kVisualGateFailureNote =
    "视觉内容未能正常显示，以下为文字说明。";

// Short-term wake detection is a transcript fallback, not a dedicated
// acoustic detector. The assistant's name is only ever spelled 克琳娜; the
// variants here are the same name with the usual spoken prefixes, never an
// alternate spelling.
const char* const kWakeTokens[] = {
    "嘿，克琳娜", "嗨，克琳娜", "黑，克琳娜", "海，克琳娜",
    "你好，克琳娜", "嘿克琳娜", "嗨克琳娜", "黑克琳娜",
    "海克琳娜", "你好克琳娜", "克琳娜",
};

const char* const kEdgePunctuation[] = {
    "，", "。", "！", "？", "、", "；", "：", "“", "”", "‘",
    "’", "（",  "）", "《", "》", "…", "—", "·",
};

float Approach(float value, float target, float rate, float dt)
{
    const float k = 1.0f - std::exp(-rate * dt);
    return value + (target - value) * k;
}

std::size_t EdgeLength(const std::string& text, std::size_t position)
{
    if (position >= text.size())
    {
        return 0;
    }
    const unsigned char value = static_cast<unsigned char>(text[position]);
    if (value < 0x80)
    {
        return (std::isspace(value) != 0 || std::ispunct(value) != 0) ? 1 : 0;
    }
    for (const char* token : kEdgePunctuation)
    {
        const std::size_t length = std::char_traits<char>::length(token);
        if (position + length <= text.size()
            && text.compare(position, length, token) == 0)
        {
            return length;
        }
    }
    return 0;
}

std::string TrimVoiceText(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end)
    {
        const std::size_t length = EdgeLength(text, begin);
        if (length == 0)
        {
            break;
        }
        begin += length;
    }
    while (end > begin)
    {
        const unsigned char last = static_cast<unsigned char>(text[end - 1]);
        if (last < 0x80)
        {
            if (std::isspace(last) != 0 || std::ispunct(last) != 0)
            {
                --end;
                continue;
            }
            break;
        }
        bool matched = false;
        for (const char* token : kEdgePunctuation)
        {
            const std::size_t length = std::char_traits<char>::length(token);
            if (end >= begin + length
                && text.compare(end - length, length, token) == 0)
            {
                end -= length;
                matched = true;
                break;
            }
        }
        if (!matched)
        {
            break;
        }
    }
    return text.substr(begin, end - begin);
}

std::string ExtractCommand(const std::string& text)
{
    const std::string trimmed = TrimVoiceText(text);

    // Strip a leading wake token only. Searching anywhere would truncate a
    // real command that happens to contain the assistant's name.
    std::size_t earliest = std::string::npos;
    std::size_t earliest_end = std::string::npos;
    for (const char* token : kWakeTokens)
    {
        const std::size_t length = std::char_traits<char>::length(token);
        const std::size_t position = trimmed.find(token);
        if (position != std::string::npos
            && (earliest == std::string::npos || position < earliest))
        {
            earliest = position;
            earliest_end = position + length;
        }
    }
    if (earliest == std::string::npos)
    {
        return trimmed;
    }

    const std::string prefix = TrimVoiceText(trimmed.substr(0, earliest));
    // Accept harmless leading fillers ("嗯，嘿克琳娜...") but never strip the
    // name when it appears inside a substantive command.
    const bool filler_only =
        prefix.empty() || prefix == "嗯" || prefix == "啊" || prefix == "呃"
        || prefix == "哦" || prefix == "喂";
    if (!filler_only)
    {
        return trimmed;
    }
    return TrimVoiceText(trimmed.substr(earliest_end));
}

bool IsMeaningfulCommand(const std::string& text)
{
    std::size_t codepoints = 0;
    for (std::size_t index = 0; index < text.size(); ++index)
    {
        const unsigned char value = static_cast<unsigned char>(text[index]);
        if ((value & 0xC0) != 0x80)
        {
            ++codepoints;
        }
    }
    return codepoints >= 2;
}

std::string NewReplyWavPath()
{
    return std::string(kReplyWavPrefix)
        + common::Uuid::Generate().ToString() + ".wav";
}

// Splits a long reply at sentence ends so the voice can start after the first
// sentence instead of after the whole answer is synthesized. Short replies
// stay a single clip: the synthesizer already handles them in one pass, and
// one call leaves no seam between parts.
std::vector<std::string> SplitSpeech(const std::string& text)
{
    constexpr std::size_t kChunkMinTotalBytes = 120; // shorter: one clip
    constexpr std::size_t kChunkTargetBytes = 150;
    constexpr std::size_t kMaxChunks = 10;
    std::vector<std::string> chunks;
    if (text.size() < kChunkMinTotalBytes)
    {
        chunks.push_back(text);
        return chunks;
    }

    const auto codepoint_length = [](unsigned char lead) -> std::size_t
    {
        if ((lead & 0x80u) == 0u)
        {
            return 1;
        }
        if ((lead & 0xE0u) == 0xC0u)
        {
            return 2;
        }
        if ((lead & 0xF0u) == 0xE0u)
        {
            return 3;
        }
        if ((lead & 0xF8u) == 0xF0u)
        {
            return 4;
        }
        return 1;
    };

    std::vector<std::string> sentences;
    std::size_t start = 0;
    std::size_t index = 0;
    while (index < text.size())
    {
        const std::size_t width = codepoint_length(
            static_cast<unsigned char>(text[index]));
        if (index + width > text.size())
        {
            break;
        }
        bool ends = false;
        if (width == 1)
        {
            const char c = text[index];
            ends = c == '.' || c == '!' || c == '?' || c == '\n';
        }
        else
        {
            const std::string point = text.substr(index, width);
            ends = point == "。" || point == "！" || point == "？"
                || point == "；";
        }
        index += width;
        if (ends)
        {
            sentences.push_back(text.substr(start, index - start));
            start = index;
        }
    }
    if (start < text.size())
    {
        sentences.push_back(text.substr(start));
    }
    if (sentences.size() <= 1)
    {
        chunks.push_back(text);
        return chunks;
    }

    // The first chunk is exactly the first sentence so playback starts as soon
    // as possible; later chunks gather sentences up to the target size.
    std::string current;
    for (std::size_t sentence = 0; sentence < sentences.size(); ++sentence)
    {
        current += sentences[sentence];
        if (chunks.empty() || current.size() >= kChunkTargetBytes)
        {
            chunks.push_back(current);
            current.clear();
        }
        if (chunks.size() >= kMaxChunks)
        {
            for (++sentence; sentence < sentences.size(); ++sentence)
            {
                current += sentences[sentence];
            }
            break;
        }
    }
    if (!current.empty())
    {
        chunks.push_back(current);
    }
    return chunks;
}

} // namespace

const char* PresentationPhaseName(AssistantPresentationState::Phase phase)
{
    switch (phase)
    {
    case AssistantPresentationState::Phase::Idle:
        return "idle";
    case AssistantPresentationState::Phase::Listening:
        return "listening";
    case AssistantPresentationState::Phase::Thinking:
        return "thinking";
    case AssistantPresentationState::Phase::Speaking:
        return "speaking";
    case AssistantPresentationState::Phase::Exploring:
        return "exploring";
    }
    return "unknown";
}

const char* PresentationTaskPhaseName(
    AssistantPresentationState::TaskPhase phase)
{
    switch (phase)
    {
    case AssistantPresentationState::TaskPhase::None:
        return "none";
    case AssistantPresentationState::TaskPhase::Accepted:
        return "accepted";
    case AssistantPresentationState::TaskPhase::Running:
        return "running";
    case AssistantPresentationState::TaskPhase::Completed:
        return "completed";
    case AssistantPresentationState::TaskPhase::Failed:
        return "failed";
    case AssistantPresentationState::TaskPhase::Cancelled:
        return "cancelled";
    }
    return "unknown";
}

const char* VisualGateStateName(VisualGateState state)
{
    switch (state)
    {
    case VisualGateState::NotRequired:
        return "not_required";
    case VisualGateState::AwaitingDecision:
        return "awaiting_decision";
    case VisualGateState::Preparing:
        return "preparing";
    case VisualGateState::WaitingFirstFrame:
        return "waiting_first_frame";
    case VisualGateState::Ready:
        return "ready";
    case VisualGateState::Failed:
        return "failed";
    }
    return "unknown";
}

const char* PresentationEventKindName(PresentationEventKind kind)
{
    switch (kind)
    {
    case PresentationEventKind::DeviceActivity:
        return "device_activity";
    case PresentationEventKind::TaskProgress:
        return "task_progress";
    case PresentationEventKind::Error:
        return "error";
    }
    return "unknown";
}

void InteractionSession::EmitPresentationEvent(PresentationEventKind kind,
                                               const std::string& text,
                                               float intensity)
{
    PresentationEvent event;
    event.kind = kind;
    event.text = text;
    event.intensity = std::clamp(intensity, 0.0f, 1.0f);
    event.turn_id = m_Presentation.activeTurn;
    m_PresentationEvents.push_back(std::move(event));
    if (m_PresentationEvents.size() > kMaxPresentationEvents)
    {
        m_PresentationEvents.erase(m_PresentationEvents.begin());
    }
    if (kind == PresentationEventKind::Error)
    {
        m_ErrorPulse = 1.0f;
    }
}

std::vector<PresentationEvent> InteractionSession::TakePresentationEvents()
{
    std::vector<PresentationEvent> drained =
        std::move(m_PresentationEvents);
    m_PresentationEvents.clear();
    return drained;
}

InteractionSession::InteractionSession(
    client::IAssistantClient& client,
    std::unique_ptr<voice::ISpeechSynthesizer> synthesizer,
    std::unique_ptr<voice::IAudioPlayer> player, bool record_timeline)
    : m_Client(client)
    , m_Synthesizer(std::move(synthesizer))
    , m_Player(std::move(player))
    , m_Timeline(record_timeline ? TurnTimeline::ResolvePath()
                                 : std::string())
    , m_SessionId(domain::SessionId(common::Uuid::Generate()))
{
    // Load the TTS model while the window is still opening instead of in
    // front of the user's first answer.
    if (m_Synthesizer)
    {
        m_Synthesizer->WarmUp();
    }
}

InteractionSession::~InteractionSession()
{
    if (m_Player)
    {
        m_Player->Stop();
    }
    if (m_Speech)
    {
        m_Speech->cancel.store(true);
    }
    if (m_Synthesis.valid())
    {
        m_Synthesis.wait();
    }
    for (std::future<void>& retired : m_RetiredSynthesis)
    {
        if (retired.valid())
        {
            retired.wait();
        }
    }
}

void InteractionSession::RetireSynthesis()
{
    if (m_Speech)
    {
        // The worker checks this between chunks; the in-flight Kokoro request
        // still completes, so the future is parked instead of waited on.
        m_Speech->cancel.store(true);
    }
    if (m_Synthesis.valid())
    {
        m_RetiredSynthesis.push_back(std::move(m_Synthesis));
    }
    // Drop the previous turn's chunks. Keeping the shared pointer let
    // PollSynthesis read its already-finished ready flags on the next turn,
    // which logged "TTS ready" immediately after adopting an external turn.
    m_Speech.reset();
    m_SynthesisPending = false;
}

void InteractionSession::NoteTtsEvidence(bool ok, std::string error)
{
    const std::uint64_t nowMs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    if (ok)
    {
        m_Presentation.last_tts_success_ms = nowMs;
        m_Presentation.last_tts_error.clear();
    }
    else
    {
        m_Presentation.last_tts_error_ms = nowMs;
        m_Presentation.last_tts_error = std::move(error);
    }
}

void InteractionSession::PollSynthesis()
{
    // Readiness must not be gated on m_SynthesisPending. The worker can set
    // ready[0] and finish between the flag check and the future check below;
    // clearing pending then used to hide the first chunk forever, leaving the
    // session stuck in Thinking. The flags are the source of truth.
    if (m_Speech && !m_AudioReady && !m_SpeakFailed)
    {
        bool firstReady = false;
        bool firstFailed = false;
        {
            std::lock_guard<std::mutex> lock(m_Speech->mutex);
            firstReady = m_Speech->ready[0];
            firstFailed = m_Speech->failed[0];
        }
        if (firstReady)
        {
            // Only the first chunk gates thinking -> speaking; the worker keeps
            // synthesizing the rest while it plays.
            m_AudioReady = true;
            NoteTtsEvidence(true, std::string());
            LOG_INFO("Interaction: TTS ready (chunk 1/"
                     << m_Speech->paths.size() << ")");
        }
        else if (firstFailed)
        {
            RetireSynthesis();
            m_AudioReady = false;
            m_SpeakFailed = true;
            NoteTtsEvidence(false, "TTS synthesis failed");
            m_Presentation.last_error_code = "TTS_SYNTHESIS_FAILED";
            EmitPresentationEvent(PresentationEventKind::Error,
                                  "语音合成失败", 1.0f);
            LOG_INFO("Interaction: TTS failed");
            if (IsTerminal(m_Presentation.taskPhase) && !m_PlayingAudio)
            {
                ReturnToIdle();
            }
        }
    }

    if (m_SynthesisPending && m_Synthesis.valid()
        && m_Synthesis.wait_for(std::chrono::seconds(0))
               == std::future_status::ready)
    {
        m_Synthesis.get();
        m_SynthesisPending = false;
    }

    for (auto it = m_RetiredSynthesis.begin();
         it != m_RetiredSynthesis.end();)
    {
        if (it->valid()
            && it->wait_for(std::chrono::seconds(0))
                   == std::future_status::ready)
        {
            it->get();
            it = m_RetiredSynthesis.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

bool InteractionSession::IsTerminal(
    AssistantPresentationState::TaskPhase phase) const
{
    return phase == AssistantPresentationState::TaskPhase::Completed
        || phase == AssistantPresentationState::TaskPhase::Failed
        || phase == AssistantPresentationState::TaskPhase::Cancelled;
}

bool InteractionSession::HasActiveTask() const
{
    return m_Presentation.taskPhase
            == AssistantPresentationState::TaskPhase::Accepted
        || m_Presentation.taskPhase
            == AssistantPresentationState::TaskPhase::Running;
}

void InteractionSession::SetPhase(AssistantPresentationState::Phase phase)
{
    if (m_Presentation.phase == phase)
    {
        return;
    }
    m_Presentation.phase = phase;
    m_PhaseTime = 0.0f;
    // Speech activity belongs to the phase that observed it; a new phase
    // starts with a clean clock.
    m_UserSpeaking = false;
    LOG_INFO("Interaction: " << PresentationPhaseName(phase));
}

void InteractionSession::ResetAudio()
{
    if (m_Player)
    {
        m_Player->Stop();
    }
    if (m_Speech)
    {
        m_Speech->cancel.store(true); // let the worker stop between chunks
    }
    m_PlayingAudio = false;
    m_Presentation.audioPlaying = false;
    m_RawLevel = 0.0f;
    m_Presentation.audioLevel = 0.0f;
    m_CurrentChunk = 0;
    m_ChunkElapsed = 0.0f;
    m_StallElapsed = 0.0f;
}

float InteractionSession::SpeechProgress() const
{
    if (!m_PlayingAudio || !m_Player || !m_Speech
        || m_Speech->lengths.empty())
    {
        return -1.0f;
    }
    // Chunks are weighted by text length, which tracks the spoken duration
    // closely enough for scene staging: progress = bytes delivered / total.
    const std::size_t count = m_Speech->lengths.size();
    const std::size_t index = std::min(m_CurrentChunk, count - 1);
    std::size_t total = 0;
    std::size_t before = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        total += m_Speech->lengths[i];
        if (i < index)
        {
            before += m_Speech->lengths[i];
        }
    }
    const float within = std::clamp(m_Player->Progress(), 0.0f, 1.0f);
    const float weight = static_cast<float>(m_Speech->lengths[index]);
    const float progress =
        (static_cast<float>(before) + within * weight)
        / static_cast<float>(std::max<std::size_t>(total, 1));
    return std::clamp(progress, 0.0f, 1.0f);
}

void InteractionSession::StartListening(const std::string& utterance_id,
                                        const std::string& wake_mode)
{
    m_VoiceSessionId = common::Uuid::Generate().ToString();
    m_CurrentUtteranceId = utterance_id;
    m_WakeMode = wake_mode.empty() ? "unknown" : wake_mode;
    m_AwaitingAcceptance = false;
    m_AcceptanceElapsed = 0.0f;
    // A new voice turn always ends exploration, even when it was triggered
    // from inside the exploring state. Its clock must not survive the turn.
    m_ExplorationElapsed = 0.0f;
    m_Presentation.voice_session_id = m_VoiceSessionId;
    m_Presentation.utterance_id = m_CurrentUtteranceId;
    m_Presentation.wake_mode = m_WakeMode;
    m_Presentation.last_error_code.clear();
    // The previous answer's live text belongs to the previous turn. The
    // durable scene/lastSpeech stays untouched until a new reply replaces it.
    m_Presentation.visibleText.clear();
    ResetVisualGate();
    SetPhase(AssistantPresentationState::Phase::Listening);
    EmitPresentationEvent(PresentationEventKind::TaskProgress,
                          "开始聆听", 0.20f);
    LOG_INFO("Wake word: 嘿，克琳娜 (mode=" << m_WakeMode
                                            << ", utterance="
                                            << m_CurrentUtteranceId << ")");
}

void InteractionSession::Wake()
{
    Wake(std::string(), "keyboard");
}

void InteractionSession::Wake(const std::string& utterance_id,
                              const std::string& wake_mode)
{
    if (m_Presentation.phase == AssistantPresentationState::Phase::Thinking
        || m_Presentation.phase
            == AssistantPresentationState::Phase::Speaking)
    {
        // Barge-in. The microphone is muted only while audio is playing, so a
        // voice wake can arrive during Thinking and a keyboard wake can arrive
        // at any time. Both stop the current turn before listening for the
        // replacement command: the old task is cancelled through the client
        // and the audio queue is dropped, never left playing underneath.
        if (m_AwaitingAcceptance)
        {
            // The turn has not reached a task id yet; cancelling now would
            // leave an orphan. Let the acceptance timeout own that edge.
            LOG_INFO("Interaction: wake ignored while awaiting TurnAccepted");
            return;
        }
        LOG_INFO("Interaction: wake interrupts "
                 << PresentationPhaseName(m_Presentation.phase));
        Cancel();
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "已打断", 0.5f);
        StartListening(utterance_id, wake_mode);
        return;
    }
    if (m_AwaitingAcceptance)
    {
        LOG_INFO("Interaction: wake ignored while awaiting TurnAccepted");
        return;
    }
    if (m_Presentation.phase
        == AssistantPresentationState::Phase::Listening)
    {
        // A real wake supersedes the post-reply window: the new session gets
        // the normal listen timeout instead of the five-second follow-up.
        ClearFollowUp();
        // Keyboard wake during a voice session starts a fresh keyboard
        // session; otherwise the old voice utterance id would reject the
        // helper's new final.
        if (utterance_id.empty() && wake_mode == "keyboard"
            && !m_CurrentUtteranceId.empty())
        {
            StartListening(std::string(), "keyboard");
            return;
        }
        m_PhaseTime = 0.0f;
        if (!utterance_id.empty())
        {
            m_CurrentUtteranceId = utterance_id;
            m_Presentation.utterance_id = utterance_id;
        }
        if (!wake_mode.empty())
        {
            m_WakeMode = wake_mode;
            m_Presentation.wake_mode = wake_mode;
        }
        LOG_INFO("Interaction: repeated wake extends listening");
        return;
    }

    // A wake word always ends the post-reply window; the new session takes
    // its own utterance id and timer.
    ClearFollowUp();
    StartListening(utterance_id, wake_mode);
}

void InteractionSession::RejectCommand(const std::string& code,
                                       const std::string& message)
{
    m_Presentation.last_error_code = code;
    EmitPresentationEvent(PresentationEventKind::Error, message, 1.0f);
    LOG_WARN("Interaction: command rejected (" << code << ")");
}

void InteractionSession::Submit(const std::string& utterance)
{
    SubmitFinal(utterance, m_CurrentUtteranceId);
}

void InteractionSession::SubmitFinal(const std::string& utterance,
                                     const std::string& utterance_id)
{
    if (m_Presentation.phase
        != AssistantPresentationState::Phase::Listening)
    {
        LOG_INFO("Interaction: final ignored outside listening");
        return;
    }
    if (m_AwaitingAcceptance)
    {
        LOG_INFO("Interaction: final ignored while awaiting TurnAccepted");
        return;
    }
    if (!utterance_id.empty() && !m_CurrentUtteranceId.empty()
        && utterance_id != m_CurrentUtteranceId)
    {
        LOG_INFO("Interaction: stale final ignored (utterance="
                 << utterance_id << ", current=" << m_CurrentUtteranceId
                 << ")");
        return;
    }

    const std::string command = ExtractCommand(utterance);
    if (!IsMeaningfulCommand(command))
    {
        RejectCommand("VOICE_EMPTY_UTTERANCE",
                      "没有听清，请再说一遍。");
        LOG_INFO("Interaction: empty/wake-only final rejected ("
                 << utterance.size() << " bytes)");
        return;
    }

    if (!utterance_id.empty())
    {
        m_CurrentUtteranceId = utterance_id;
        m_Presentation.utterance_id = utterance_id;
    }

    // Never log the recognized command text by default; length is enough to
    // correlate with the voice event logs.
    LOG_INFO("Command accepted (" << command.size() << " bytes, utterance="
                                  << m_CurrentUtteranceId << ")");

    client::SubmitTurnRequest request;
    request.session_id = m_SessionId;
    request.utterance = command;
    request.correlation_id =
        domain::CorrelationId(common::Uuid::Generate());

    const common::Result<client::TurnHandle> result =
        m_Client.SubmitTurn(request);
    if (!result.ok())
    {
        LOG_ERROR("Interaction: submit failed: "
                  << result.GetError().message);
        RejectCommand("TURN_SUBMIT_FAILED",
                      "提交失败：" + result.GetError().message);
        m_PhaseTime = 0.0f;
        return;
    }

    ResetAudio();
    RetireSynthesis();
    m_AudioReady = false;
    m_TerminalSeen = false;
    m_ReplyReady = false;
    m_SpeakAttempted = false;
    m_SpeakFailed = false;
    m_SynthesisElapsed = 0.0f;
    m_PlaybackLimit = 0.0f;
    m_Presentation.activeTurn = result.Value().turn_id;
    m_ActiveTask = result.Value().task_id;
    m_Timeline.Begin(m_SessionId.Value().ToString(),
                     result.Value().turn_id.Value().ToString(), "submit");
    m_PendingFinishStatus.clear();
    m_Presentation.taskPhase =
        AssistantPresentationState::TaskPhase::Accepted;
    m_Presentation.lastSpeech.clear();
    m_Presentation.visibleText.clear();
    m_Presentation.lastCommand = command;
    m_Presentation.lastPayloadJson = "{}";
    // A publication belongs to the turn that produced it; a new turn starts
    // with no candidate, so an old artifact can never be prepared for it.
    m_Presentation.publishedDisplayJson.clear();
    ++m_Presentation.publishedDisplaySeq;
    m_PublishedVersionKeys.clear();
    m_AwaitingAcceptance = true;
    m_AcceptanceElapsed = 0.0f;
    m_PhaseTime = 0.0f;
    ClearFollowUp();
    LOG_INFO("Interaction: turn submitted, awaiting TurnAccepted");
}

void InteractionSession::VoiceError(const std::string& code,
                                    const std::string& message)
{
    const bool dictation_off =
        code == "ASR_RECOGNITION_ERROR"
        && (message.find("Dictation") != std::string::npos
            || message.find("听写") != std::string::npos);
    if (dictation_off)
    {
        // The helper retries on every detected utterance; say what is wrong
        // once instead of repeating the same warning, and do not pulse the
        // hologram with an error event every few seconds.
        if (m_AsrUnavailableReported)
        {
            LOG_DEBUG("Interaction: voice error " << code << ": " << message);
            return;
        }
        m_AsrUnavailableReported = true;
        LOG_WARN("Voice: 系统听写未开启，语音指令无法识别。请打开 系统设置 > "
                 "键盘 > 听写（并启用 Siri）后重试。");
    }
    else
    {
        LOG_WARN("Interaction: voice error " << code << ": " << message);
    }
    m_Presentation.last_error_code = code.empty() ? "VOICE_ERROR" : code;
    EmitPresentationEvent(PresentationEventKind::Error,
                          code.empty() ? message : code + ": " + message,
                          1.0f);
    if (m_Presentation.phase
            == AssistantPresentationState::Phase::Listening
        && !m_AwaitingAcceptance && !HasActiveTask())
    {
        ReturnToIdle();
    }
}

void InteractionSession::BeginSynthesis(const std::string& speech)
{
    ResetAudio();
    RetireSynthesis();
    m_Presentation.lastSpeech = speech;
    m_AudioReady = false;
    m_ReplyReady = true;
    m_SpeakAttempted = false;
    m_SpeakFailed = false;
    m_SynthesisElapsed = 0.0f;
    m_PlaybackLimit = 0.0f;
    m_Speech.reset();
    m_CurrentChunk = 0;
    SetPhase(AssistantPresentationState::Phase::Thinking);

    if (!m_Synthesizer)
    {
        m_SpeakFailed = true;
        NoteTtsEvidence(false, "TTS engine is not available");
        m_Presentation.last_error_code = "TTS_UNAVAILABLE";
        EmitPresentationEvent(PresentationEventKind::Error,
                              "语音合成不可用", 1.0f);
        if (IsTerminal(m_Presentation.taskPhase))
        {
            ReturnToIdle();
        }
        return;
    }

    // A long answer is spoken sentence by sentence so thinking lasts only as
    // long as the first sentence takes to synthesize; the rest keeps arriving
    // while the voice is already playing. Paths and lengths are fixed up front
    // (they are immutable once the worker starts) and only ready/failed are
    // filled in from the worker thread.
    const std::vector<std::string> chunks = SplitSpeech(speech);
    auto state = std::make_shared<SpeechChunks>();
    state->paths.reserve(chunks.size());
    state->lengths.reserve(chunks.size());
    for (const std::string& chunk : chunks)
    {
        state->paths.push_back(NewReplyWavPath());
        state->lengths.push_back(chunk.size());
    }
    state->ready.assign(chunks.size(), false);
    state->failed.assign(chunks.size(), false);
    m_Speech = state;
    if (chunks.size() > 1)
    {
        LOG_INFO("Interaction: reply split into " << chunks.size()
                                                  << " TTS chunks");
    }

    m_Synthesis = std::async(
        std::launch::async,
        [synthesizer = m_Synthesizer.get(), state, chunks]
        {
            for (std::size_t index = 0; index < chunks.size(); ++index)
            {
                if (state->cancel.load())
                {
                    return;
                }
                const bool ok =
                    synthesizer->Synthesize(chunks[index], state->paths[index]);
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    if (ok)
                    {
                        state->ready[index] = true;
                    }
                    else
                    {
                        state->failed[index] = true;
                    }
                }
                if (!ok)
                {
                    return; // a later chunk would only shift the gap
                }
            }
        });
    m_SynthesisPending = true;
}

bool InteractionSession::StartChunk(std::size_t index)
{
    if (!m_Player || !m_Speech || index >= m_Speech->paths.size())
    {
        return false;
    }
    if (!m_Player->Play(m_Speech->paths[index]))
    {
        return false;
    }
    m_CurrentChunk = index;
    m_ChunkElapsed = 0.0f;
    m_StallElapsed = 0.0f;
    m_FallbackDuration = std::clamp(
        1.5f + 0.22f * static_cast<float>(m_Speech->lengths[index]),
        2.5f, 10.0f);
    // The safety net must never truncate real audio: a synthesized chunk can
    // run well past ten seconds, so prefer the clip's own duration when the
    // player knows it and only fall back to the text estimate otherwise.
    const float clip_duration = m_Player->Duration();
    const float expected = clip_duration > 0.0f ? clip_duration
                                                : m_FallbackDuration;
    m_PlaybackLimit = std::max(15.0f, expected + kPlaybackGrace);
    return true;
}

bool InteractionSession::AdvanceChunk()
{
    if (!m_Speech)
    {
        return false;
    }
    const std::size_t next = m_CurrentChunk + 1;
    if (next >= m_Speech->paths.size())
    {
        return false; // that was the last clipped sentence
    }
    bool ready = false;
    bool failed = false;
    {
        std::lock_guard<std::mutex> lock(m_Speech->mutex);
        ready = m_Speech->ready[next];
        failed = m_Speech->failed[next];
    }
    if (failed)
    {
        m_Speech->cancel.store(true);
        return false;
    }
    if (!ready)
    {
        return true; // still synthesizing; the caller waits
    }
    if (!StartChunk(next))
    {
        m_Speech->cancel.store(true);
        return false;
    }
    return false;
}

bool InteractionSession::BeginSpeaking()
{
    if (!m_GateStatus.speechAllowed)
    {
        // Defensive: the thinking gate already waits, but no caller may start
        // audio before the visual front stage has been released.
        return false;
    }
    m_SpeakAttempted = true;
    if (!m_AudioReady || !m_Player)
    {
        m_SpeakFailed = true;
        NoteTtsEvidence(false, "TTS audio is not ready");
        m_Presentation.last_error_code = "TTS_PLAYBACK_FAILED";
        EmitPresentationEvent(PresentationEventKind::Error,
                              "语音播放不可用", 1.0f);
        LOG_WARN("Interaction: TTS audio unavailable; speaking not entered");
        if (IsTerminal(m_Presentation.taskPhase))
        {
            ReturnToIdle();
        }
        return false;
    }

    if (!StartChunk(0))
    {
        m_SpeakFailed = true;
        NoteTtsEvidence(false, "audio player rejected the reply");
        m_Presentation.last_error_code = "TTS_PLAYBACK_FAILED";
        EmitPresentationEvent(PresentationEventKind::Error,
                              "语音播放启动失败", 1.0f);
        LOG_WARN("Interaction: audio player rejected the reply");
        if (IsTerminal(m_Presentation.taskPhase))
        {
            ReturnToIdle();
        }
        return false;
    }

    // Speaking is entered only after Play reports that playback started.
    m_PlayingAudio = true;
    m_Presentation.audioPlaying = true;
    m_RawLevel = 0.0f;
    SetPhase(AssistantPresentationState::Phase::Speaking);
    m_Timeline.MarkSpeech();
    EmitPresentationEvent(PresentationEventKind::TaskProgress,
                          "播放开始", 0.20f);
    return true;
}

void InteractionSession::FinishAudio()
{
    m_PlayingAudio = false;
    m_Presentation.audioPlaying = false;
    m_RawLevel = 0.0f;
    m_ReplyReady = false;
    EmitPresentationEvent(PresentationEventKind::TaskProgress,
                          "播放结束", 0.20f);

    if (IsTerminal(m_Presentation.taskPhase))
    {
        // The answer has been delivered: exploration and the follow-up delay
        // are post-answer experiences that no longer belong to this turn.
        SettleTimeline();
        // Exploration is a post-answer experience: it needs an installed
        // scene and only starts after the voice has finished. A courtesy
        // exchange never has a scene, and an answer whose scene failed keeps
        // the old standby behaviour instead of opening an empty room.
        if (m_ExplorationEnabled && m_SceneAvailable
            && !scene::IsCourtesyExchange(m_Presentation.lastCommand,
                                          m_Presentation.lastSpeech))
        {
            BeginExploration();
        }
        else
        {
            BeginFollowUp();
        }
    }
    else
    {
        SetPhase(AssistantPresentationState::Phase::Thinking);
    }
}

void InteractionSession::BeginFollowUp()
{
    ClearFollowUp();
    ResetAudio();
    // The turn is over, but the session stays warm: clear the task ownership
    // exactly like ReturnToIdle so a follow-up command starts a clean turn,
    // then park in Idle until the delay elapses.
    m_Presentation.activeTurn = domain::TurnId{};
    m_ActiveTask = domain::TaskId{};
    m_Presentation.taskPhase = AssistantPresentationState::TaskPhase::None;
    m_AwaitingAcceptance = false;
    m_AcceptanceElapsed = 0.0f;
    m_TerminalSeen = false;
    m_ReplyReady = false;
    m_SpeakAttempted = false;
    m_SpeakFailed = false;
    m_SynthesisElapsed = 0.0f;
    m_PlaybackLimit = 0.0f;
    ResetVisualGate();
    SetPhase(AssistantPresentationState::Phase::Idle);
    m_FollowUp = true;
    m_FollowUpOpen = false;
    m_FollowUpElapsed = 0.0f;
    // A wake-up courtesy reply has no scene and no content to protect from
    // the microphone tail: drop straight into listening. Substantive answers
    // keep the two-second delay.
    m_FollowUpDelay =
        scene::IsCourtesyExchange(m_Presentation.lastCommand,
                                  m_Presentation.lastSpeech)
        ? 0.0f : kFollowUpDelay;
    LOG_INFO("Interaction: follow-up pending (" << m_FollowUpDelay << " s)");
}

void InteractionSession::BeginExplorationForDemo()
{
    // The scene-availability and enabled checks are the same ones EndOfSpeech
    // applies; only the trigger differs (no audio ever played).
    if (!m_ExplorationEnabled || !m_SceneAvailable)
    {
        return;
    }
    BeginExploration();
}

void InteractionSession::BeginExploration()
{
    // The turn is over exactly as it is for a follow-up: the answer's task no
    // longer owns the session, but the presentation (reply, payload, scene key)
    // stays untouched so the shell keeps the scene it already installed.
    ClearFollowUp();
    ResetAudio();
    m_Presentation.activeTurn = domain::TurnId{};
    m_ActiveTask = domain::TaskId{};
    m_Presentation.taskPhase = AssistantPresentationState::TaskPhase::None;
    m_AwaitingAcceptance = false;
    m_AcceptanceElapsed = 0.0f;
    m_TerminalSeen = false;
    m_ReplyReady = false;
    m_SpeakAttempted = false;
    m_SpeakFailed = false;
    m_SynthesisElapsed = 0.0f;
    m_PlaybackLimit = 0.0f;
    m_ExplorationElapsed = 0.0f;
    ResetVisualGate();
    SetPhase(AssistantPresentationState::Phase::Exploring);
    EmitPresentationEvent(PresentationEventKind::TaskProgress,
                          "自由探索", 0.25f);
    LOG_INFO("Interaction: exploring (inactivity timeout "
             << m_ExplorationTimeout << " s)");
}

void InteractionSession::SetExploration(bool enabled,
                                        float inactivityTimeoutSeconds)
{
    m_ExplorationEnabled = enabled;
    m_ExplorationTimeout =
        std::clamp(inactivityTimeoutSeconds, 30.0f, 3600.0f);
    if (!enabled
        && m_Presentation.phase
            == AssistantPresentationState::Phase::Exploring)
    {
        // Switching back to the standard post-answer mode while the user is
        // exploring leaves immediately; it never waits for the timer.
        LOG_INFO("Interaction: exploration disabled; returning to standby");
        ReturnToIdle();
    }
}

void InteractionSession::SetSceneAvailable(bool available)
{
    m_SceneAvailable = available;
    if (!available
        && m_Presentation.phase
            == AssistantPresentationState::Phase::Exploring)
    {
        LOG_INFO("Interaction: scene left the stage; exiting exploration");
        ReturnToIdle();
    }
}

void InteractionSession::NoteExplorationActivity()
{
    if (m_Presentation.phase
        == AssistantPresentationState::Phase::Exploring)
    {
        m_ExplorationElapsed = 0.0f;
    }
}

void InteractionSession::NoteVisualActivation(
    bool real_first_frame, const std::string& basis,
    const std::string& first_frame_source)
{
    m_Timeline.MarkRender(real_first_frame, basis, first_frame_source);
    m_Timeline.MarkVisualActivate(true);
}

void InteractionSession::NoteVisualPrepare(bool ok)
{
    m_Timeline.MarkVisualPrepare(ok);
}

void InteractionSession::NoteVisualRenderFailed()
{
    m_Timeline.MarkVisualRenderFailed();
}

void InteractionSession::NoteVisualInteraction(bool ok)
{
    m_Timeline.MarkVisualInteraction(ok);
}

void InteractionSession::ResetVisualGate()
{
    m_GateStatus = VisualGateStatus{};
    m_GateExpectedArtifact.clear();
    m_GateExpectedVersion.clear();
    m_GateElapsed = 0.0f;
    m_GatePausedElapsed = 0.0f;
    m_GateWallElapsed = 0.0f;
    m_GateVerifiable = true;
    m_GateVisibilityReason.clear();
    m_GateSpeechLead = 0.0f;
    m_GateSpeechLeadPending = false;
    m_GateWarned = false;
    m_GateNoteApplied = false;
}

void InteractionSession::BeginVisualGate(const std::string& speech)
{
    ResetVisualGate();
    if (scene::IsCourtesyExchange(m_Presentation.lastCommand, speech))
    {
        // A greeting is not a visual turn; text and speech are released at
        // once exactly as before the gate existed.
        m_Timeline.MarkVisibleText();
        return;
    }

    bool required = false;
    common::JsonValue payload;
    const bool parsed =
        !m_Presentation.lastPayloadJson.empty()
        && m_Presentation.lastPayloadJson != "{}"
        && common::JsonValue::TryParse(m_Presentation.lastPayloadJson, payload)
        && payload.IsObject();
    if (parsed)
    {
        // The final reply's own manifest is the only display candidate. A
        // streamed artifact_published event never reaches this decision.
        const common::JsonValue* display = payload.Find("display");
        if (display != nullptr && display->IsObject())
        {
            m_GateExpectedArtifact =
                display->StringOr("artifact_id", std::string());
            m_GateExpectedVersion =
                display->StringOr("version", std::string());
            required = !m_GateExpectedArtifact.empty();
            if (!required)
            {
                LOG_WARN("Visual gate: reply display has no artifact_id; "
                         "treating it as a non-visual turn");
            }
        }
        const common::JsonValue* presentation = payload.Find("presentation");
        if (!required && presentation != nullptr && presentation->IsObject()
            && presentation->StringOr("schema", std::string())
                == "khse.scene")
        {
            required = true;
        }
    }
    if (!required)
    {
        // The home-device constellation is the only locally owned scene. It
        // must not start talking before it is on screen either.
        hologram::detail::FixedSceneSpec fixed;
        ReadFixedSceneInput(m_Presentation.lastCommand, speech,
                            m_Presentation.lastPayloadJson, fixed);
        required =
            fixed.kind != hologram::detail::FixedSceneSpec::Kind::None;
    }
    if (!required)
    {
        m_Timeline.MarkVisibleText();
        return;
    }

    m_GateStatus.required = true;
    m_GateStatus.state = VisualGateState::AwaitingDecision;
    m_GateStatus.textAllowed = false;
    m_GateStatus.speechAllowed = false;
    m_GateStatus.sessionId = m_SessionId.Value().ToString();
    m_GateStatus.turnId = m_Presentation.activeTurn.Value().ToString();
    m_GateStatus.artifactId = m_GateExpectedArtifact;
    m_GateStatus.version = m_GateExpectedVersion;
    m_GateStatus.statusText = "正在准备视觉内容…";
    m_GateElapsed = 0.0f;
    m_Timeline.MarkVisualGateRequired();
    LOG_INFO("Visual gate: holding text and speech for turn "
             << m_GateStatus.turnId << " ("
             << (m_GateExpectedArtifact.empty()
                     ? std::string("native scene")
                     : m_GateExpectedArtifact + "|" + m_GateExpectedVersion)
             << ")");
}

void InteractionSession::DeclareVisualNotRequired()
{
    if (!m_GateStatus.required
        || m_GateStatus.state == VisualGateState::Ready
        || m_GateStatus.state == VisualGateState::Failed)
    {
        return;
    }
    m_GateStatus.state = VisualGateState::NotRequired;
    m_GateStatus.required = false;
    m_GateStatus.textAllowed = true;
    m_GateStatus.speechAllowed = true;
    m_GateStatus.statusText.clear();
    m_GateStatus.artifactId.clear();
    m_GateStatus.version.clear();
    m_GateSpeechLeadPending = false;
    m_Timeline.MarkVisualGateReleased("not_required");
    m_Timeline.MarkVisibleText();
    LOG_INFO("Visual gate: shell reported no visual output for this turn");
}

bool InteractionSession::VisualGateFenceMatches(
    const std::string& artifact_id, const std::string& version,
    const std::string& turn_id) const
{
    return !artifact_id.empty() && !version.empty() && !turn_id.empty()
        && turn_id == m_GateStatus.turnId
        && artifact_id == m_GateStatus.artifactId
        && version == m_GateStatus.version;
}

bool InteractionSession::NoteVisualGateCandidate(
    const std::string& artifact_id, const std::string& version,
    const std::string& turn_id, const std::string& kind)
{
    if (!m_GateStatus.required || !m_GateStatus.Waiting())
    {
        LOG_DEBUG("Visual gate: candidate ignored outside a waiting gate");
        return false;
    }
    if (artifact_id.empty() || version.empty() || turn_id.empty()
        || turn_id != m_GateStatus.turnId)
    {
        LOG_WARN("Visual gate: candidate rejected (stale or unnamed turn "
                 << turn_id << ")");
        return false;
    }
    // Final-only boundary: when the reply itself carried a display manifest,
    // no other artifact may be shown for this turn.
    if (!m_GateExpectedArtifact.empty()
        && artifact_id != m_GateExpectedArtifact)
    {
        LOG_WARN("Visual gate: candidate " << artifact_id
                 << " differs from the artifact carried by the final reply ("
                 << m_GateExpectedArtifact << ")");
        return false;
    }
    if (!m_GateExpectedVersion.empty() && version != m_GateExpectedVersion)
    {
        LOG_WARN("Visual gate: candidate version " << version
                 << " differs from the final reply version ("
                 << m_GateExpectedVersion << ")");
        return false;
    }
    m_GateStatus.artifactId = artifact_id;
    m_GateStatus.version = version;
    m_GateStatus.state = VisualGateState::Preparing;
    m_GateStatus.statusText = "正在加载视觉内容…";
    LOG_INFO("Visual gate: candidate " << artifact_id << "|" << version
             << " (" << kind << ") for turn " << turn_id);
    return true;
}

bool InteractionSession::NoteVisualGateFirstFrame(
    bool real, const std::string& first_frame_source,
    const std::string& artifact_id, const std::string& version,
    const std::string& turn_id)
{
    if (!m_GateStatus.required || !m_GateStatus.Waiting())
    {
        // After the gate is Ready or Failed, a late frame is no longer
        // evidence for a pending decision. Rejecting it here keeps a failed
        // turn failed even when the shell (or a replayed event) reports a
        // frame that arrived after the verdict.
        LOG_DEBUG("Visual gate: first-frame evidence ignored outside a "
                  "waiting gate");
        return false;
    }
    if (!real)
    {
        // Backend readiness and load fallbacks are observability, not proof
        // that anything reached the screen. Record the source for the
        // timeline but keep the gate closed.
        m_Timeline.MarkRender(false, "not_real_first_frame",
                              first_frame_source);
        LOG_DEBUG("Visual gate: ignored non-real first frame ("
                  << first_frame_source << ")");
        return false;
    }
    if (!VisualGateFenceMatches(artifact_id, version, turn_id))
    {
        LOG_WARN("Visual gate: first-frame evidence rejected (turn "
                 << turn_id << ", artifact " << artifact_id << "|"
                 << version << " does not match " << m_GateStatus.turnId
                 << ", " << m_GateStatus.artifactId << "|"
                 << m_GateStatus.version << ")");
        return false;
    }
    m_GateStatus.state = VisualGateState::WaitingFirstFrame;
    m_Timeline.MarkRender(true, "real_first_frame", first_frame_source);
    ReleaseVisualGate("first_frame");
    LOG_INFO("Visual gate: open after " << first_frame_source
             << " for turn " << turn_id);
    return true;
}

void InteractionSession::ReleaseVisualGate(const std::string& outcome)
{
    if (!m_GateStatus.required)
    {
        return;
    }
    m_GateStatus.state = VisualGateState::Ready;
    m_GateStatus.statusText.clear();
    m_GateStatus.textAllowed = true;
    // Text appears this frame; audio starts one short lead later.
    m_GateStatus.speechAllowed = false;
    m_GateSpeechLeadPending = true;
    m_GateSpeechLead = 0.0f;
    m_Timeline.MarkVisualGateReleased(outcome);
    m_Timeline.MarkVisibleText();
}

void InteractionSession::FailVisualGate(const std::string& stage,
                                        const std::string& error,
                                        const std::string& outcome)
{
    if (!m_GateStatus.required || m_GateStatus.state == VisualGateState::Failed)
    {
        return;
    }
    // A version that already rendered and was spoken about keeps its voice;
    // a late failure is recorded but does not rewrite the answer.
    if (m_GateStatus.state == VisualGateState::Ready
        && (m_SpeakAttempted || m_PlayingAudio))
    {
        m_Timeline.MarkVisualRenderFailed();
        LOG_WARN("Visual gate: late visual failure (" << stage << "): "
                 << error);
        return;
    }

    m_GateStatus.state = VisualGateState::Failed;
    m_GateStatus.failureStage = stage;
    m_GateStatus.failureError = error;
    m_GateStatus.statusText.clear();
    m_GateStatus.textAllowed = true;
    m_GateStatus.speechAllowed = true;
    m_GateSpeechLeadPending = false;
    m_Timeline.MarkVisualGateReleased(outcome);
    m_Timeline.MarkVisualRenderFailed();

    // Keep the valid answer, append one deterministic note to both channels,
    // and re-synthesize only while nothing has been spoken yet.
    if (!m_GateNoteApplied && !m_SpeakAttempted && !m_PlayingAudio)
    {
        m_GateNoteApplied = true;
        const char* note = stage == "window_not_visible"
            ? "窗口当前不可见，画面尚未验证，以下为文字说明。"
            : kVisualGateFailureNote;
        std::string& text = m_Presentation.visibleText;
        const auto ends_with = [&text](const char* suffix) {
            const std::size_t length =
                std::char_traits<char>::length(suffix);
            return text.size() >= length
                && text.compare(text.size() - length, length, suffix) == 0;
        };
        const bool ends = !text.empty()
            && (text.back() == '.' || text.back() == '!'
                || text.back() == '?' || ends_with("。")
                || ends_with("！") || ends_with("？"));
        if (!ends)
        {
            text += "。";
        }
        text += note;
        m_Presentation.lastSpeech = text;
        BeginSynthesis(text);
    }
    m_Timeline.MarkVisibleText();
    LOG_WARN("Visual gate: failed at " << stage << " (" << error
             << "); text and speech released with a note");
}

void InteractionSession::NoteVisualGateFailed(const std::string& stage,
                                              const std::string& error,
                                              const std::string& artifact_id,
                                              const std::string& version)
{
    if (!m_GateStatus.required || m_GateStatus.state == VisualGateState::Failed)
    {
        return;
    }
    if (!artifact_id.empty() && !m_GateStatus.artifactId.empty()
        && (artifact_id != m_GateStatus.artifactId
            || version != m_GateStatus.version))
    {
        LOG_WARN("Visual gate: failure for another artifact ignored ("
                 << artifact_id << "|" << version << ")");
        return;
    }
    if (m_GateStatus.state == VisualGateState::Ready)
    {
        // Already on screen and possibly already spoken: keep the answer.
        m_Timeline.MarkVisualRenderFailed();
        LOG_WARN("Visual gate: late failure after release (" << stage << "): "
                 << error);
        return;
    }
    FailVisualGate(stage, error, "failed:" + stage);
}

bool InteractionSession::NoteVisualGateVisibility(bool verifiable,
                                                  const std::string& reason,
                                                  const std::string& turn_id)
{
    if (!m_GateStatus.required || !m_GateStatus.Waiting()
        || turn_id.empty() || turn_id != m_GateStatus.turnId)
    {
        return false;
    }
    // Before a candidate is mounted there is nothing on screen to verify; the
    // decision window keeps its own deadline.
    if (m_GateStatus.state == VisualGateState::AwaitingDecision)
    {
        return false;
    }
    const bool changed = verifiable != m_GateVerifiable;
    m_GateVerifiable = verifiable;
    m_GateVisibilityReason = verifiable ? "visible" : reason;
    if (changed)
    {
        if (verifiable)
        {
            LOG_INFO("Visual gate: first-frame deadline resumed after "
                     << m_GatePausedElapsed << "s paused");
            m_GateStatus.statusText = "正在加载视觉内容…";
        }
        else
        {
            LOG_INFO("Visual gate: first-frame deadline paused ("
                     << reason << "); no honest first frame can be measured "
                        "while the window is not verifiable");
            m_GateStatus.statusText =
                "画面暂时不可见，等待窗口显示后继续验证…";
        }
    }
    return true;
}

void InteractionSession::ClearFollowUp()
{
    m_FollowUp = false;
    m_FollowUpOpen = false;
    m_FollowUpElapsed = 0.0f;
}

void InteractionSession::SettleTimeline()
{
    // The record is written when the turn is really over rather than at the
    // terminal protocol event: the gate release, the failure notice's speech
    // and one real interaction can all be observed after TurnCompleted, and
    // those facts belong to this turn. The completion time itself was stamped
    // by MarkTurnComplete(). A turn that ends with no terminal event at all
    // is reported as aborted, never as completed. Calling this twice (or with
    // no turn in flight) is a no-op.
    m_Timeline.Finish(m_PendingFinishStatus.empty() ? "aborted"
                                                    : m_PendingFinishStatus);
    m_PendingFinishStatus.clear();
}

void InteractionSession::ReturnToIdle()
{
    SettleTimeline();
    ClearFollowUp();
    ResetAudio();
    SetPhase(AssistantPresentationState::Phase::Idle);
    m_Presentation.activeTurn = domain::TurnId{};
    m_ActiveTask = domain::TaskId{};
    m_Presentation.taskPhase =
        AssistantPresentationState::TaskPhase::None;
    m_Presentation.voice_session_id.clear();
    m_Presentation.utterance_id.clear();
    m_Presentation.wake_mode.clear();
    m_CurrentUtteranceId.clear();
    m_VoiceSessionId.clear();
    m_WakeMode.clear();
    m_AwaitingAcceptance = false;
    m_AcceptanceElapsed = 0.0f;
    m_TerminalSeen = false;
    m_ReplyReady = false;
    m_SpeakAttempted = false;
    m_SpeakFailed = false;
    m_SynthesisElapsed = 0.0f;
    m_PlaybackLimit = 0.0f;
    m_PhaseTime = 0.0f;
    m_ExplorationElapsed = 0.0f;
    ResetVisualGate();
}

void InteractionSession::HandleAcceptanceTimeout()
{
    LOG_WARN("Interaction: TurnAccepted timeout");
    if (!m_ActiveTask.IsNil())
    {
        const common::Result<void> cancelled =
            m_Client.CancelTask(m_ActiveTask);
        if (!cancelled.ok())
        {
            LOG_WARN("Interaction: cancel after accept timeout failed: "
                     << cancelled.GetError().message);
        }
    }
    m_AwaitingAcceptance = false;
    // The protocol never accepted the turn, so it also never sends a terminal
    // event; this is the turn's outcome for the record.
    m_PendingFinishStatus = "failed";
    m_Timeline.MarkTurnComplete();
    RejectCommand("TURN_ACCEPT_TIMEOUT", "任务受理超时，请重试。");
    ReturnToIdle();
}

void InteractionSession::AdoptExternalTurn(
    const client::ClientEvent& event)
{
    ResetAudio();
    RetireSynthesis();
    m_AudioReady = false;
    m_TerminalSeen = false;
    m_ReplyReady = false;
    m_SpeakAttempted = false;
    m_SpeakFailed = false;
    m_SynthesisElapsed = 0.0f;
    m_PlaybackLimit = 0.0f;
    m_Presentation.activeTurn = event.turn_id;
    m_ActiveTask = event.task_id;
    m_Timeline.Begin(m_SessionId.Value().ToString(),
                     event.turn_id.Value().ToString(), "adopt");
    m_PendingFinishStatus.clear();
    m_Presentation.taskPhase =
        AssistantPresentationState::TaskPhase::Accepted;
    m_Presentation.lastSpeech.clear();
    m_Presentation.visibleText.clear();
    ResetVisualGate();
    // The command lives in the other front end; classify this turn from the
    // reply alone rather than reusing the previous command.
    m_Presentation.lastCommand.clear();
    m_Presentation.lastPayloadJson = "{}";
    m_Presentation.publishedDisplayJson.clear();
    ++m_Presentation.publishedDisplaySeq;
    m_PublishedVersionKeys.clear();
    m_AwaitingAcceptance = false;
    m_AcceptanceElapsed = 0.0f;
    m_PhaseTime = 0.0f;
    LOG_INFO("Interaction: adopted turn " << event.turn_id.Value().ToString()
             << " submitted elsewhere (console); first event "
             << client::ClientEventKindName(event.kind));
}

void InteractionSession::HandleEvent(const client::ClientEvent& event)
{
    if (event.turn_id != m_Presentation.activeTurn)
    {
        // A turn submitted by another front end (the web console or
        // klina_say) is adopted while idle, so both views share one assistant
        // session. The daemon queue is shared, so the accepted event may have
        // gone to the submitter: any recent event with both ids identifies
        // the turn and is enough to adopt it. A late event from an old turn
        // (or an unidentified one) must not touch the current presentation.
        const bool identified =
            !event.turn_id.IsNil() && !event.task_id.IsNil();
        const bool recent =
            event.occurred_at == common::Timestamp{}
            || common::Now() - event.occurred_at <= kAdoptMaxEventAge;
        const bool adoptable =
            m_Presentation.phase == AssistantPresentationState::Phase::Idle
            && identified && recent;
        if (!adoptable)
        {
            LOG_DEBUG("Interaction: dropping stale event for turn");
            return;
        }
        AdoptExternalTurn(event);
    }

    // Nothing for this turn is allowed after its terminal event.
    if (m_TerminalSeen)
    {
        return;
    }

    switch (event.kind)
    {
    case client::ClientEventKind::TurnAccepted:
        m_AwaitingAcceptance = false;
        m_AcceptanceElapsed = 0.0f;
        m_Presentation.taskPhase =
            AssistantPresentationState::TaskPhase::Accepted;
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "任务已受理", 0.25f);
        SetPhase(AssistantPresentationState::Phase::Thinking);
        break;

    case client::ClientEventKind::TurnProgress:
        if (m_AwaitingAcceptance)
        {
            LOG_DEBUG("Interaction: progress before TurnAccepted ignored");
            return;
        }
        m_Presentation.taskPhase =
            AssistantPresentationState::TaskPhase::Running;
        EmitPresentationEvent(PresentationEventKind::DeviceActivity,
                              event.text.empty() ? "设备活动" : event.text,
                              0.65f);
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              event.text.empty() ? "任务进行中" : event.text,
                              0.45f);
        SetPhase(AssistantPresentationState::Phase::Thinking);
        break;

    case client::ClientEventKind::TurnReply:
        if (m_AwaitingAcceptance)
        {
            LOG_DEBUG("Interaction: reply before TurnAccepted ignored");
            return;
        }
        if (!event.task_id.IsNil() && event.task_id == m_RepliedTask)
        {
            // A replayed durable event must not cut the answer short and start
            // speaking it again from the first sentence.
            LOG_DEBUG("Interaction: duplicate reply ignored");
            return;
        }
        m_RepliedTask = event.task_id;
        m_Presentation.taskPhase =
            AssistantPresentationState::TaskPhase::Running;
        m_Presentation.lastPayloadJson = event.payload_json;
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "回复已生成", 0.30f);
        {
            const std::string speech = event.text.empty()
                ? std::string("抱歉，我没有听懂。")
                : event.text;
            // Reply honesty: the reply may not claim a device action the tool
            // audit did not confirm, and a live-data answer without evidence
            // must stay a hedge. The model text is preserved; one deterministic
            // limitation note may be appended.
            const std::string guarded = GuardReplyHonesty(
                m_Presentation.lastCommand, speech, event.payload_json);
            if (guarded != speech)
            {
                LOG_INFO("Interaction: honesty gate appended a limitation note");
            }
            m_Presentation.visibleText = guarded;
            // Visual-first gate: decide now whether this reply owes the user
            // a visual. Text and speech are synthesized in the background
            // either way; only the front stage waits for a real first frame.
            BeginVisualGate(guarded);
            BeginSynthesis(guarded);
        }
        break;

    case client::ClientEventKind::TurnCompleted:
        m_TerminalSeen = true;
        m_AwaitingAcceptance = false;
        m_PendingFinishStatus = "completed";
        m_Timeline.MarkTurnComplete();
        m_Presentation.taskPhase =
            AssistantPresentationState::TaskPhase::Completed;
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "任务完成", 0.40f);
        {
            // A completed turn does not cut a reply short. Wait for audio
            // that is already synthesizing or ready but not yet played.
            const bool playback_pending =
                m_ReplyReady && !m_SpeakFailed
                && (m_SynthesisPending
                    || (m_AudioReady && !m_SpeakAttempted));
            if (!playback_pending && !m_PlayingAudio)
            {
                ReturnToIdle();
            }
        }
        break;

    case client::ClientEventKind::TurnFailed:
        m_TerminalSeen = true;
        m_AwaitingAcceptance = false;
        m_PendingFinishStatus = "failed";
        m_Timeline.MarkTurnComplete();
        m_Presentation.taskPhase =
            AssistantPresentationState::TaskPhase::Failed;
        LOG_WARN("Interaction: turn failed: " << event.text);
        EmitPresentationEvent(PresentationEventKind::Error,
                              event.text.empty() ? "任务失败" : event.text,
                              1.0f);
        // The failure notice is the answer for this turn; there is no visual
        // to wait for.
        ResetVisualGate();
        m_Presentation.visibleText = kFailureSpeech;
        m_Timeline.MarkVisibleText();
        BeginSynthesis(kFailureSpeech);
        break;

    case client::ClientEventKind::TurnCancelled:
        m_TerminalSeen = true;
        m_AwaitingAcceptance = false;
        m_PendingFinishStatus = "cancelled";
        m_Timeline.MarkTurnComplete();
        m_Presentation.taskPhase =
            AssistantPresentationState::TaskPhase::Cancelled;
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "任务已取消", 0.35f);
        ResetVisualGate();
        m_Presentation.visibleText = kCancelSpeech;
        m_Timeline.MarkVisibleText();
        BeginSynthesis(kCancelSpeech);
        break;
    }
}

void InteractionSession::HandleStreamEvent(
    const client::ClientStreamEvent& event)
{
    if (event.turn_id.empty()
        || event.turn_id != m_Presentation.activeTurn.Value().ToString())
    {
        return; // a late event from another turn must never leak in
    }
    if (m_TerminalSeen)
    {
        return;
    }
    if (m_Presentation.taskPhase
            != AssistantPresentationState::TaskPhase::Accepted
        && m_Presentation.taskPhase
            != AssistantPresentationState::TaskPhase::Running)
    {
        return;
    }
    if (event.event == "text_delta")
    {
        common::JsonValue data;
        if (!common::JsonValue::TryParse(event.data_json, data)
            || !data.IsObject())
        {
            return;
        }
        const std::string text = data.StringOr("text", std::string());
        if (text.empty())
        {
            return;
        }
        if (data.BoolOr("correction", false))
        {
            // The final text corrected an earlier fragment: replace instead
            // of showing both.
            m_Presentation.visibleText = text;
        }
        else
        {
            m_Presentation.visibleText += text;
        }
        if (m_Presentation.visibleText.size() > 8192)
        {
            m_Presentation.visibleText = common::Utf8Prefix(
                m_Presentation.visibleText, 4096);
        }
        // A streamed text delta is only *ready*; the visual gate may still be
        // holding it. Mark "visible" when the gate actually releases text
        // (ReleaseVisualGate / the explicit non-visual paths), not here.
        return;
    }
    if (event.event == "tool_start")
    {
        // Tool names are technical identifiers; the HUD shows a generic
        // activity line rather than leaking the protocol vocabulary.
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "正在执行工具", 0.45f);
        return;
    }
    if (event.event == "artifact_published")
    {
        m_Timeline.MarkVisualPublish();
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "视觉内容已生成，等待回合完成", 0.55f);
        common::JsonValue data;
        if (!common::JsonValue::TryParse(event.data_json, data)
            || !data.IsObject())
        {
            return;
        }
        const common::JsonValue* manifest = data.Find("manifest");
        if (manifest == nullptr || !manifest->IsObject())
        {
            return;
        }
        // The bridge already checked the manifest against this turn; check it
        // again here so a forged or replayed event cannot install it.
        const std::string manifest_turn =
            manifest->StringOr("turn_id", std::string());
        if (!manifest_turn.empty()
            && manifest_turn != m_Presentation.activeTurn.Value().ToString())
        {
            LOG_WARN("Interaction: artifact_published for another turn ignored");
            return;
        }
        const std::string artifact_id =
            manifest->StringOr("artifact_id", std::string());
        const std::string version =
            manifest->StringOr("version", std::string());
        // §10.4: count publications and distinct versions. A replayed event
        // for a version already seen this turn is not a new version.
        const bool new_version = m_PublishedVersionKeys
            .insert(artifact_id + "|" + version).second;
        m_Timeline.MarkArtifactPublished(new_version);
        m_Presentation.publishedDisplayJson = manifest->Dump();
        ++m_Presentation.publishedDisplaySeq;
        LOG_INFO("Interaction: visual artifact published, not shown before "
                 "the reply (" << artifact_id << " " << version << ")");
        return;
    }
}

void InteractionSession::Cancel()
{
    const bool had_work = !m_ActiveTask.IsNil()
        || m_Presentation.phase
            != AssistantPresentationState::Phase::Idle;
    if (!m_ActiveTask.IsNil())
    {
        const common::Result<void> cancelled =
            m_Client.CancelTask(m_ActiveTask);
        if (!cancelled.ok())
        {
            LOG_WARN("Interaction: cancel failed: "
                     << cancelled.GetError().message);
        }
    }

    ResetAudio();
    RetireSynthesis();
    m_AudioReady = false;
    m_TerminalSeen = false;
    m_AwaitingAcceptance = false;
    if (had_work)
    {
        m_PendingFinishStatus = "cancelled";
        m_Timeline.MarkTurnComplete();
        EmitPresentationEvent(PresentationEventKind::TaskProgress,
                              "已取消", 0.35f);
    }
    ReturnToIdle();
}

void InteractionSession::SetVoice(const std::string& voice)
{
    if (m_Synthesizer != nullptr)
    {
        m_Synthesizer->SetVoice(voice);
    }
}

void InteractionSession::Update(float dt)
{
    m_PhaseTime += dt;
    // A person still talking keeps the listen window open: the clock holds at
    // zero until the utterance finalizes. Timeouts stay armed for silence.
    if (m_UserSpeaking
        && m_Presentation.phase == AssistantPresentationState::Phase::Listening)
    {
        m_PhaseTime = 0.0f;
    }

    // Drain the bounded client batch before advancing presentation.
    m_Client.PollEvents(
        [this](const client::ClientEvent& event) { HandleEvent(event); });
    if (!m_Presentation.activeTurn.IsNil())
    {
        m_Client.PollStreamEvents(
            [this](const client::ClientStreamEvent& event) {
                HandleStreamEvent(event);
            },
            m_Presentation.activeTurn.Value().ToString(), 128);
    }

    PollSynthesis();

    // Once the first chunk is ready the worker serves later chunks during
    // playback, so the synthesis timeout only guards the wait for chunk 0.
    if (m_SynthesisPending && !m_AudioReady)
    {
        m_SynthesisElapsed += dt;
        const float timeout = std::min(
            kMaxSynthesisTimeout,
            kSynthesisTimeout
                + kSynthesisSecondsPerByte
                    * static_cast<float>(m_Presentation.lastSpeech.size()));
        if (m_SynthesisElapsed > timeout)
        {
            RetireSynthesis();
            m_AudioReady = false;
            m_SpeakFailed = true;
            m_Presentation.last_error_code = "TTS_SYNTHESIS_TIMEOUT";
            EmitPresentationEvent(PresentationEventKind::Error,
                                  "语音合成超时", 1.0f);
            LOG_WARN("Interaction: TTS synthesis timed out");
            if (IsTerminal(m_Presentation.taskPhase) && !m_PlayingAudio)
            {
                ReturnToIdle();
            }
        }
    }

    // Visual-first gate deadlines. The decision window covers a shell that
    // never names a candidate; the first-frame deadline covers a candidate
    // that loads but never proves it rendered. Neither path may leave the
    // answer invisible: both fail open into text + speech with a note.
    if (m_GateStatus.required && m_GateStatus.Waiting())
    {
        m_GateWallElapsed += dt;
        const bool measuring_first_frame =
            m_GateStatus.state != VisualGateState::AwaitingDecision;
        // Paused time never counts toward the first-frame deadline: a window
        // the user cannot see (or that WebKit suspends) produces no honest
        // frame, so counting it as a slow render would be a false failure.
        if (measuring_first_frame && !m_GateVerifiable)
        {
            m_GatePausedElapsed += dt;
        }
        else
        {
            m_GateElapsed += dt;
        }
        if (m_GateStatus.state == VisualGateState::AwaitingDecision
            && m_GateElapsed >= kVisualGateDecisionTimeout)
        {
            FailVisualGate("decision_timeout",
                           "the shell did not name a visual candidate",
                           "decision_timeout");
        }
        else
        {
            if (!m_GateWarned && m_GateElapsed >= kVisualGateWarnAt)
            {
                m_GateWarned = true;
                EmitPresentationEvent(PresentationEventKind::TaskProgress,
                                      "视觉内容准备较慢，继续等待", 0.35f);
            }
            if (m_GateElapsed >= kVisualGateTimeout)
            {
                FailVisualGate("first_frame_timeout",
                               "no real first frame within the deadline",
                               "timed_out");
            }
            else if (m_GatePausedElapsed >= kVisualGateMaxPaused)
            {
                FailVisualGate(
                    "window_not_visible",
                    "the window stayed hidden or occluded; the first frame "
                    "could not be measured",
                    "unverified_window");
            }
            else if (m_GateWallElapsed >= kVisualGateWallTimeout)
            {
                FailVisualGate(
                    "wall_clock_timeout",
                    "visual verification exceeded the wall-clock ceiling",
                    "wall_timeout");
            }
        }
    }
    if (m_GateSpeechLeadPending)
    {
        m_GateSpeechLead += dt;
        if (m_GateSpeechLead >= kVisualGateSpeechLead)
        {
            m_GateSpeechLeadPending = false;
            m_GateStatus.speechAllowed = true;
        }
    }

    if (m_AwaitingAcceptance)
    {
        m_AcceptanceElapsed += dt;
        if (m_AcceptanceElapsed > kAcceptanceTimeout)
        {
            HandleAcceptanceTimeout();
            UpdateWeights(dt);
            return;
        }
    }

    if (m_FollowUp)
    {
        m_FollowUpElapsed += dt;
        if (!m_FollowUpOpen && m_FollowUpElapsed >= m_FollowUpDelay)
        {
            m_FollowUpOpen = true;
            StartListening(std::string(), kFollowUpMode);
            LOG_INFO("Interaction: follow-up listening ("
                     << kFollowUpWindow << " s window)");
        }
        else if (m_FollowUpOpen
                 && m_Presentation.phase
                     == AssistantPresentationState::Phase::Listening
                 && !HasActiveTask()
                 && m_PhaseTime > kFollowUpWindow)
        {
            LOG_INFO("Interaction: follow-up window closed; standby");
            ClearFollowUp();
            ReturnToIdle();
            UpdateWeights(dt);
            return;
        }
    }

    switch (m_Presentation.phase)
    {
    case AssistantPresentationState::Phase::Idle:
        break;

    case AssistantPresentationState::Phase::Listening:
        if (!m_AwaitingAcceptance && m_PhaseTime > kListenTimeout
            && !HasActiveTask() && !m_PlayingAudio)
        {
            VoiceError("LISTEN_TIMEOUT", "聆听超时，请重新唤醒。");
        }
        break;

    case AssistantPresentationState::Phase::Thinking:
        // The synthesis job may still be running: chunk 0 being ready is the
        // whole gate, and the remaining chunks arrive while it plays.
        if (!m_SpeakAttempted && !m_SpeakFailed && m_ReplyReady
            && m_AudioReady && m_GateStatus.speechAllowed)
        {
            BeginSpeaking();
        }
        else if (m_SpeakFailed && IsTerminal(m_Presentation.taskPhase)
                 && !m_PlayingAudio)
        {
            ReturnToIdle();
        }
        break;

    case AssistantPresentationState::Phase::Speaking:
        if (m_PlayingAudio && m_Player)
        {
            m_RawLevel = m_Player->Level();
            m_ChunkElapsed += dt;
            if (!m_Player->IsPlaying() && m_ChunkElapsed > 0.25f)
            {
                // The clip ran out (not a seek): chain the next chunk, or close
                // the reply when this was the last one.
                if (AdvanceChunk())
                {
                    m_StallElapsed += dt;
                    if (m_StallElapsed > kChunkWaitTimeout)
                    {
                        m_Player->Stop();
                        if (m_Speech)
                        {
                            m_Speech->cancel.store(true);
                        }
                        VoiceError("TTS_SYNTHESIS_TIMEOUT", "语音合成超时。");
                        FinishAudio();
                    }
                }
                else
                {
                    m_StallElapsed = 0.0f;
                    if (!m_Player->IsPlaying())
                    {
                        FinishAudio();
                    }
                }
            }
            else if (m_Player->IsPlaying() && m_ChunkElapsed > m_PlaybackLimit)
            {
                // Only a clip that claims to still be playing can overrun; a
                // gap between chunks is bounded by kChunkWaitTimeout instead.
                m_Player->Stop();
                VoiceError("TTS_PLAYBACK_TIMEOUT", "语音播放超时。");
                FinishAudio();
            }
        }
        else
        {
            FinishAudio();
        }
        break;

    case AssistantPresentationState::Phase::Exploring:
        // The scene keeps playing; only the user's last real action moves the
        // clock. Re-check the phase on expiry so a wake processed earlier in
        // this Update cannot be overridden by a stale timer.
        m_ExplorationElapsed += dt;
        if (m_Presentation.phase
                == AssistantPresentationState::Phase::Exploring
            && m_ExplorationElapsed >= m_ExplorationTimeout)
        {
            LOG_INFO("Interaction: exploration idle for "
                     << m_ExplorationTimeout << " s; standby");
            ReturnToIdle();
        }
        break;
    }

    UpdateWeights(dt);
}

void InteractionSession::UpdateWeights(float dt)
{
    // After a substantive answer the turn is already over (phase Idle), but
    // the orb and its scene hold the answer state for the same two seconds the
    // microphone stays closed. Collapsing to standby the instant the voice
    // stops reads as a cut; the hold gives the answer a beat to land before
    // the session either listens again or dims. The courtesy reply has no
    // scene and no delay, so it hands over immediately.
    const bool answerHold = m_FollowUp && !m_FollowUpOpen
        && m_FollowUpDelay > 0.0f;
    const float targetIdle =
        m_Presentation.phase == AssistantPresentationState::Phase::Idle
                && !answerHold
            ? 1.0f : 0.0f;
    const float targetListen =
        m_Presentation.phase == AssistantPresentationState::Phase::Listening
            ? 1.0f : 0.0f;
    const float targetThink =
        m_Presentation.phase == AssistantPresentationState::Phase::Thinking
            ? 1.0f : 0.0f;
    // Exploration keeps the answer's staged scene at full strength: the
    // sceneMix reads speakMix, and collapsing it would drop the scene the
    // user is exploring.
    const bool exploring =
        m_Presentation.phase == AssistantPresentationState::Phase::Exploring;
    const float targetSpeak =
        m_Presentation.phase == AssistantPresentationState::Phase::Speaking
                || answerHold || exploring
            ? 1.0f : 0.0f;

    VisualWeights& weights = m_Presentation.weights;
    weights.idleMix = Approach(weights.idleMix, targetIdle,
                               kVisualSmoothing, dt);
    weights.listenMix = Approach(weights.listenMix, targetListen,
                                 kVisualSmoothing, dt);
    weights.thinkMix = Approach(weights.thinkMix, targetThink,
                                kVisualSmoothing, dt);
    weights.speakMix = Approach(weights.speakMix, targetSpeak,
                                kVisualSmoothing, dt);

    const float targetLevel =
        m_Presentation.phase == AssistantPresentationState::Phase::Speaking
            ? m_RawLevel : 0.0f;
    weights.audioLevel = Approach(weights.audioLevel, targetLevel,
                                  kLevelSmoothing, dt);
    m_Presentation.audioLevel = weights.audioLevel;

    // Device activity rides the non-terminal part of a task so the HUD keeps a
    // low-level pulse while tools run. Errors are impulses: bright at once,
    // then fade instead of pinning the HUD red.
    const float targetActivity = HasActiveTask() ? 1.0f : 0.0f;
    weights.activityMix = Approach(weights.activityMix, targetActivity,
                                   kVisualSmoothing * 0.6f, dt);
    m_ErrorPulse = std::max(0.0f, m_ErrorPulse - kErrorDecayPerSecond * dt);
    weights.errorMix = m_ErrorPulse;
}

} // namespace klina::app
