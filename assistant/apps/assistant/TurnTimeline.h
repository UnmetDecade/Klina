#pragma once

#include <chrono>
#include <optional>
#include <string>

namespace klina::app
{

// Desktop-side half of the per-turn metrics. The bridge already reports the
// model-side record (tokens, cost, tool round trips); this records what the
// user actually experienced: when text, speech and the visual publication
// first arrived, and when the turn reached a terminal state.
//
// The two records share turn_id/session_id so they can be joined. A timing
// the desktop cannot observe is written as null with availability
// "unavailable"; it is never reported as zero.
//
// Recording is opt-in per InteractionSession instance so a synthetic or demo
// session cannot append to the operator's metrics file.
class TurnTimeline
{
public:
    TurnTimeline() = default;
    explicit TurnTimeline(std::string path);

    // The same file the bridge writes, resolved from
    // KLINA_TURN_TIMELINE_FILE, KLINA_TURN_METRICS_FILE, KLINA_RUNTIME_DIR or
    // the platform default.
    static std::string ResolvePath();

    bool Enabled() const { return !m_Path.empty(); }

    void Begin(std::string session_id, std::string turn_id,
               const std::string& start_event);
    void MarkVisibleText();
    void MarkSpeech();
    void MarkVisualPublish();
    // Task book §10.4 keeps the stages apart: an artifact published (bridge),
    // prepared (hidden load), activated (on screen) and page-rendered are
    // different facts. A stage the desktop never observed is written as
    // unavailable; only an observed stage may report a count, including 0.
    void MarkArtifactPublished(bool new_version);
    // Visual-first gate: required at the reply, released or failed later. Waits
    // and the terminal outcome of the gate are measured separately from the
    // text/speech marks, so a turn held by the gate is visible in the record.
    void MarkVisualGateRequired();
    void MarkVisualGateReleased(const std::string& outcome);
    void MarkVisualPrepare(bool ok);
    // One completed activation outcome: `ok` true when the version reached
    // the screen (the compatibility Show() path also counts).
    void MarkVisualActivate(bool ok);
    // A candidate that failed or crashed before it could stay on screen.
    void MarkVisualRenderFailed();
    // Set only by an interaction probe that actually exercised the page; it
    // stays unavailable otherwise.
    void MarkVisualInteraction(bool ok);
    // Records that a published version reached the screen. A render time is
    // written only when the page measured a real first frame; a
    // backend-ready fallback keeps first/final render unavailable and names
    // the basis instead of inventing a number.
    void MarkRender(bool real_first_frame, const std::string& switch_basis,
                    const std::string& first_frame_source = std::string());
    // Stamps the moment the turn reached a terminal state without writing the
    // record yet: the session still has to release the visual gate, speak the
    // failure notice or observe one more interaction, and those belong to the
    // same record.
    void MarkTurnComplete();
    bool Active() const { return m_Active; }
    // Writes one JSONL record. The completion time is the one stamped by
    // MarkTurnComplete() when present, otherwise now. Safe to call once per
    // turn; later calls are ignored so a duplicate terminal event cannot
    // create a second record.
    void Finish(const std::string& status);

private:
    double ElapsedMs() const;
    void MarkOnce(std::optional<double>& slot);

    std::string m_Path;
    bool m_Active = false;
    std::chrono::steady_clock::time_point m_Started;
    std::string m_SessionId;
    std::string m_TurnId;
    std::string m_StartEvent;
    std::optional<double> m_GateStartMs;
    std::optional<double> m_GateWaitMs;
    std::string m_GateOutcome = "unavailable";
    std::optional<double> m_VisibleTextMs;
    std::optional<double> m_SpeechMs;
    std::optional<double> m_VisualPublishMs;
    std::optional<double> m_RenderMs;
    std::optional<double> m_FinalRenderMs;
    std::optional<double> m_TurnCompleteMs;
    std::string m_SwitchBasis;
    std::string m_FirstFrameSource;
    bool m_RealFirstFrame = false;
    // §10.4 stage counters. Each slot stays empty until that stage is
    // observed, so an unobserved stage is unavailable rather than zero.
    bool m_PublishObserved = false;
    int m_PublishEvents = 0;
    int m_PublishedVersions = 0;
    std::optional<int> m_PrepareAttempts;
    std::optional<int> m_PrepareSuccesses;
    std::optional<int> m_ActivateOutcomes;
    std::optional<int> m_ActivateSuccesses;
    std::optional<int> m_RenderFailures;
    std::optional<bool> m_VisualInteraction;
};

} // namespace klina::app
