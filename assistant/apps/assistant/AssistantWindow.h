#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include "apps/assistant/InteractionSession.h"
#include "apps/assistant/perception/MicrophoneVoice.h"
#include "apps/assistant/perception/VoicePerception.h"
#include "engine/Window/Window.h"
#include "frontend/display/DisplayHost.h"
#include "frontend/hologram/HologramRenderer.h"
#include "klina/client/IAssistantClient.h"

namespace klina::hologram::detail
{
struct FixedSceneSpec;
}

namespace klina::app
{

// The look and voice the desktop should use right now. The composition root
// supplies it (assistant.json, written by the web console), so this UI layer
// stays independent of the intelligence module.
// Post-answer experience, mirrored from assistant.json's `experience` block.
// It is plain data so this UI layer does not depend on modules/intelligence.
struct ExperienceSettings
{
    // True only when the console selected exploration AND its enable switch is
    // on; every other combination means the historical standby behaviour.
    bool exploration = false;
    double inactivityTimeoutSeconds = 300.0;
    double mouseSensitivity = 0.12;
    double moveSpeed = 3.0;
    double sprintMultiplier = 2.5;
    bool invertY = false;
    bool collisionEnabled = true;
    // Console revision the desktop is applying. Echoed in the ack file.
    std::int64_t revision = 0;
    std::string postAnswerMode = "standard";
};

struct AppearanceSettings
{
    std::string voice;
    // Baked text atlas pack; empty or unknown means the default.
    std::string font;
    hologram::HologramEffects effects;
    ExperienceSettings experience;
    // Bottom-of-window reply text. Off unless the console turns it on.
    bool subtitles = false;
};

using AppearanceProvider = std::function<AppearanceSettings()>;

// Presentation shell: owns the window and renderer, the client chosen by the
// composition root, and the interaction session that turns input into turns
// and visual weights into a HologramFrame.
class AssistantWindow
{
public:
    AssistantWindow(const std::string& title,
                    std::unique_ptr<client::IAssistantClient> client,
                    std::unique_ptr<voice::ISpeechSynthesizer> synthesizer,
                    std::unique_ptr<voice::IAudioPlayer> player);
    // Out of line so Display Host types stay incomplete in this header.
    ~AssistantWindow();

    AssistantWindow(const AssistantWindow&) = delete;
    AssistantWindow& operator=(const AssistantWindow&) = delete;

    // Polled about once a second while running. A font change rebuilds the
    // renderer; a voice change only reaches the synthesizer.
    void SetAppearanceProvider(AppearanceProvider provider);

    int Run();

private:
    void PollAppearance(double now);
    // Writes desktop.json (and the tts.json aggregation) every 5 s. This is a
    // local status file, not a monitoring thread: failures are logged and
    // never affect the turn or the frame loop.
    void PollRuntimeHealth(double now);
    void UpdateTurnScene();
    // Multi-backend route: a Completed payload may carry a bounded display
    // manifest. The Display Host picks the artifact's own backend
    // (Three.js/Web, SVG/Canvas, GLB), so HTML never passes through the
    // native renderer. Runs every frame.
    void UpdateTurnDisplay();
    // Prepares one manifest as a hidden candidate. Returns false with a
    // reason when it cannot be prepared; the visible version stays up.
    bool StageDisplayArtifact(const std::string& manifest,
                              const std::string& task_id,
                              std::string& error,
                              std::string* artifact_id = nullptr,
                              std::string* version = nullptr,
                              std::string* failure_stage = nullptr);
    // Activates a prepared candidate once the backend reports readiness or a
    // real page first frame; discards a candidate that failed or timed out.
    void PollDisplayPrepared(double now);
    // Drains activation/rollback/degradation/release events into the log and
    // the display-status journal.
    void DrainDisplaySwitchEvents();
    void DrainDisplayLifecycleEvents();
    // Watches the visible instance while the output gate is closed: only a
    // page- or host-probe-measured frame from the current turn's evidence epoch
    // opens it. Backend readiness and load_fallback never do.
    void PollVisualGateEvidence();
    // Pinned-manifest mode only: registers the pinned instance as the turn's
    // candidate when the reply names exactly that artifact, and fails the gate
    // explicitly (never silently) when it cannot. It never lets the pinned
    // identity stand in for the reply's identity.
    void PollPinnedVisualGate();
    // Records a real user interaction with the current turn's display. The
    // backend counts only OS pointer/scroll events that landed on the visible
    // web view; the baseline is taken when the instance becomes this turn's
    // display, so earlier turns' input is never attributed here and merely
    // advertising controls records nothing.
    void PollVisualInteraction();
    // After an output-gate failure, restores the version the failed display
    // replaced (when the new one never proved a first frame). A failed answer
    // must leave the last valid picture up, not an unverified surface.
    void RollbackUnprovenDisplay();
    // User interrupt (Escape while thinking/speaking): releases the turn's
    // unshown candidate, returns the stage to the last picture that actually
    // rendered, then cancels the task so the gate, speech and synthesis stop.
    // It must run before the session returns to Idle, which clears the task
    // phase the ordinary failure path keys off.
    void CancelActiveTurn();
    // Host side of the Escape interrupt for a web display. A focused web view
    // receives the key itself, so its backend consults this hook before the
    // page's own Escape handling. Returns true only when a turn was cancelled.
    bool InterruptFromDisplayKey();
    void InstallEscapeInterrupt(const std::string& instance_id);
    // Adopts a restored instance as the live display: identity, evidence
    // epoch and input baseline all belong to the earlier turn it came from.
    void AdoptRestoredDisplay(const std::string& restored_id);
    void ReleaseDisplayCandidate();
    // Pinned-manifest mode (KLINA_DISPLAY_MANIFEST): the file is polled and
    // shown for preview runs, mirroring KLINA_SCENE_FILE.
    void PollDisplayManifest(double now);
    void TearDownDisplay();
    // Keeps the live display at the window's framebuffer size and notices a
    // page that asked to be dismissed or a backend that failed for good.
    void SyncDisplayGeometry();
    display::DisplaySize CurrentDisplaySize() const;
    // Publishes the window-level visual runtime facts
    // ($runtime_dir/visual-runtime-context.json). This is a local status file,
    // not a monitoring service: it is written only when the measured viewport
    // or active display changes, plus a 10 s liveness heartbeat. Failures are
    // logged and never affect the frame loop or a turn.
    // ``shutting_down`` writes the final unavailable record (app_running:false)
    // instead of a measured viewport.
    void WriteVisualRuntimeContext(bool shutting_down = false);
    // Appends one JSONL record to the runtime directory whenever the live
    // display's lifecycle state changes. The record carries the task and
    // artifact ids, so submitted / loading / visible / failed are observable
    // without trusting the model's prose.
    void WriteDisplayStatus(const display::DisplayStatus& status);
    // Native scene route: the home-device constellation is the only scene
    // the desktop draws itself. Returns false when the turn is not a device
    // command; the display route owns every other visual.
    bool BuildSceneTurn(const std::string& command, const std::string& reply,
                        const std::string& payloadJson);
    void OnKey(int key, int action);
    void OnCursorPos(double xPos, double yPos);
    void OnScroll(double yOffset);
    void OnMouseButton(int button, int action);
    void OnFocusChanged(bool focused);
    void FeedSimulatedVoice(double now);

    Window m_Window;
    std::unique_ptr<hologram::HologramRenderer> m_Renderer;
    std::unique_ptr<client::IAssistantClient> m_Client;
    std::unique_ptr<InteractionSession> m_Session;
    AppearanceProvider m_Appearance;
    std::string m_AppliedVoice;
    std::string m_AppliedFont;
    hologram::HologramEffects m_Effects;
    bool m_Subtitles = false;
    double m_NextAppearancePoll = 0.0;

    // Display Host: registry of render backends, artifact store and the live
    // instance. Empty when no artifact is on stage.
    std::unique_ptr<display::BackendRegistry> m_DisplayRegistry;
    std::unique_ptr<display::ArtifactStore> m_DisplayStore;
    std::unique_ptr<display::DisplayHost> m_DisplayHost;
    std::string m_DisplayInstance;
    // Hidden candidate being prepared or waiting for readiness.
    std::string m_DisplayPreparedInstance;
    std::string m_DisplayPreparedTurnId;
    // artifact_id|version of the prepared candidate and of the visible
    // version, so a coalesced or replayed publication is staged once.
    std::string m_DisplayPreparedKey;
    std::string m_DisplayArtifactKey;
    // Turn identity of the visible artifact: new artwork for the current turn
    // may stay on stage while the turn is still thinking; the previous turn's
    // artwork is hidden so the Thinking orb is visible.
    std::string m_DisplayArtifactTurnId;
    // Turn the visible instance is currently measuring evidence for, and the
    // measurement epoch it must report. A reused artifact is reactivated for
    // the new turn with a fresh epoch; a probe report from the previous epoch
    // is discarded by the backend and can never open this turn's gate.
    std::string m_DisplayEvidenceTurnId;
    std::uint64_t m_DisplayEvidenceEpoch = 0;
    // Gate turn whose failed new version was already rolled back once, so the
    // restore is attempted exactly once per turn.
    std::string m_DisplayRollbackTurnId;
    // Real user-input accounting for the current turn's display. The baseline
    // is the backend's input count when this instance became the turn's
    // display; one observed increase records a single interaction for the
    // turn. It is never derived from the manifest's advertised controls.
    std::uint64_t m_DisplayInputBaseline = 0;
    std::string m_DisplayInputTurnId;
    bool m_DisplayInputNoted = false;
    // Identity of the artifact shown by pinned manifest mode. A reply may only
    // open the gate when it names this exact artifact/version itself; the
    // pinned identity never substitutes for the reply's own identity.
    std::string m_DisplayPinnedArtifactId;
    std::string m_DisplayPinnedVersion;
    // Turn identity the current instance (or its dismissal) belongs to, so a
    // dismissed or failed artifact is not shown again for the same reply.
    std::string m_DisplayKey;
    // Last non-nil turn id, latched so the display key does not change when
    // the session clears activeTurn at the end of the turn. Without the latch
    // the identical artifact was shown a second time after speech finished,
    // and each Show() disposes the old native view first, which flashed.
    std::string m_DisplayTurnId;
    // A new turn hides the previous artwork so the Thinking orb is actually
    // visible instead of a finished answer covering the whole stage. The
    // instance is kept, not disposed: a failed or cancelled turn restores it.
    bool m_DisplayHiddenForTurn = false;
    // Pinned manifest for capture runs; empty in product mode.
    std::string m_DisplayManifestPath;
    std::filesystem::file_time_type m_DisplayManifestTime{};
    double m_NextDisplayPoll = 0.0;
    display::DisplaySize m_DisplaySize;
    // Runtime context writer state. context_id is stable for this process;
    // revision advances only on a real viewport/display measurement, while the
    // heartbeat advances on its own 10 s cadence.
    std::string m_RuntimeContextId;
    std::uint64_t m_RuntimeContextRevision = 0;
    double m_RuntimeContextMeasuredAt = 0.0;
    double m_RuntimeContextHeartbeatAt = 0.0;
    double m_NextRuntimeContextHeartbeat = 0.0;
    bool m_RuntimeContextWritten = false;
    int m_RuntimeViewportWidth = 0;
    int m_RuntimeViewportHeight = 0;
    double m_RuntimeViewportDpr = 0.0;
    std::string m_RuntimeViewportSource;
    std::string m_RuntimeDisplayIdentity;
    // One warning per turn instead of one per frame.
    bool m_DisplayWarned = false;
    // Deduplicates the lifecycle journal: identical instance/state/error
    // tuples are not appended every frame.
    std::string m_DisplayStatusSignature;
    // Optional OS-level capture of the web display (the GL screenshot cannot
    // see a WKWebView surface). KLINA_DISPLAY_CAPTURE / _AT.
    std::string m_DisplayCapturePath;
    float m_DisplayCaptureAt = 2.0f;
    bool m_DisplayCaptureDone = false;
    // Fixed scene for this turn (home devices / weather). The renderer draws
    // it; this only carries the facts read from the tool audit, and the
    // per-frame mix/clock the renderer stages it with.
    std::unique_ptr<hologram::detail::FixedSceneSpec> m_FixedScene;
    bool m_HasFixed = false;
    // Command + reply + payload the current scene was built for; empty while
    // none is active.
    std::string m_SceneKey;
    bool m_HasScene = false;
    // Wall clock at which the current scene was pinned, so the document's
    // animation timeline starts at t=0 for every turn.
    double m_SceneStart = 0.0;
    // Smoothed 0..1: how far the main orb has travelled to its corner beside
    // a Focus scene. Smoothed here so every scene transition shares one eased
    // motion; the renderer only stages it.
    float m_OrbDock = 0.0f;

    // Pointer sampling. Only movement above a noise floor counts as activity,
    // so a resting mouse cannot keep the scene alive forever.
    double m_LastCursorX = 0.0;
    double m_LastCursorY = 0.0;

    // Offline voice front end. It is opt-in (KLINA_VOICE_SIM); with no
    // capture device the keyboard path is always available unchanged.
    std::unique_ptr<SimulatedVoiceRecognizer> m_VoiceRecognizer;
    std::unique_ptr<VoicePerception> m_Voice;
    std::unique_ptr<MicrophoneVoice> m_Microphone;
    bool m_VoiceSim = false;
    bool m_VoiceWoke = false;
    bool m_MicAutoArm = false;
    bool m_MicAutoArmed = false;
    // Set once the speech helper reports its audio device ready; arming
    // earlier would be lost before the helper can listen.
    bool m_MicReady = false;
    // The post-reply window arms the microphone once, without a wake word.
    bool m_FollowUpArmed = false;
    int m_VoiceCommandFrames = 0;
    int m_VoiceSilenceFrames = 0;

    double m_PreviousTime = 0.0;
    double m_NextHealthWrite = 0.0;
    double m_HealthStartedMs = 0.0;
    bool m_HealthWriteWarned = false;
    std::string m_CapturePath;
    float m_CaptureAt = 2.0f;
    bool m_CaptureDone = false;
    bool m_QuitAfterCapture = false;
    // Offline frame sequence for promo/regression footage. Opt-in through
    // KLINA_CAPTURE_DIR; writes one BMP per interval plus times.csv so the
    // sequence can be re-timed exactly.
    std::string m_CaptureDir;
    float m_CaptureInterval = 1.0f / 30.0f;
    double m_NextCaptureAt = 0.0;
    int m_CaptureIndex = 0;
    std::ofstream m_CaptureTimes;
    std::string m_ForcedState;
    bool m_AutoDemo = false;
    bool m_AutoWoke = false;
    bool m_AutoSubmitted = false;
    float m_AutoExitAfter = 0.0f;
};

} // namespace klina::app
