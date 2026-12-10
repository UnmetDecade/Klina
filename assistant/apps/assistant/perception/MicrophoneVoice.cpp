#include "apps/assistant/perception/MicrophoneVoice.h"

#include "apps/assistant/perception/SocketWrite.h"

#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include "klina/common/Json.h"
#include "klina/common/Log.h"
#include "klina/common/Uuid.h"

extern char** environ;

namespace klina::app
{

namespace
{

std::int64_t MonotonicMillis()
{
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
        .count();
}

std::int64_t WallMillis()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

const char* const kPunctuation[] = {
    "，", "。", "！", "？", "、", "；", "：", "“", "”", "‘",
    "’", "（",  "）", "《", "》", "…", "—", "·",
};

bool MatchesAt(const std::string& text, std::size_t position,
               const char* token)
{
    const std::size_t length = std::strlen(token);
    return position + length <= text.size()
        && text.compare(position, length, token) == 0;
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
    for (const char* token : kPunctuation)
    {
        if (MatchesAt(text, position, token))
        {
            return std::strlen(token);
        }
    }
    return 0;
}

} // namespace

MicrophoneVoice::MicrophoneVoice(Callbacks callbacks,
                                 std::string helper_app_path,
                                 std::string socket_path,
                                 std::unique_ptr<WakeDetector> wake_detector)
    : m_Callbacks(std::move(callbacks))
    , m_HelperAppPath(std::move(helper_app_path))
    , m_SocketPath(std::move(socket_path))
    , m_WakeDetector(wake_detector ? std::move(wake_detector)
                                   : MakeAsrFallbackWakeDetector())
{
}

MicrophoneVoice::~MicrophoneVoice()
{
    Stop();
}

std::string MicrophoneVoice::LocateHelperApp()
{
    const char* override_path = std::getenv("KLINA_SPEECH_HELPER");
    if (override_path != nullptr && override_path[0] != '\0')
    {
        return ::access(override_path, F_OK) == 0 ? std::string(override_path)
                                                  : std::string();
    }
#if defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) != 0)
    {
        return {};
    }
    char resolved[4096];
    if (::realpath(buffer, resolved) == nullptr)
    {
        return {};
    }
    const std::string directory = std::string(resolved).substr(
        0, std::string(resolved).rfind('/'));
    const std::string candidate = directory + "/klina_speech_helper.app";
    if (::access(candidate.c_str(), F_OK) == 0)
    {
        return candidate;
    }
#endif
    return {};
}

bool MicrophoneVoice::Start()
{
    if (m_Running.load())
    {
        return true;
    }
    if (m_HelperAppPath.empty() || m_SocketPath.empty()
        || m_SocketPath.size() >= sizeof(sockaddr_un::sun_path))
    {
        return false;
    }
    // A previous reader may have exited on its own (helper disconnect or
    // accept timeout) without Stop() being called. Join it before reusing the
    // thread object, and close whatever it left behind.
    if (m_Reader.joinable())
    {
        m_Reader.join();
    }
    const int leftover_client = m_ClientFd.exchange(-1);
    if (leftover_client >= 0)
    {
        ::close(leftover_client);
    }
    if (m_ListenFd >= 0)
    {
        ::close(m_ListenFd);
        m_ListenFd = -1;
    }
    // New connection generation: stale Ready/queued events from the previous
    // helper session must not reach the next one.
    m_Queue.Clear();
    m_ReadyGeneration = 0;
    m_WriteFailed = false;
    ++m_ConnectionGeneration;
    m_SessionId = common::Uuid::Generate().ToString();
    m_LastHelperSequence = 0;
    m_LocalSequence = 0;
    m_OutOfOrderEvents = 0;
    m_SequenceGaps = 0;
    m_ProtocolErrors = 0;
    m_CurrentUtteranceId.clear();
    m_WakeUtteranceId.clear();
    ::unlink(m_SocketPath.c_str());
    m_ListenFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (m_ListenFd < 0)
    {
        return false;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, m_SocketPath.c_str(),
                 sizeof(address.sun_path) - 1);
    if (::bind(m_ListenFd, reinterpret_cast<sockaddr*>(&address),
               sizeof(address))
            != 0
        || ::chmod(m_SocketPath.c_str(), 0600) != 0
        || ::listen(m_ListenFd, 1) != 0)
    {
        ::close(m_ListenFd);
        m_ListenFd = -1;
        ::unlink(m_SocketPath.c_str());
        return false;
    }

    m_Running = true;
    m_Reader = std::thread(&MicrophoneVoice::ReaderLoop, this);

    std::vector<std::string> arguments = {
        "/usr/bin/open", "-W", m_HelperAppPath, "--args", m_SocketPath};
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 1);
    for (std::string& argument : arguments)
    {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int spawned = posix_spawn(&pid, "/usr/bin/open", nullptr, nullptr,
                                    argv.data(), environ);
    if (spawned != 0)
    {
        LOG_ERROR("Voice: cannot launch the speech helper (" << spawned << ")");
        Stop();
        return false;
    }
    // Reap `open` when the helper exits; it waits for the app.
    std::thread([pid]() {
        int status = 0;
        static_cast<void>(::waitpid(pid, &status, 0));
    }).detach();
    return true;
}

void MicrophoneVoice::Stop()
{
    if (!m_Running.exchange(false))
    {
        if (m_Reader.joinable())
        {
            m_Reader.join();
        }
        const int leftover_client = m_ClientFd.exchange(-1);
        if (leftover_client >= 0)
        {
            ::close(leftover_client);
        }
        if (m_ListenFd >= 0)
        {
            ::close(m_ListenFd);
            m_ListenFd = -1;
        }
        return;
    }
    const int client_fd = m_ClientFd.load();
    if (client_fd >= 0)
    {
        ::shutdown(client_fd, SHUT_RDWR);
    }
    if (m_ListenFd >= 0)
    {
        ::shutdown(m_ListenFd, SHUT_RDWR);
    }
    if (m_Reader.joinable())
    {
        m_Reader.join();
    }
    const int closed_client_fd = m_ClientFd.exchange(-1);
    if (closed_client_fd >= 0)
    {
        ::close(closed_client_fd);
    }
    if (m_ListenFd >= 0)
    {
        ::close(m_ListenFd);
        m_ListenFd = -1;
    }
    ::unlink(m_SocketPath.c_str());
}

void MicrophoneVoice::Queue(VoiceEventKind kind, VoiceEvent event,
                            bool speaking)
{
    if (event.event_id.empty())
    {
        event.event_id = common::Uuid::Generate().ToString();
    }
    // One assistant-owned session and one delivery sequence cover both helper
    // events and locally synthesized ones. The helper's wire sequence is
    // tracked separately for gap/order diagnostics.
    if (m_SessionId.empty())
    {
        m_SessionId = common::Uuid::Generate().ToString();
    }
    event.session_id = m_SessionId;
    if (event.timestamp_monotonic_ms == 0)
    {
        event.timestamp_monotonic_ms = MonotonicMillis();
    }
    if (event.timestamp_wall_ms == 0)
    {
        event.timestamp_wall_ms = WallMillis();
    }
    event.sequence = ++m_LocalSequence;

    LOG_INFO("Voice event: type=" << VoiceEventTypeName(event.type)
                                  << " event_id=" << event.event_id
                                  << " session=" << event.session_id
                                  << " utterance=" << event.utterance_id
                                  << " sequence=" << event.sequence);
    QueuedVoiceEvent queued;
    queued.kind = kind;
    queued.speaking = speaking;
    queued.generation = m_ConnectionGeneration.load();
    queued.voice = std::move(event);
    if (!m_Queue.Push(std::move(queued)))
    {
        const std::uint64_t dropped = m_Queue.TotalDropped();
        if (dropped == 1 || dropped % 32 == 0)
        {
            LOG_WARN("Voice: queue full, dropped "
                     << VoiceEventKindName(kind) << " event ("
                     << m_Queue.DroppedSummary() << ")");
        }
    }
}

std::string MicrophoneVoice::QueueDiagnostics() const
{
    return m_Queue.DroppedSummary();
}

void MicrophoneVoice::QueueSpeechActivity(bool speaking, const VoiceEvent* cause)
{
    VoiceEvent event;
    event.type = speaking ? VoiceEventType::SpeechStarted
                          : VoiceEventType::SpeechEnded;
    event.type_name = VoiceEventTypeName(event.type);
    event.source = "desktop";
    if (cause != nullptr)
    {
        event.utterance_id = cause->utterance_id;
    }
    Queue(VoiceEventKind::SpeechActivity, std::move(event), speaking);
}

void MicrophoneVoice::QueueError(std::string code, std::string message,
                                 const VoiceEvent* cause)
{
    VoiceEvent event;
    event.type = VoiceEventType::AsrError;
    event.type_name = VoiceEventTypeName(event.type);
    event.source = "desktop";
    event.error_code = std::move(code);
    event.message = std::move(message);
    event.text = event.message;
    if (cause != nullptr)
    {
        // A derived error is its own event: it gets a fresh event_id,
        // sequence and timestamps, but remains associated with the utterance
        // that caused it.
        event.utterance_id = cause->utterance_id;
        event.turn_id = cause->turn_id;
    }
    Queue(VoiceEventKind::Error, std::move(event));
}

void MicrophoneVoice::ReportProtocolError(std::string message)
{
    ++m_ProtocolErrors;
    if (m_ProtocolErrors != 1 && m_ProtocolErrors % 32 != 0)
    {
        return;
    }
    LOG_WARN("Voice: helper protocol error: " << message);
    QueueError("HELPER_PROTOCOL_ERROR", std::move(message));
}

void MicrophoneVoice::Drain()
{
    std::deque<QueuedVoiceEvent> events = m_Queue.Drain();
    for (const QueuedVoiceEvent& event : events)
    {
        // A Stop/Start replaced the helper session. Anything still queued
        // from the old connection (including a late Ready) is stale. Read the
        // generation per event: a callback in this batch may Start() again.
        const std::uint64_t generation = m_ConnectionGeneration.load();
        if (event.generation != generation)
        {
            continue;
        }
        switch (event.kind)
        {
        case VoiceEventKind::Wake:
            if (m_Callbacks.on_wake)
            {
                m_Callbacks.on_wake(event.voice.utterance_id);
            }
            break;
        case VoiceEventKind::Utterance:
            if (m_Callbacks.on_utterance)
            {
                m_Callbacks.on_utterance(event.voice.text,
                                         event.voice.utterance_id);
            }
            break;
        case VoiceEventKind::Error:
            if (m_Callbacks.on_error)
            {
                const std::string code = event.voice.error_code.empty()
                    ? "VOICE_ERROR"
                    : event.voice.error_code;
                const std::string message = event.voice.message.empty()
                    ? event.voice.text
                    : event.voice.message;
                m_Callbacks.on_error(code, message);
            }
            break;
        case VoiceEventKind::SpeechActivity:
            if (m_Callbacks.on_speech_activity)
            {
                m_Callbacks.on_speech_activity(event.speaking);
            }
            break;
        case VoiceEventKind::Ready:
            // Ready is bound to the connection generation: once per helper
            // session, and again after a Stop/Start or reconnect.
            if (m_ReadyGeneration != event.generation)
            {
                m_ReadyGeneration = event.generation;
                if (m_Callbacks.on_ready)
                {
                    m_Callbacks.on_ready();
                }
            }
            break;
        }
    }
}

void MicrophoneVoice::ArmForCommand()
{
    m_ArmRequested = true;
}

void MicrophoneVoice::SetMuted(bool muted)
{
    m_Muted = muted;
}

bool MicrophoneVoice::SendControl(const char* command)
{
    const int client_fd = m_ClientFd.load();
    if (client_fd < 0)
    {
        return false;
    }
    const std::string text = command;
    if (WriteAllFd(client_fd, text.data(), text.size()))
    {
        return true;
    }
    LOG_WARN("Voice: helper control write failed: "
             << std::strerror(errno));
    m_WriteFailed = true;
    ::shutdown(client_fd, SHUT_RDWR);
    return false;
}

void MicrophoneVoice::SendReset()
{
    SendControl("reset\n");
    // A reset always ends the current utterance from the assistant's point
    // of view; a late SpeechEnded is harmless but a stuck "speaking" would
    // hold the listen window open forever.
    QueueSpeechActivity(false, nullptr);
}

void MicrophoneVoice::SendStart()
{
    SendControl("start\n");
}

std::string MicrophoneVoice::Normalize(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size();)
    {
        const unsigned char value = static_cast<unsigned char>(text[index]);
        if (value < 0x80)
        {
            if (std::isalnum(value) != 0)
            {
                out.push_back(static_cast<char>(value));
            }
            ++index;
            continue;
        }
        bool punctuation = false;
        for (const char* token : kPunctuation)
        {
            if (MatchesAt(text, index, token))
            {
                punctuation = true;
                index += std::strlen(token);
                break;
            }
        }
        if (punctuation)
        {
            continue;
        }
        std::size_t length = 0;
        if ((value & 0xF0) == 0xF0)
        {
            length = 4;
        }
        else if ((value & 0xE0) == 0xE0)
        {
            length = 3;
        }
        else if ((value & 0xC0) == 0xC0)
        {
            length = 2;
        }
        else
        {
            length = 1;
        }
        if (index + length > text.size())
        {
            length = 1;
        }
        out.append(text, index, length);
        index += length;
    }
    return out;
}

std::string MicrophoneVoice::TrimEdge(const std::string& text)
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
        for (const char* token : kPunctuation)
        {
            const std::size_t length = std::strlen(token);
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

void MicrophoneVoice::RetireUtterance(const std::string& utterance_id)
{
    if (utterance_id.empty())
    {
        return;
    }
    if (std::find(m_RetiredUtteranceIds.begin(), m_RetiredUtteranceIds.end(),
                  utterance_id)
        != m_RetiredUtteranceIds.end())
    {
        return;
    }
    m_RetiredUtteranceIds.push_back(utterance_id);
    if (m_RetiredUtteranceIds.size() > 32)
    {
        m_RetiredUtteranceIds.erase(m_RetiredUtteranceIds.begin());
    }
}

void MicrophoneVoice::RetireCurrentUtterance()
{
    RetireUtterance(m_CurrentUtteranceId);
    if (m_WakeUtteranceId != m_CurrentUtteranceId)
    {
        RetireUtterance(m_WakeUtteranceId);
    }
}

bool MicrophoneVoice::IsRetired(const std::string& utterance_id) const
{
    return !utterance_id.empty()
        && std::find(m_RetiredUtteranceIds.begin(),
                     m_RetiredUtteranceIds.end(), utterance_id)
            != m_RetiredUtteranceIds.end();
}

void MicrophoneVoice::ProcessText(const std::string& delta)
{
    if (delta.empty() || m_Muted.load())
    {
        return;
    }
    if (m_HeardLogged < 50)
    {
        ++m_HeardLogged;
        LOG_INFO("Voice: partial text (" << delta.size() << " bytes)");
    }

    // Partials are only used to detect the wake phrase early. They never
    // become a command: the helper's VAD/recognition final is the sole
    // utterance boundary.
    if (m_Armed)
    {
        return;
    }

    m_Buffer += delta;
    if (m_Buffer.size() > 512)
    {
        m_Buffer.erase(0, m_Buffer.size() - 512);
    }
    if (!m_WakeDetector->Contains(Normalize(m_Buffer)))
    {
        return;
    }

    m_Armed = true;
    if (m_CurrentUtteranceId.empty())
    {
        m_CurrentUtteranceId = common::Uuid::Generate().ToString();
    }
    m_WakeUtteranceId = m_CurrentUtteranceId;
    m_Buffer.clear();
    LOG_INFO("Voice: wake phrase matched (asr_fallback)");

    VoiceEvent wake;
    wake.type = VoiceEventType::WakeWordDetected;
    wake.type_name = VoiceEventTypeName(wake.type);
    wake.source = "wake_word";
    wake.utterance_id = m_WakeUtteranceId;
    wake.reason = "asr_fallback";
    Queue(VoiceEventKind::Wake, std::move(wake));
}

void MicrophoneVoice::HandleFinalText(const std::string& text,
                                      const std::string& utterance_id)
{
    if (text.empty() || m_Muted.load())
    {
        return;
    }

    const std::string normalized = Normalize(text);
    if (!m_Armed)
    {
        // If partial events were lost, the final transcript can still wake.
        if (!m_WakeDetector->Contains(normalized))
        {
            return;
        }
        m_Armed = true;
        m_WakeUtteranceId = utterance_id.empty()
            ? (m_CurrentUtteranceId.empty()
                   ? common::Uuid::Generate().ToString()
                   : m_CurrentUtteranceId)
            : utterance_id;
        m_CurrentUtteranceId = m_WakeUtteranceId;
        m_Buffer.clear();
        LOG_INFO("Voice: wake phrase matched in final transcript");
        VoiceEvent wake;
        wake.type = VoiceEventType::WakeWordDetected;
        wake.type_name = VoiceEventTypeName(wake.type);
        wake.source = "wake_word";
        wake.utterance_id = m_WakeUtteranceId;
        wake.reason = "asr_fallback_final";
        Queue(VoiceEventKind::Wake, std::move(wake));
    }

    // The wake utterance can end with no command. Stay armed; the next final
    // is the command.
    if (m_WakeDetector->IsWakeOnly(normalized))
    {
        return;
    }

    const std::string command = TrimEdge(text);
    if (command.empty())
    {
        return;
    }

    std::string id = utterance_id;
    if (id.empty())
    {
        id = m_CurrentUtteranceId.empty() ? m_WakeUtteranceId
                                          : m_CurrentUtteranceId;
    }
    if (id.empty())
    {
        id = common::Uuid::Generate().ToString();
    }

    m_Armed = false;
    m_Buffer.clear();
    RetireUtterance(id);
    RetireCurrentUtterance();
    m_CurrentUtteranceId.clear();
    m_WakeUtteranceId.clear();
    SendReset();

    LOG_INFO("Voice: command finalized (" << command.size()
                                          << " bytes, asr_final)");
    VoiceEvent utterance;
    utterance.type = VoiceEventType::UtteranceFinalized;
    utterance.type_name = VoiceEventTypeName(utterance.type);
    utterance.source = "desktop";
    utterance.utterance_id = std::move(id);
    utterance.reason = "asr_final";
    utterance.text = command;
    Queue(VoiceEventKind::Utterance, std::move(utterance));
}

void MicrophoneVoice::Reset()
{
    m_ArmRequested.store(false);
    m_Queue.Clear();
    m_ResetRequested.store(true);
}

void MicrophoneVoice::CheckSilence()
{
    if (m_ResetRequested.exchange(false))
    {
        m_ArmRequested.store(false);
        m_Armed = false;
        m_Buffer.clear();
        RetireCurrentUtterance();
        m_CurrentUtteranceId.clear();
        m_WakeUtteranceId.clear();
        SendReset();
        LOG_INFO("Voice: reset after listening ended");
    }

    const bool muted = m_Muted.load();
    if (muted != m_MuteApplied)
    {
        m_MuteApplied = muted;
        m_Armed = false;
        m_Buffer.clear();
        RetireCurrentUtterance();
        m_CurrentUtteranceId.clear();
        m_WakeUtteranceId.clear();
        SendReset();
        LOG_INFO((muted ? "Voice: muted while the assistant speaks"
                        : "Voice: listening resumed"));
    }
    if (muted)
    {
        return;
    }
    if (m_ArmRequested.exchange(false))
    {
        m_Armed = true;
        m_Buffer.clear();
        m_CurrentUtteranceId.clear();
        m_WakeUtteranceId = common::Uuid::Generate().ToString();
        SendStart();
        LOG_INFO("Voice: armed by keyboard (speak the command)");
    }
}

void MicrophoneVoice::ProcessLine(const std::string& line)
{
    common::JsonValue value;
    if (!common::JsonValue::TryParse(line, value))
    {
        ReportProtocolError("helper line is not valid JSON");
        return;
    }
    if (!value.IsObject())
    {
        ReportProtocolError("helper line is not a JSON object");
        return;
    }
    if (value.Find("type") == nullptr)
    {
        ProcessLegacyLine(value);
        return;
    }

    VoiceEvent event;
    std::string error;
    if (!ParseVoiceEvent(line, event, &error))
    {
        ReportProtocolError("invalid helper event: " + error);
        return;
    }
    if (event.type == VoiceEventType::Unknown)
    {
        LOG_INFO("Voice: ignoring unknown helper event " << event.type_name);
        return;
    }
    TrackHelperSequence(event);
    ProcessVoiceEvent(event);
}

void MicrophoneVoice::ProcessLegacyLine(const common::JsonValue& value)
{
    const std::string error = value.StringOr("error", std::string());
    if (!error.empty())
    {
        QueueError("HELPER_ERROR", error);
        return;
    }
    const std::string debug = value.StringOr("debug", std::string());
    if (!debug.empty())
    {
        LOG_INFO("Voice helper: " << debug);
    }
    const common::JsonValue* level = value.Find("rms");
    if (level != nullptr && level->IsNumber() && m_LevelLogged < 12
        && level->AsDouble() > 0.05)
    {
        ++m_LevelLogged;
        LOG_INFO("Voice level: " << level->AsDouble());
    }
    const std::string text = value.StringOr("text", std::string());
    if (!text.empty() && !m_Muted.load())
    {
        ProcessText(text);
    }
}

void MicrophoneVoice::TrackHelperSequence(const VoiceEvent& event)
{
    if (event.sequence == 0)
    {
        return;
    }
    if (m_LastHelperSequence != 0)
    {
        if (event.sequence <= m_LastHelperSequence)
        {
            ++m_OutOfOrderEvents;
            LOG_WARN("Voice: helper event out of order (seq "
                     << event.sequence << " <= " << m_LastHelperSequence
                     << ", total " << m_OutOfOrderEvents << ")");
        }
        else if (event.sequence != m_LastHelperSequence + 1)
        {
            ++m_SequenceGaps;
            LOG_WARN("Voice: helper sequence gap (expected "
                     << (m_LastHelperSequence + 1) << ", got "
                     << event.sequence << ", total " << m_SequenceGaps
                     << ")");
        }
    }
    m_LastHelperSequence = std::max(m_LastHelperSequence, event.sequence);
}

void MicrophoneVoice::ProcessVoiceEvent(const VoiceEvent& event)
{
    switch (event.type)
    {
    case VoiceEventType::Hello:
        LOG_INFO("Voice: helper hello protocol=" << event.protocol
                                                  << " helper_session="
                                                  << event.session_id
                                                  << " assistant_session="
                                                  << m_SessionId);
        if (!event.session_id.empty() && event.session_id != m_SessionId)
        {
            LOG_WARN("Voice: helper session differs from the assistant "
                     "session; using the assistant session for all events");
        }
        if (event.protocol == 0)
        {
            LOG_WARN("Voice: helper did not report a protocol version");
        }
        else if (event.protocol < 2)
        {
            LOG_WARN("Voice: helper protocol " << event.protocol
                                               << " is legacy; IDs may be missing");
        }
        else if (event.protocol > 2)
        {
            LOG_WARN("Voice: helper protocol " << event.protocol
                                               << " is newer than supported 2; "
                                                  "unknown events are ignored");
        }
        return;

    case VoiceEventType::AudioDeviceReady:
        LOG_INFO("Voice: audio device ready ("
                 << (event.reason.empty() ? "initial" : event.reason) << ")");
        Queue(VoiceEventKind::Ready, event);
        return;

    case VoiceEventType::AudioCaptureStarted:
        LOG_INFO("Voice: audio capture started ("
                 << (event.reason.empty() ? "initial" : event.reason) << ")");
        return;

    case VoiceEventType::AudioDeviceLost:
        LOG_WARN("Voice: audio device lost");
        QueueError(event.error_code.empty() ? "AUDIO_DEVICE_LOST"
                                            : event.error_code,
                   event.message.empty() ? "audio input device was lost"
                                         : event.message,
                   &event);
        m_Armed = false;
        m_Buffer.clear();
        RetireCurrentUtterance();
        m_CurrentUtteranceId.clear();
        m_WakeUtteranceId.clear();
        return;

    case VoiceEventType::AudioFrameStats:
        if (event.has_rms && m_LevelLogged < 12 && event.rms > 0.05)
        {
            ++m_LevelLogged;
            LOG_INFO("Voice level: " << event.rms);
        }
        if (event.dropped_frames > 0)
        {
            LOG_WARN("Voice: helper dropped " << event.dropped_frames
                                              << " audio buffer(s)");
        }
        return;

    case VoiceEventType::WakeWordDetected:
        return;

    case VoiceEventType::ListenTimeout:
        return;

    case VoiceEventType::SpeechStarted:
        if (IsRetired(event.utterance_id))
        {
            LOG_INFO("Voice: stale SpeechStarted ignored");
            return;
        }
        if (!event.utterance_id.empty())
        {
            m_CurrentUtteranceId = event.utterance_id;
        }
        LOG_INFO("Voice: speech started (" << event.reason << ", utterance="
                                                       << event.utterance_id
                                                       << ", seq="
                                                       << event.sequence
                                                       << ")");
        QueueSpeechActivity(true, &event);
        return;

    case VoiceEventType::SpeechEnded:
        LOG_INFO("Voice: speech ended (" << event.reason << ", "
                                       << event.duration_ms << " ms, utterance="
                                       << event.utterance_id << ", seq="
                                       << event.sequence << ")");
        QueueSpeechActivity(false, &event);
        return;

    case VoiceEventType::AsrStarted:
        if (IsRetired(event.utterance_id))
        {
            LOG_INFO("Voice: stale ASRStarted ignored");
            return;
        }
        if (!event.utterance_id.empty())
        {
            m_CurrentUtteranceId = event.utterance_id;
        }
        LOG_INFO("Voice: ASR started (" << event.reason << ", utterance="
                                                 << event.utterance_id
                                                 << ", seq=" << event.sequence
                                                 << ")");
        return;

    case VoiceEventType::AsrPartial:
        if (m_Muted.load() || IsRetired(event.utterance_id))
        {
            return;
        }
        if (!event.utterance_id.empty())
        {
            m_CurrentUtteranceId = event.utterance_id;
        }
        ProcessText(event.text);
        return;

    case VoiceEventType::AsrFinal:
        if (IsRetired(event.utterance_id))
        {
            LOG_INFO("Voice: stale ASRFinal ignored (utterance="
                     << event.utterance_id << ")");
            return;
        }
        if (!event.utterance_id.empty())
        {
            m_CurrentUtteranceId = event.utterance_id;
        }
        if (!m_Muted.load())
        {
            HandleFinalText(event.text.empty() ? event.full_text
                                               : event.text,
                            event.utterance_id);
        }
        LOG_INFO("Voice: ASR final (" << event.text.size()
                                      << " bytes, "
                                      << event.duration_ms << " ms, utterance="
                                      << event.utterance_id << ", seq="
                                      << event.sequence << ")");
        return;

    case VoiceEventType::UtteranceFinalized:
        LOG_INFO("Voice: utterance finalized (" << event.reason << ", "
                                                << event.duration_ms
                                                << " ms, utterance="
                                                << event.utterance_id
                                                << ", seq=" << event.sequence
                                                << ")");
        return;

    case VoiceEventType::AsrError:
        QueueError(event.error_code.empty() ? "ASR_ERROR"
                                            : event.error_code,
                   event.message.empty() ? "speech recognition failed"
                                         : event.message,
                   &event);
        m_Armed = false;
        m_Buffer.clear();
        RetireCurrentUtterance();
        m_CurrentUtteranceId.clear();
        m_WakeUtteranceId.clear();
        return;

    case VoiceEventType::Unknown:
        return;
    }
}

void MicrophoneVoice::ReaderLoop()
{
    const auto accept_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (m_Running.load()
           && std::chrono::steady_clock::now() < accept_deadline)
    {
        pollfd watched{m_ListenFd, POLLIN, 0};
        const int ready = ::poll(&watched, 1, 200);
        if (ready < 0 && errno != EINTR)
        {
            break;
        }
        if (ready <= 0)
        {
            continue;
        }
        m_ClientFd = ::accept(m_ListenFd, nullptr, nullptr);
        break;
    }
    const int client_fd = m_ClientFd.load();
    if (client_fd >= 0)
    {
#if defined(SO_NOSIGPIPE)
        // Darwin has no MSG_NOSIGNAL; without this a write to a helper that
        // exited would raise SIGPIPE and terminate the assistant.
        int no_sigpipe = 1;
        static_cast<void>(::setsockopt(client_fd, SOL_SOCKET, SO_NOSIGPIPE,
                                       &no_sigpipe, sizeof(no_sigpipe)));
#endif
        LOG_INFO("Voice: speech helper connected");
    }
    if (client_fd < 0)
    {
        // The reader is leaving for good. Clear the running flag before
        // reporting so the next Start() sees a stopped service and rebuilds
        // the socket/helper session instead of trusting a stale `true`.
        if (m_Running.exchange(false))
        {
            QueueError("HELPER_CONNECT_TIMEOUT",
                       "speech helper did not connect; check microphone and "
                       "speech permissions in System Settings");
        }
        return;
    }

    std::string buffer;
    while (m_Running.load())
    {
        pollfd watched{client_fd, POLLIN, 0};
        const int ready = ::poll(&watched, 1, 200);
        if (ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }
        if (ready == 0)
        {
            CheckSilence();
            continue;
        }
        char chunk[4096];
        const ssize_t received = ::read(client_fd, chunk, sizeof(chunk));
        if (received <= 0)
        {
            break;
        }
        buffer.append(chunk, static_cast<std::size_t>(received));
        std::size_t newline = std::string::npos;
        while ((newline = buffer.find('\n')) != std::string::npos)
        {
            const std::string line = buffer.substr(0, newline);
            buffer.erase(0, newline + 1);
            ProcessLine(line);
        }
        if (buffer.size() > 65536)
        {
            buffer.clear();
        }
        CheckSilence();
    }
    // Mark the connection dead before queuing so Start() can immediately
    // rebuild the helper session. Stop() may have won the exchange; in that
    // case the shutdown is intentional and needs no error event.
    if (m_Running.exchange(false))
    {
        if (m_WriteFailed.exchange(false))
        {
            QueueError("HELPER_WRITE_FAILED",
                       "the speech helper connection failed while sending a "
                       "command");
        }
        else
        {
            QueueError("HELPER_DISCONNECTED", "speech helper disconnected");
        }
    }
}

} // namespace klina::app
