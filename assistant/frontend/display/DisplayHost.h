#pragma once

#include "frontend/display/ArtifactStore.h"
#include "frontend/display/DisplayBackend.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace klina::display
{

// Result of one atomic switch. `switch_basis` is copied into the status and
// journal so "the page measured a frame" can never be confused with "the
// backend finished loading".
struct DisplayActivationResult
{
    bool ok = false;
    std::string error;
    std::string instance_id;
    std::string previous_instance_id;
    std::string switch_basis;
    std::string reason;             // why this basis was chosen
    // True only for measured evidence (page telemetry or the host rAF probe).
    bool real_first_frame = false;
    // Measurement epoch the evidence belongs to. A reactivated instance gets a
    // new epoch, so evidence collected for an earlier turn is never reused.
    std::uint64_t evidence_epoch = 0;
    double first_frame_ms = 0.0;    // meaningful only with real_first_frame
};

enum class DisplaySwitchKind
{
    Activated,   // a candidate replaced the previous version
    RolledBack,  // the new version crashed inside the stability window
    Degraded,    // no previous version was left to roll back to
    Released,    // a retired version left its stability window
};

const char* DisplaySwitchKindName(DisplaySwitchKind kind);

struct DisplaySwitchEvent
{
    DisplaySwitchKind kind = DisplaySwitchKind::Activated;
    std::string instance_id;
    std::string previous_instance_id;
    std::string artifact_id;
    std::string artifact_version;
    std::string switch_basis;
    std::string reason;
    bool real_first_frame = false;
    double first_frame_ms = 0.0;
};

// Instance lifecycle facts. Switch events say which artifact version ended up
// on stage; lifecycle events say what happened to one renderer instance.
// Keeping both lets a journal prove that every Created has a Disposed without
// turning either stream into a second state machine.
enum class DisplayLifecycleKind
{
    Created,
    Loaded,
    Activated,
    Retired,
    Paused,
    Resumed,
    Reloaded,
    Failed,
    Disposed,
};

const char* DisplayLifecycleKindName(DisplayLifecycleKind kind);

struct DisplayLifecycleEvent
{
    DisplayLifecycleKind kind = DisplayLifecycleKind::Created;
    std::string instance_id;
    std::string task_id;
    std::string artifact_id;
    std::string artifact_version;
    std::string error;
};

// Quantified display-owned resources. `artifact_bytes` counts references held
// by live instances, not unique bytes on disk: two versions of one project are
// two renderers and two references. Process RSS is deliberately not here; it
// belongs to the process-wide cycle harness and cannot be attributed to one
// host.
struct DisplayResourceUsage
{
    std::size_t instances = 0;
    std::size_t active = 0;
    std::size_t prepared = 0;
    std::size_t retired = 0;
    std::size_t foreground = 0;
    std::size_t backends = 0;
    std::uint64_t artifact_bytes = 0;
    std::size_t peak_instances = 0;
    std::uint64_t created_total = 0;
    std::uint64_t loaded_total = 0;
    std::uint64_t disposed_total = 0;
    std::uint64_t load_failed_total = 0;
    std::uint64_t failed_total = 0;
    std::uint64_t reloaded_total = 0;
    std::uint64_t context_losses_total = 0;
    std::uint64_t lifecycle_events_dropped = 0;
};

// The Display Host is the single owner of display instances. It does not
// understand Three.js scenes, SVG or KHSE: it validates the artifact, creates
// the requested backend, enforces limits and forwards lifecycle calls.
//
// One host owns at most `max_instances` live displays and at most
// `max_foreground` visible ones. Versioned delivery uses
// Prepare -> Activate -> Discard so the visible version stays up until the
// next one is ready. Show() remains the compatibility entry point: it prepares
// before it replaces anything, but it does not wait for a stability window.
class DisplayHost
{
public:
    DisplayHost(BackendRegistry& registry, ArtifactStore& store,
                DisplayLimits limits, std::string vendor_root);

    // Creates and loads one artifact as a hidden candidate. It never hides or
    // disposes the current version. On failure no instance is kept and
    // `error` names the exact reason. `native_window` is the host window
    // handle the backend attaches to (GLFWwindow* on macOS).
    //
    // When the artifact declares a turn_id and `task_id` names another turn,
    // the candidate is refused: a late publication from an older turn cannot
    // reach the stage.
    std::string Prepare(const DisplayArtifact& artifact,
                        const std::string& task_id, void* native_window,
                        DisplaySize size, std::string& error);

    // Switches the stage to a prepared candidate. The candidate must report a
    // real first frame, measured by the page (page_first_frame) or by the
    // host-injected rAF probe (host_first_frame), or at least be ready
    // (backend_ready_fallback, with the reason recorded). The previous
    // active version is hidden but kept until it has been off stage for
    // `limits.stability_seconds`; a crash inside that window rolls back.
    // Returns ok=false with `error` when the candidate is not ready yet; the
    // caller may retry on a later frame.
    DisplayActivationResult Activate(const std::string& instance_id);

    // Brings an already-loaded active instance back for a new turn without
    // loading it again (same artifact identity, new turn identity). The
    // backend starts a fresh evidence epoch and the old epoch's evidence is
    // discarded, so the new turn must measure its own first frame. The new
    // turn identity is recorded on the instance so the status journal and
    // every later evidence record name the turn they actually belong to.
    // Returns false (and leaves the instance alone) when there is no live
    // active instance to reuse or the caller supplies no turn identity; the
    // caller then reports an explicit failure.
    bool Reactivate(const std::string& instance_id,
                    const std::string& task_id,
                    std::uint64_t& evidence_epoch, std::string& error);

    // Installs or clears the host's Escape interrupt hook on a live instance.
    // The backend consults it only for a key over its own window; returning
    // true swallows the key before the page's own Escape handling. Purely a
    // host-side callback: it grants the page no capability.
    bool SetEscapeHandler(const std::string& instance_id,
                          std::function<bool()> handler);

    // Restores the version an active instance replaced, when the new version
    // never proved it painted anything (the output gate failed). The previous
    // version is kept alive for `limits.first_frame_hold_seconds` while the
    // new one is unproven, so this can still succeed after a gate timeout.
    // Returns false with a reason when there is no earlier version left.
    bool RestorePrevious(const std::string& instance_id,
                         std::string& restored_id, std::string& error);

    // Disposes a prepared candidate, a retired version, or a failed instance.
    // It refuses the currently visible version: removal of the live answer is
    // an explicit Dispose/DisposeAll decision, not a background cleanup.
    bool Discard(const std::string& instance_id);

    // Compatibility entry point: creates, loads and shows one artifact in one
    // call. It prepares the new instance first and only then replaces the old
    // one, so the renderer is never asked to load into a stage that was just
    // cleared. It does not grant the stability window; callers that want
    // atomic versioned delivery use Prepare/Activate.
    std::string Show(const DisplayArtifact& artifact, const std::string& task_id,
                     void* native_window, DisplaySize size, std::string& error);

    // Switch outcomes since the last call (activation, rollback, degradation,
    // release). The desktop writes them to its lifecycle journal.
    std::vector<DisplaySwitchEvent> TakeSwitchEvents();

    // Instance lifecycle events since the last call. The desktop drains them
    // on the same frame loop as switch events. The queue is bounded; dropped
    // events are counted (never silently discarded) so a caller that forgets
    // to drain cannot grow memory without bound.
    std::vector<DisplayLifecycleEvent> TakeLifecycleEvents();

    // Counters for live instances and cumulative lifecycle outcomes. This is
    // the host-owned half of the 100-cycle resource report.
    DisplayResourceUsage Resources() const;
    std::string ResourcesJson() const;

    bool Resize(const std::string& instance_id, DisplaySize size);
    // Routes one event to a live, visible instance. Input never reaches a
    // display that is not on screen, and never another instance's page.
    bool SendInput(const std::string& instance_id, const DisplayInput& input);
    bool SetVisible(const std::string& instance_id, bool visible);
    bool Pause(const std::string& instance_id);
    bool Resume(const std::string& instance_id);
    bool Capture(const std::string& instance_id, const std::string& png_path,
                 std::string& error);
    bool Cancel(const std::string& instance_id);
    bool Dispose(const std::string& instance_id);
    void DisposeAll();

    // Called once per frame: enforces the load timeout, notices backend crashes
    // and performs at most `max_crash_reloads` reloads.
    void Poll(double now_seconds);

    DisplayStatus Status(const std::string& instance_id) const;
    std::vector<std::string> InstanceIds() const;
    std::string StatusJson() const;

    // The resolved artifact of a live instance (used by the URL scheme handler
    // to serve only listed files). Null when the instance is gone.
    const ResolvedDisplayArtifact* ArtifactOf(
        const std::string& instance_id) const;

    bool HasForeground() const;
    std::string ForegroundId() const;

    const DisplayLimits& Limits() const { return m_Limits; }
    BackendRegistry& Registry() { return m_Registry; }

private:
    enum class Role
    {
        Active,
        Prepared,
        Retired,
    };

    struct Instance
    {
        std::string id;
        std::string task_id;
        std::string requested_backend;
        std::string fallback_reason;
        bool fallback = false;
        std::string error;
        DisplayState state = DisplayState::Created;
        std::unique_ptr<IDisplayBackend> backend;
        ResolvedDisplayArtifact resolved;
        DisplaySize size;
        double created_at = 0.0;
        double loading_since = 0.0;
        int crash_reloads = 0;
        bool visible = false;
        bool disposed = false;
        // A terminal failure is reported once; repeated Poll() calls against
        // the same failed backend must not inflate the failure count.
        bool failure_reported = false;

        Role role = Role::Prepared;
        // Stability clock. The first Poll() after activation/retirement
        // stamps the time, because Activate() has no clock of its own. The
        // desktop frame loop drives it with Poll().
        bool stability_started = false;
        double stability_since = 0.0;
        std::string switch_basis;
        std::string switch_reason;
        // Version this instance replaced. Empty for the first artifact of a
        // stage; used to report honest degradation when a rollback has no
        // previous version left to return to.
        std::string previous_id;
        bool real_first_frame = false;
        double first_frame_ms = 0.0;
        // Evidence measurement epoch this instance is currently attributed to.
        std::uint64_t evidence_epoch = 0;
        // Last context-loss count folded into the host total, so a backend
        // counter is counted once even while the instance stays alive.
        std::uint64_t context_losses_seen = 0;
    };

    Instance* Find(const std::string& id);
    const Instance* Find(const std::string& id) const;
    void EmitSwitch(DisplaySwitchKind kind, const Instance& instance,
                    const std::string& previous_id,
                    const std::string& reason);
    void EmitLifecycle(DisplayLifecycleKind kind, const Instance& instance,
                       const std::string& error = std::string());
    // Hides and retires every visible instance before `next` becomes active.
    std::string RetireActive(const std::string& next_id);
    // Attempts to bring a retired version back after the new one failed
    // inside its stability window. Returns false when none is left.
    bool RollBack(Instance& failed);
    // True when the instance's backend measured a rendered frame with content:
    // the same evidence level the output gate requires before it releases the
    // answer, so the old version is not discarded for a picture nobody proved.
    bool ProvenFirstFrame(const Instance& instance) const;
    void ReleaseRetired(double now_seconds);
    // Shows a prepared instance without the readiness gate (Show() only).
    DisplayActivationResult ActivatePrepared(const std::string& instance_id,
                                             bool require_ready);
    void TrimForPrepare();

    BackendRegistry& m_Registry;
    ArtifactStore& m_Store;
    DisplayLimits m_Limits;
    std::string m_VendorRoot;
    std::map<std::string, std::unique_ptr<Instance>> m_Instances;
    std::vector<std::string> m_Order;
    std::vector<DisplaySwitchEvent> m_SwitchEvents;
    std::vector<DisplayLifecycleEvent> m_LifecycleEvents;
    DisplayResourceUsage m_Usage;
    std::uint64_t m_NextId = 1;
};

} // namespace klina::display
