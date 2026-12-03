#include "apps/assistant/TurnTimeline.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Time.h"

namespace klina::app
{

namespace
{

using common::JsonValue;

std::string Environment(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

JsonValue Metric(const std::optional<double>& value)
{
    JsonValue::Object object{
        {"value", value.has_value() ? JsonValue(*value) : JsonValue()},
        {"availability",
         JsonValue(value.has_value() ? "measured" : "unavailable")},
    };
    return JsonValue(std::move(object));
}

JsonValue CountMetric(const std::optional<int>& value)
{
    JsonValue::Object object{
        {"value", value.has_value() ? JsonValue(*value) : JsonValue()},
        {"availability",
         JsonValue(value.has_value() ? "measured" : "unavailable")},
    };
    return JsonValue(std::move(object));
}

bool AppendLine(const std::string& path, const std::string& line)
{
    if (path.empty())
    {
        return false;
    }
    std::error_code error;
    const std::filesystem::path parent =
        std::filesystem::path(path).parent_path();
    if (!parent.empty())
    {
        std::filesystem::create_directories(parent, error);
    }
    const int fd = ::open(path.c_str(),
                          O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return false;
    }
    const std::string payload = line + "\n";
    std::size_t offset = 0;
    while (offset < payload.size())
    {
        const ssize_t written = ::write(fd, payload.data() + offset,
                                        payload.size() - offset);
        if (written <= 0)
        {
            ::close(fd);
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    ::close(fd);
    return true;
}

} // namespace

TurnTimeline::TurnTimeline(std::string path) : m_Path(std::move(path))
{
}

std::string TurnTimeline::ResolvePath()
{
    const std::string explicit_file = Environment("KLINA_TURN_TIMELINE_FILE");
    if (!explicit_file.empty())
    {
        return explicit_file;
    }
    // The bridge honours KLINA_TURN_METRICS_FILE; sharing the same file lets
    // a reader join both halves by turn_id.
    const std::string bridge_file = Environment("KLINA_TURN_METRICS_FILE");
    if (!bridge_file.empty())
    {
        return bridge_file;
    }
    const std::string runtime = Environment("KLINA_RUNTIME_DIR");
    if (!runtime.empty())
    {
        return runtime + "/context/turn-metrics.jsonl";
    }
    const std::string home = std::getenv("HOME") == nullptr
        ? std::string() : std::string(std::getenv("HOME"));
    if (!home.empty())
    {
        return home + "/Library/Application Support/Klina/context/"
            "turn-metrics.jsonl";
    }
    return "/tmp/klina-context/turn-metrics.jsonl";
}

void TurnTimeline::Begin(std::string session_id, std::string turn_id,
                         const std::string& start_event)
{
    if (!Enabled())
    {
        return;
    }
    m_Active = true;
    m_Started = std::chrono::steady_clock::now();
    m_SessionId = std::move(session_id);
    m_TurnId = std::move(turn_id);
    m_StartEvent = start_event;
    m_GateStartMs.reset();
    m_GateWaitMs.reset();
    m_GateOutcome = "unavailable";
    m_VisibleTextMs.reset();
    m_SpeechMs.reset();
    m_VisualPublishMs.reset();
    m_RenderMs.reset();
    m_FinalRenderMs.reset();
    m_TurnCompleteMs.reset();
    m_SwitchBasis.clear();
    m_FirstFrameSource.clear();
    m_RealFirstFrame = false;
    m_PublishObserved = false;
    m_PublishEvents = 0;
    m_PublishedVersions = 0;
    m_PrepareAttempts.reset();
    m_PrepareSuccesses.reset();
    m_ActivateOutcomes.reset();
    m_ActivateSuccesses.reset();
    m_RenderFailures.reset();
    m_VisualInteraction.reset();
}

double TurnTimeline::ElapsedMs() const
{
    if (!m_Active)
    {
        return 0.0;
    }
    const auto elapsed = std::chrono::steady_clock::now() - m_Started;
    return static_cast<double>(
        std::chrono::duration_cast<std::chrono::microseconds>(elapsed)
            .count())
        / 1000.0;
}

void TurnTimeline::MarkOnce(std::optional<double>& slot)
{
    if (m_Active && !slot.has_value())
    {
        slot = ElapsedMs();
    }
}

void TurnTimeline::MarkVisibleText()
{
    MarkOnce(m_VisibleTextMs);
}

void TurnTimeline::MarkSpeech()
{
    MarkOnce(m_SpeechMs);
}

void TurnTimeline::MarkVisualPublish()
{
    MarkOnce(m_VisualPublishMs);
}

void TurnTimeline::MarkArtifactPublished(bool new_version)
{
    if (!m_Active)
    {
        return;
    }
    m_PublishObserved = true;
    ++m_PublishEvents;
    if (new_version)
    {
        ++m_PublishedVersions;
    }
}

void TurnTimeline::MarkVisualGateRequired()
{
    MarkOnce(m_GateStartMs);
}

void TurnTimeline::MarkVisualGateReleased(const std::string& outcome)
{
    if (!m_Active)
    {
        return;
    }
    m_GateOutcome = outcome.empty() ? "unavailable" : outcome;
    if (m_GateStartMs.has_value() && !m_GateWaitMs.has_value())
    {
        m_GateWaitMs = ElapsedMs() - *m_GateStartMs;
    }
}

void TurnTimeline::MarkVisualPrepare(bool ok)
{
    if (!m_Active)
    {
        return;
    }
    if (!m_PrepareAttempts.has_value())
    {
        m_PrepareAttempts = 0;
        m_PrepareSuccesses = 0;
    }
    ++*m_PrepareAttempts;
    if (ok)
    {
        ++*m_PrepareSuccesses;
    }
}

void TurnTimeline::MarkVisualActivate(bool ok)
{
    if (!m_Active)
    {
        return;
    }
    if (!m_ActivateOutcomes.has_value())
    {
        m_ActivateOutcomes = 0;
        m_ActivateSuccesses = 0;
        m_RenderFailures = 0;
    }
    ++*m_ActivateOutcomes;
    if (ok)
    {
        ++*m_ActivateSuccesses;
    }
}

void TurnTimeline::MarkVisualRenderFailed()
{
    if (!m_Active)
    {
        return;
    }
    if (!m_ActivateOutcomes.has_value())
    {
        m_ActivateOutcomes = 0;
        m_ActivateSuccesses = 0;
    }
    ++*m_ActivateOutcomes;
    if (!m_RenderFailures.has_value())
    {
        m_RenderFailures = 0;
    }
    ++*m_RenderFailures;
}

void TurnTimeline::MarkVisualInteraction(bool ok)
{
    if (m_Active)
    {
        m_VisualInteraction = ok;
    }
}

void TurnTimeline::MarkRender(bool real_first_frame,
                              const std::string& switch_basis,
                              const std::string& first_frame_source)
{
    if (!m_Active)
    {
        return;
    }
    m_SwitchBasis = switch_basis;
    if (!first_frame_source.empty())
    {
        m_FirstFrameSource = first_frame_source;
    }
    m_RealFirstFrame = real_first_frame;
    if (!real_first_frame)
    {
        // The latest version is on screen but no page-measured frame exists.
        // Leave first/final render unavailable rather than writing the
        // activation time as if it were a render.
        m_FinalRenderMs.reset();
        return;
    }
    if (!m_RenderMs.has_value())
    {
        m_RenderMs = ElapsedMs();
    }
    // The newest real render is the current final version's render.
    m_FinalRenderMs = ElapsedMs();
}

void TurnTimeline::MarkTurnComplete()
{
    MarkOnce(m_TurnCompleteMs);
}

void TurnTimeline::Finish(const std::string& status)
{
    if (!m_Active)
    {
        return;
    }
    if (!m_TurnCompleteMs.has_value())
    {
        m_TurnCompleteMs = ElapsedMs();
    }
    m_Active = false;
    JsonValue::Object record{
        {"schema", JsonValue("klina.turn_timeline.v1")},
        {"session_id", JsonValue(m_SessionId)},
        {"turn_id", JsonValue(m_TurnId)},
        {"start_event", JsonValue(m_StartEvent)},
        {"status", JsonValue(status)},
        {"timestamp_ms", JsonValue(common::UnixMillis(common::Now()))},
        {"first_visible_text_ms", Metric(m_VisibleTextMs)},
        {"first_speech_ms", Metric(m_SpeechMs)},
        {"first_visual_publish_ms", Metric(m_VisualPublishMs)},
        {"first_render_ms", Metric(m_RenderMs)},
        {"final_render_ms", Metric(m_FinalRenderMs)},
        {"turn_complete_ms", Metric(m_TurnCompleteMs)},
        {"artifact_version_count",
         CountMetric(m_PublishObserved
                         ? std::optional<int>(m_PublishedVersions)
                         : std::nullopt)},
        {"artifact_published_count",
         CountMetric(m_PublishObserved
                         ? std::optional<int>(m_PublishEvents)
                         : std::nullopt)},
        {"artifact_prepare_success", CountMetric(m_PrepareSuccesses)},
        {"artifact_activate_success", CountMetric(m_ActivateSuccesses)},
        {"artifact_rendered_count", CountMetric(m_ActivateSuccesses)},
        {"artifact_render_failed_count", CountMetric(m_RenderFailures)},
        {"first_frame_source",
         JsonValue(m_FirstFrameSource.empty() ? std::string("unavailable")
                                              : m_FirstFrameSource)},
        {"switch_basis",
         JsonValue(m_SwitchBasis.empty() ? "unavailable" : m_SwitchBasis)},
        {"visual_interaction_success",
         CountMetric(m_VisualInteraction.has_value()
                         ? std::optional<int>(*m_VisualInteraction ? 1 : 0)
                         : std::nullopt)},
        {"real_first_frame", JsonValue(m_RealFirstFrame)},
        {"visual_gate_wait_ms", Metric(m_GateWaitMs)},
        {"visual_gate_outcome", JsonValue(m_GateOutcome)},
    };
    AppendLine(m_Path, JsonValue(std::move(record)).Dump());
}

} // namespace klina::app
