#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "apps/assistant/TurnTimeline.h"
#include "apps/assistant/voice/AudioPlayer.h"
#include "apps/assistant/voice/SpeechSynthesizer.h"
#include "klina/client/IAssistantClient.h"

namespace klina::app
{

struct VisualWeights
{
    float idleMix = 1.0f;
    float listenMix = 0.0f;
    float thinkMix = 0.0f;
    float speakMix = 0.0f;
    float audioLevel = 0.0f;
    // Device/task activity and a decaying error impulse. Both are additive to
    // the existing four mixes, so a renderer that ignores them is unchanged.
    float activityMix = 0.0f;
    float errorMix = 0.0f;
};

// Presentation-level events derived from the client stream. They carry no
// authority: they only drive HUD emphasis, never tool execution or policy.
enum class PresentationEventKind
{
    DeviceActivity = 0,
    TaskProgress,
    Error,
};

const char* PresentationEventKindName(PresentationEventKind kind);

struct PresentationEvent
{
    PresentationEventKind kind = PresentationEventKind::TaskProgress;
    std::string text;
    float intensity = 0.5f;
    domain::TurnId turn_id;
};

// Desktop-owned presentation state. Task status comes from the client; the
// local phase also covers wake/listen/audio timing so TurnCompleted never
// cuts a reply short.
struct AssistantPresentationState
{
    enum class Phase
    {
        Idle = 0,
        Listening,
        Thinking,
        Speaking,
        // Post-answer free exploration. The scene stays on stage and the
        // desktop owns the camera; any wake word takes priority and returns
        // to Listening. Only a scene that is actually installed can enter it.
        Exploring,
    };

    enum class TaskPhase
    {
        None = 0,
        Accepted,
        Running,
        Completed,
        Failed,
        Cancelled,
    };

    Phase phase = Phase::Idle;
    TaskPhase taskPhase = TaskPhase::None;
    bool audioPlaying = false;
    domain::TurnId activeTurn;
    VisualWeights weights;
    float audioLevel = 0.0f;
    std::string lastSpeech;
    // Live text shown while the turn is still running. It is the only field a
    // stream delta writes, so a partial sentence never becomes the spoken
    // reply, never feeds the display manifest and never survives a terminal
    // event unchanged. On TurnReply it is replaced by the final guarded text.
    std::string visibleText;
    // The final command that produced the current reply. Only the presentation
    // layer (scene selection) reads it; it is never logged or persisted.
    std::string lastCommand;
    // Opaque Completed payload carried by the last TurnReply. It may hold an
    // untrusted `presentation` hint; only the scene
    // seam validates it. "{}" means none.
    std::string lastPayloadJson = "{}";

    // Newest committed display manifest published by the agent during the
    // active turn (the stream's `artifact_published` event). This is
    // observability only: the window never displays a streamed publication.
    // Only the artifact carried by the completed reply may be shown. Bounded
    // by the stream hub and validated again by the Display Host; empty means
    // none.
    std::string publishedDisplayJson;
    // Rises with every accepted publication so diagnostics can tell
    // a genuinely new version from a replayed or coalesced event.
    std::uint64_t publishedDisplaySeq = 0;

    // Voice-session diagnostics. A voice session starts at WakeWordDetected
    // and ends when the presentation returns to Idle. wake_mode is
    // "asr_fallback" for the current transcript-based detector.
    std::string voice_session_id;
    std::string utterance_id;
    std::string wake_mode;
    std::string last_error_code;

    // TTS evidence for the desktop runtime health snapshot. Milliseconds since
    // the epoch, 0 when there is no evidence yet. Local status only.
    std::uint64_t last_tts_success_ms = 0;
    std::uint64_t last_tts_error_ms = 0;
    std::string last_tts_error;
};

// Visual-first output gate. A reply that carries a visual artifact or a
// native scene holds its text and speech until the shell reports a real first
// frame for the exact artifact it prepared. Backend readiness, a hidden load
// and a page `load_fallback` are not evidence, so none of them opens the gate.
// The gate also rejects late evidence from an older turn: session, turn,
// artifact and version must all match before text or speech is released.
enum class VisualGateState
{
    NotRequired = 0,
    // The reply carries a visual, but the shell has not named the artifact it
    // will show yet. A short decision window prevents a silent hang when the
    // shell is not running.
    AwaitingDecision,
    // The shell named the candidate (Prepare / compile) but no rendered frame
    // has been measured.
    Preparing,
    // The candidate is on screen or being mounted, still without a real frame.
    WaitingFirstFrame,
    // A real first frame was observed; text and then speech may be released.
    Ready,
    // Prepare/render/first-frame failed or timed out. Text and speech are
    // released with one deterministic note; the valid answer is preserved.
    Failed,
};

const char* VisualGateStateName(VisualGateState state);

struct VisualGateStatus
{
    VisualGateState state = VisualGateState::NotRequired;
    bool required = false;
    bool textAllowed = true;
    bool speechAllowed = true;
    std::string sessionId;
    std::string turnId;
    std::string artifactId;
    std::string version;
    std::string failureStage;
    std::string failureError;
    // Shown instead of the answer while text is held (for example
    // "正在准备视觉内容…"). Empty once the gate is open or not required.
    std::string statusText;

    bool Waiting() const
    {
        return state == VisualGateState::AwaitingDecision
            || state == VisualGateState::Preparing
            || state == VisualGateState::WaitingFirstFrame;
    }
};

const char* PresentationPhaseName(AssistantPresentationState::Phase phase);
const char* PresentationTaskPhaseName(
    AssistantPresentationState::TaskPhase phase);

// Interaction plane: local wake/listen timeout, turn submission, event
// draining, TTS and audio playback, and smoothed visual weights. It only talks
// to the client contract and the voice interfaces, so the same shell works
// with the in-process client today and the IPC client later.
class InteractionSession
{
public:
    // record_timeline is opt-in so tooling never appends synthetic turns to
    // the operator's metrics file. The desktop composition enables it.
    InteractionSession(client::IAssistantClient& client,
                       std::unique_ptr<voice::ISpeechSynthesizer> synthesizer,
                       std::unique_ptr<voice::IAudioPlayer> player,
                       bool record_timeline = false);
    ~InteractionSession();

    InteractionSession(const InteractionSession&) = delete;
    InteractionSession& operator=(const InteractionSession&) = delete;

    // Wake word "嘿，克琳娜". Ignored while thinking or speaking. The
    // overload carries the front end's utterance id and detector mode; the
    // real and simulated voice paths use "asr_fallback".
    void Wake();
    void Wake(const std::string& utterance_id, const std::string& wake_mode);

    // A final command heard after the wake word. `Submit` is the keyboard /
    // compatibility entry point; `SubmitFinal` checks the utterance id so a
    // late final from an older utterance cannot submit into a newer listen.
    void Submit(const std::string& utterance);
    void SubmitFinal(const std::string& utterance,
                     const std::string& utterance_id);

    // ASR / audio-device / protocol error. Listening returns to Idle with an
    // explicit code; a running Turn keeps ownership of the phase.
    void VoiceError(const std::string& code, const std::string& message);

    // Drops local work and cancels the active task.
    void Cancel();

    // Writes the per-turn record if the application closes before the session
    // returned to idle (quitting while the answer is still spoken). The
    // completion time is the one stamped by the terminal event; a turn with
    // no terminal event is recorded as aborted.
    void SettleTimeline();

    // Selects the voice used for the next reply. Safe while a synthesis is
    // running; backends without a choice of voice ignore it.
    void SetVoice(const std::string& voice);

    // Post-answer behaviour from assistant.json. Turning exploration off while
    // the session is already Exploring exits to standby immediately; turning
    // it on applies to the next answer and never creates a scene by itself.
    void SetExploration(bool enabled, float inactivityTimeoutSeconds);
    // Set every frame by the shell: true only when a KHSE scene is installed
    // and can actually be explored. An answer without one falls back to the
    // standard follow-up window instead of entering an empty mode.
    void SetSceneAvailable(bool available);
    // A real user action (mouse look, movement key, pointer click) inside
    // Exploring restarts the inactivity clock. Micro-jitter must not call it.
    void NoteExplorationActivity();

    // The shell put a published version on screen. `real_first_frame` is true
    // only for a page-measured rendered frame; `basis` is the switch_basis
    // the Display Host recorded. Written into the turn timeline so an
    // activated-but-unmeasured version is never reported as a real render.
    void NoteVisualActivation(bool real_first_frame, const std::string& basis,
                              const std::string& first_frame_source =
                                  std::string());
    // One hidden-load attempt for a published version (task book §10.4).
    void NoteVisualPrepare(bool ok);
    // A candidate failed or crashed before it could stay on screen.
    void NoteVisualRenderFailed();
    // Set only by a probe that actually exercised the displayed page; without
    // it visual_interaction_success stays unavailable in the timeline.
    void NoteVisualInteraction(bool ok);

    // --- Visual-first output gate ------------------------------------------
    // Read-only view for the shell: text is drawn only when textAllowed; the
    // status line replaces the answer while the gate waits.
    const VisualGateStatus& VisualGate() const { return m_GateStatus; }

    // The shell examined the completed reply and found no visual output for
    // it. Releases text and speech immediately.
    void DeclareVisualNotRequired();

    // The shell committed to one candidate for the current turn. Returns false
    // when the gate is not waiting, the turn is stale, or a candidate differs
    // from the artifact the final reply carried (the final-only boundary).
    bool NoteVisualGateCandidate(const std::string& artifact_id,
                                 const std::string& version,
                                 const std::string& turn_id,
                                 const std::string& kind);

    // Real rendered-frame evidence. `real` must be true; a backend-ready or
    // load fallback is rejected. Every fence (session, turn, artifact,
    // version) must match the candidate or the evidence is ignored.
    bool NoteVisualGateFirstFrame(bool real,
                                  const std::string& first_frame_source,
                                  const std::string& artifact_id,
                                  const std::string& version,
                                  const std::string& turn_id);

    // The shell reports whether the turn's visual surface can produce honest
    // first-frame evidence right now (window on screen, view shown). While it
    // cannot, the first-frame deadline pauses; the wall-clock ceiling and the
    // maximum pause still bound the wait, and evidence never opens the gate
    // while the window is unverifiable. Ignored outside a waiting gate or for
    // a stale turn.
    bool NoteVisualGateVisibility(bool verifiable, const std::string& reason,
                                  const std::string& turn_id);

    // Prepare/render/first-frame failure for the current candidate. The old
    // version stays on screen; text and speech are released with a single
    // deterministic note appended to both (never replacing the answer).
    void NoteVisualGateFailed(const std::string& stage,
                              const std::string& error,
                              const std::string& artifact_id =
                                  std::string(),
                              const std::string& version = std::string());

    // Screenshot/demo seam: a pinned scene installed through KLINA_SCENE_FILE
    // has no spoken answer to hand off from, so the capture run enters the
    // same Exploring phase the end of an explored answer enters. Product input
    // never calls this; the answer-driven path is EndOfSpeech above.
    void BeginExplorationForDemo();

    bool Exploring() const
    {
        return m_Presentation.phase
            == AssistantPresentationState::Phase::Exploring;
    }

    // Stable conversation id; the display lifecycle journal attaches it so a
    // visible/failed event can never be attributed to another conversation.
    const domain::SessionId& SessionId() const { return m_SessionId; }
    float ExplorationIdleSeconds() const { return m_ExplorationElapsed; }
    float ExplorationTimeoutSeconds() const { return m_ExplorationTimeout; }

    // Drains client events, polls TTS, advances timers and weights.
    void Update(float dt);

    const AssistantPresentationState& Presentation() const
    {
        return m_Presentation;
    }
    const VisualWeights& Visual() const { return m_Presentation.weights; }
    const std::string& LastSpeech() const { return m_Presentation.lastSpeech; }
    bool AudioPlaying() const { return m_Presentation.audioPlaying; }

    // How much of the spoken reply has been delivered, in [0, 1], or -1 when
    // no reply audio is playing. Scene staging reads this so explanation beats
    // advance with the voice instead of the wall clock.
    float SpeechProgress() const;

    // True while the post-reply follow-up window is open and the session is
    // waiting for another command without a wake word. The shell arms the
    // microphone on this edge and drops it when the window closes.
    bool FollowUpListening() const
    {
        return m_FollowUpOpen
            && m_Presentation.phase
                == AssistantPresentationState::Phase::Listening;
    }

    // The microphone is or is not hearing speech right now. While the user is
    // still talking the listen window does not expire, so a long command is
    // not cut off mid-sentence.
    void NoteSpeechActivity(bool speaking)
    {
        m_UserSpeaking = speaking;
    }

    // Drains the presentation event queue. The HUD can also consume the
    // activityMix/errorMix weights directly; events are for labels, logging
    // and future widgets.
    std::vector<PresentationEvent> TakePresentationEvents();

private:
    void EmitPresentationEvent(PresentationEventKind kind,
                               const std::string& text,
                               float intensity);
    void SetPhase(AssistantPresentationState::Phase phase);
    void StartListening(const std::string& utterance_id,
                        const std::string& wake_mode);
    void RejectCommand(const std::string& code,
                       const std::string& message);
    void HandleAcceptanceTimeout();
    void HandleEvent(const client::ClientEvent& event);
    // Ephemeral progress: text deltas update visibleText only. They never
    // start TTS, set lastSpeech or touch display state; the durable TurnReply
    // remains the authority for speech and scene.
    void HandleStreamEvent(const client::ClientStreamEvent& event);
    // The console and the desktop share one daemon event stream. A turn the
    // desktop did not submit (for example a command typed on the web page) is
    // adopted while idle so the hologram and voice react to it too.
    void AdoptExternalTurn(const client::ClientEvent& event);
    void BeginSynthesis(const std::string& speech);
    // Opens or skips the output gate for a completed reply. The reply text and
    // speech are already being produced in the background; only the front
    // stage is held.
    void BeginVisualGate(const std::string& speech);
    // Releases text now and speech after a short lead so the rendered text is
    // on screen before the first audio starts. `outcome` is for the timeline.
    void ReleaseVisualGate(const std::string& outcome);
    // Failure release: appends one deterministic note to text and speech and
    // restarts synthesis only when no audio has started yet.
    void FailVisualGate(const std::string& stage, const std::string& error,
                        const std::string& outcome);
    void ResetVisualGate();
    bool VisualGateFenceMatches(const std::string& artifact_id,
                                const std::string& version,
                                const std::string& turn_id) const;
    // A reply just finished: wait kFollowUpDelay, then listen for one more
    // command for kFollowUpWindow before returning to standby.
    void BeginFollowUp();
    // The reply finished and exploration is enabled with a real scene on
    // stage: keep the turn's presentation state, park in Exploring and start
    // the inactivity clock.
    void BeginExploration();
    void ClearFollowUp();
    bool BeginSpeaking();
    void FinishAudio();
    void ReturnToIdle();
    void ResetAudio();
    void RetireSynthesis();
    void PollSynthesis();
    // Records the last synthesis/playback outcome for the health snapshot.
    void NoteTtsEvidence(bool ok, std::string error);

    bool HasActiveTask() const;
    bool IsTerminal(
        AssistantPresentationState::TaskPhase phase) const;
    void UpdateWeights(float dt);

    client::IAssistantClient& m_Client;
    std::unique_ptr<voice::ISpeechSynthesizer> m_Synthesizer;
    std::unique_ptr<voice::IAudioPlayer> m_Player;

    AssistantPresentationState m_Presentation;
    TurnTimeline m_Timeline;
    // Terminal status of the turn. The timeline record is written when the
    // session actually returns to idle, so a gate release, the failure
    // speech and a real interaction observed after the terminal protocol
    // event are part of the record instead of being lost.
    std::string m_PendingFinishStatus;
    // Visual-first gate. The expected artifact id/version come from the
    // final reply's display manifest when it has one; for native scenes the
    // shell names the candidate and every later evidence must match it.
    VisualGateStatus m_GateStatus;
    std::string m_GateExpectedArtifact;
    std::string m_GateExpectedVersion;
    float m_GateElapsed = 0.0f;
    // Time the first-frame deadline spent paused because the window could not
    // be verified, and total time the gate has been waiting (the wall-clock
    // ceiling uses it). Paused time never counts toward the first-frame
    // deadline; it is bounded on its own.
    float m_GatePausedElapsed = 0.0f;
    float m_GateWallElapsed = 0.0f;
    bool m_GateVerifiable = true;
    std::string m_GateVisibilityReason;
    float m_GateSpeechLead = 0.0f;
    bool m_GateSpeechLeadPending = false;
    bool m_GateWarned = false;
    bool m_GateNoteApplied = false;
    // artifact_id|version keys already seen this turn, so a replayed stream
    // event cannot inflate artifact_version_count.
    std::set<std::string> m_PublishedVersionKeys;
    domain::SessionId m_SessionId;
    domain::TaskId m_ActiveTask;
    // Task whose TurnReply is already being synthesized or spoken. A replayed
    // event must not restart the voice answer from the beginning.
    domain::TaskId m_RepliedTask;
    std::string m_CurrentUtteranceId;
    std::string m_VoiceSessionId;
    std::string m_WakeMode;
    bool m_AsrUnavailableReported = false;
    bool m_AwaitingAcceptance = false;
    float m_AcceptanceElapsed = 0.0f;
    // Post-reply follow-up. m_FollowUpOpen turns true after the delay and
    // stays true while the session listens without a wake word.
    bool m_FollowUp = false;
    bool m_FollowUpOpen = false;
    float m_FollowUpElapsed = 0.0f;
    // A wake-up courtesy reply drops straight into listening; a substantive
    // answer first waits out kFollowUpDelay so its tail is not captured.
    float m_FollowUpDelay = 2.0f;
    float m_PhaseTime = 0.0f;
    // Post-answer exploration policy and its inactivity clock. The clock is
    // driven by Update(dt), so a caller can advance it with a virtual clock
    // instead of waiting five real minutes.
    bool m_ExplorationEnabled = false;
    bool m_SceneAvailable = false;
    float m_ExplorationTimeout = 300.0f;
    float m_ExplorationElapsed = 0.0f;
    // True while the microphone reports speech. Update() holds the listen
    // clock at zero so the window does not expire mid-command.
    bool m_UserSpeaking = false;
    std::vector<PresentationEvent> m_PresentationEvents;
    float m_ErrorPulse = 0.0f;

    // Shared state of one chunked reply synthesis. The worker fills `ready` /
    // `failed` one chunk at a time; the session plays them in order and only
    // the first chunk gates the thinking -> speaking transition. `paths` and
    // `lengths` are written before the worker starts and are immutable after.
    struct SpeechChunks
    {
        std::mutex mutex; // guards ready/failed
        std::vector<std::string> paths;
        std::vector<std::size_t> lengths; // UTF-8 byte length per chunk
        std::vector<bool> ready;
        std::vector<bool> failed;
        std::atomic<bool> cancel{false};
    };

    // Plays chunk `index`; false when the player rejects it.
    bool StartChunk(std::size_t index);
    // Called when the current clip ends. Plays the next chunk when it is
    // ready, finishes the reply when it is the last one, and returns true
    // while the next chunk is still being synthesized.
    bool AdvanceChunk();

    std::future<void> m_Synthesis;
    // Cancelled turns keep their worker here until it finishes, so starting
    // the next reply never blocks the UI thread on a stale future.
    std::vector<std::future<void>> m_RetiredSynthesis;
    bool m_SynthesisPending = false;
    std::shared_ptr<SpeechChunks> m_Speech;
    std::size_t m_CurrentChunk = 0;
    // Time the current clip has been playing, for the end-of-buffer guard and
    // the playback safety net; reset by every StartChunk.
    float m_ChunkElapsed = 0.0f;
    // Time spent waiting for a chunk that is still being synthesized.
    float m_StallElapsed = 0.0f;
    bool m_AudioReady = false;
    bool m_PlayingAudio = false;
    bool m_TerminalSeen = false;
    bool m_ReplyReady = false;
    bool m_SpeakAttempted = false;
    bool m_SpeakFailed = false;
    float m_SynthesisElapsed = 0.0f;
    float m_FallbackDuration = 3.0f;
    float m_PlaybackLimit = 15.0f;
    float m_RawLevel = 0.0f;
};

} // namespace klina::app
