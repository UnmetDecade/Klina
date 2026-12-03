#include "frontend/display/DisplayHost.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <sstream>

#include "klina/common/Log.h"

namespace klina::display
{
namespace
{

double SteadySeconds()
{
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Leading integer of a version string ("2.0" -> 2). -1 when the publisher
// did not use a numeric version; such versions are never compared, so legacy
// manifests keep working.
int MajorVersion(const std::string& version)
{
    if (version.empty() || !std::isdigit(static_cast<unsigned char>(
                               version.front())))
    {
        return -1;
    }
    int value = 0;
    for (const char ch : version)
    {
        if (!std::isdigit(static_cast<unsigned char>(ch)))
        {
            break;
        }
        value = value * 10 + (ch - '0');
        if (value > 100000)
        {
            return 100000;
        }
    }
    return value;
}

} // namespace

const char* DisplaySwitchKindName(DisplaySwitchKind kind)
{
    switch (kind)
    {
    case DisplaySwitchKind::Activated: return "activated";
    case DisplaySwitchKind::RolledBack: return "rolled_back";
    case DisplaySwitchKind::Degraded: return "degraded";
    case DisplaySwitchKind::Released: return "released";
    }
    return "degraded";
}

const char* DisplayLifecycleKindName(DisplayLifecycleKind kind)
{
    switch (kind)
    {
    case DisplayLifecycleKind::Created: return "created";
    case DisplayLifecycleKind::Loaded: return "loaded";
    case DisplayLifecycleKind::Activated: return "activated";
    case DisplayLifecycleKind::Retired: return "retired";
    case DisplayLifecycleKind::Paused: return "paused";
    case DisplayLifecycleKind::Resumed: return "resumed";
    case DisplayLifecycleKind::Reloaded: return "reloaded";
    case DisplayLifecycleKind::Failed: return "failed";
    case DisplayLifecycleKind::Disposed: return "disposed";
    }
    return "failed";
}

DisplayHost::DisplayHost(BackendRegistry& registry, ArtifactStore& store,
                         DisplayLimits limits, std::string vendor_root)
    : m_Registry(registry)
    , m_Store(store)
    , m_Limits(limits)
    , m_VendorRoot(std::move(vendor_root))
{
}

void DisplayHost::TrimForPrepare()
{
    // A finished candidate and a version whose stability window is over are
    // both disposable. The visible version never is.
    while (m_Instances.size() >= m_Limits.max_instances)
    {
        bool trimmed = false;
        for (const std::string& id : m_Order)
        {
            Instance* instance = Find(id);
            if (instance != nullptr && instance->role == Role::Prepared)
            {
                Dispose(id);
                trimmed = true;
                break;
            }
        }
        if (trimmed)
        {
            continue;
        }
        for (const std::string& id : m_Order)
        {
            Instance* instance = Find(id);
            if (instance != nullptr && instance->role == Role::Retired)
            {
                Dispose(id);
                trimmed = true;
                break;
            }
        }
        if (!trimmed)
        {
            break;
        }
    }
}

std::string DisplayHost::Prepare(const DisplayArtifact& artifact,
                                 const std::string& task_id,
                                 void* native_window, DisplaySize size,
                                 std::string& error)
{
    if (m_Limits.max_instances == 0)
    {
        error = "display instances are disabled on this host";
        return std::string();
    }
    // Publishing and displaying both enforce the current turn. A late
    // publication from an older turn is refused by identity, not by timing.
    if (!artifact.turn_id.empty() && !task_id.empty()
        && task_id != "pinned" && artifact.turn_id != task_id)
    {
        error = "artifact belongs to turn " + artifact.turn_id
            + ", not the active turn " + task_id;
        return std::string();
    }
    const int candidate_version = MajorVersion(artifact.version);
    if (candidate_version >= 0)
    {
        for (const std::string& id : m_Order)
        {
            const Instance* active = Find(id);
            if (active == nullptr || active->role != Role::Active)
            {
                continue;
            }
            const int active_version =
                MajorVersion(active->resolved.artifact.version);
            if (active_version >= 0 && candidate_version < active_version)
            {
                error = "stale artifact version " + artifact.version
                    + "; " + active->resolved.artifact.version
                    + " is already active";
                return std::string();
            }
        }
    }
    TrimForPrepare();
    if (m_Instances.size() >= m_Limits.max_instances)
    {
        error = "display instance limit reached";
        return std::string();
    }

    // Selection is by declared capability, not by name. The requested backend
    // wins when it exists and declares this artifact kind; a missing backend
    // may fall back only to one that declares the same kind.
    const BackendSelection selection =
        m_Registry.Select(artifact.backend, artifact.kind);
    if (selection.id.empty())
    {
        ++m_Usage.load_failed_total;
        error = selection.error;
        return std::string();
    }
    std::unique_ptr<IDisplayBackend> backend = m_Registry.Create(selection.id);
    if (backend == nullptr)
    {
        ++m_Usage.load_failed_total;
        error = "display backend '" + selection.id + "' could not be created";
        return std::string();
    }

    ResolvedDisplayArtifact resolved;
    std::string resolve_error;
    if (!m_Store.Resolve(artifact, resolved, resolve_error))
    {
        ++m_Usage.load_failed_total;
        error = resolve_error;
        return std::string();
    }

    auto instance = std::make_unique<Instance>();
    std::ostringstream id;
    id << "disp-" << m_NextId++;
    instance->id = id.str();
    instance->task_id = task_id;
    instance->requested_backend = artifact.backend;
    instance->fallback = selection.fallback;
    instance->fallback_reason = selection.reason;
    instance->resolved = std::move(resolved);
    instance->size = size;
    instance->created_at = SteadySeconds();
    instance->loading_since = instance->created_at;
    instance->state = DisplayState::Created;
    instance->role = Role::Prepared;
    instance->backend = std::move(backend);

    DisplayContext context;
    context.native_window = native_window;
    context.size = size;
    context.instance_id = instance->id;
    context.task_id = task_id;
    context.artifact_root = instance->resolved.root;
    context.verified_files = instance->resolved.files;
    context.vendor_root = m_VendorRoot;
    context.log = [](const std::string&) {};

    std::string backend_error;
    if (!instance->backend->Create(context, backend_error))
    {
        ++m_Usage.load_failed_total;
        error = "display backend create failed: " + backend_error;
        instance->backend->Dispose();
        return std::string();
    }
    instance->state = DisplayState::Loading;
    if (!instance->backend->Load(instance->resolved.artifact, backend_error))
    {
        ++m_Usage.load_failed_total;
        error = "display backend load failed: " + backend_error;
        instance->backend->Dispose();
        return std::string();
    }
    // The candidate is loaded off screen. The visible version keeps the
    // stage, its input and its focus until Activate().
    instance->backend->SetVisible(false);
    instance->visible = false;
    // A web page navigates asynchronously: Load() only starts the navigation.
    // Keep the instance in Loading until the backend reports a painted page,
    // so Poll()'s load timeout covers a page that never finishes instead of
    // declaring success the moment the request was queued.
    instance->state = instance->backend->Status().state == "loading"
        ? DisplayState::Loading
        : DisplayState::Ready;

    const std::string instance_id = instance->id;
    m_Instances.emplace(instance_id, std::move(instance));
    m_Order.push_back(instance_id);
    ++m_Usage.created_total;
    ++m_Usage.loaded_total;
    m_Usage.peak_instances =
        std::max(m_Usage.peak_instances, m_Instances.size());
    EmitLifecycle(DisplayLifecycleKind::Created, *Find(instance_id));
    EmitLifecycle(DisplayLifecycleKind::Loaded, *Find(instance_id));
    return instance_id;
}

std::string DisplayHost::RetireActive(const std::string& next_id)
{
    std::string previous;
    for (const std::string& id : m_Order)
    {
        Instance* instance = Find(id);
        if (instance == nullptr || instance->id == next_id
            || instance->role != Role::Active)
        {
            continue;
        }
        if (instance->backend != nullptr)
        {
            instance->backend->SetVisible(false);
        }
        instance->visible = false;
        instance->role = Role::Retired;
        instance->state = DisplayState::Paused;
        instance->stability_started = false;
        instance->stability_since = 0.0;
        EmitLifecycle(DisplayLifecycleKind::Retired, *instance);
        if (previous.empty())
        {
            previous = instance->id;
        }
    }
    return previous;
}

DisplayActivationResult DisplayHost::ActivatePrepared(
    const std::string& instance_id, bool require_ready)
{
    DisplayActivationResult result;
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        result.error = "display candidate does not exist";
        return result;
    }
    if (instance->role == Role::Active && instance->visible)
    {
        // An idempotent activation keeps the existing verdict.
        result.ok = true;
        result.instance_id = instance->id;
        result.switch_basis = instance->switch_basis;
        result.reason = instance->switch_reason;
        result.real_first_frame = instance->real_first_frame;
        result.first_frame_ms = instance->first_frame_ms;
        result.evidence_epoch = instance->evidence_epoch;
        return result;
    }
    if (instance->role == Role::Retired)
    {
        result.error = "display candidate was already replaced";
        return result;
    }

    const DisplayStatus status = instance->backend->Status();
    // A real first frame is either measured by the page itself or by the
    // host-injected requestAnimationFrame probe. Both prove a rendered frame;
    // backend readiness and load_fallback prove neither.
    // Rendered frame counters alone do not prove the surface was painted: a
    // blank page still schedules requestAnimationFrame. The snapshot check is
    // part of the evidence, exactly as it is in Poll(), so an unverified
    // frame activates through the readiness fallback and is upgraded only
    // when content verification arrives.
    const bool page_measured =
        status.first_frame_source == "page" && status.frames > 0
        && status.content_verified;
    const bool host_measured =
        status.first_frame_source == "host_raf" && status.frames > 0
        && status.content_verified;
    const bool measured_first = page_measured || host_measured;
    const bool ready = status.state == "ready" || status.state == "visible"
        || instance->state == DisplayState::Ready
        || instance->state == DisplayState::Visible;
    if (require_ready && !measured_first && !ready)
    {
        result.error = "display candidate is not ready (state="
            + (status.state.empty() ? std::string("unknown") : status.state)
            + ")";
        return result;
    }

    if (measured_first)
    {
        result.switch_basis =
            page_measured ? "page_first_frame" : "host_first_frame";
        result.reason = (page_measured ? "page" : "host probe")
            + std::string(" reported ") + std::to_string(status.frames)
            + " rendered frame(s)";
        result.real_first_frame = true;
        result.first_frame_ms = status.first_frame_ms;
        result.evidence_epoch = status.evidence_epoch;
    }
    else if (require_ready)
    {
        result.switch_basis = "backend_ready_fallback";
        if (status.first_frame_source == "load_fallback")
        {
            result.reason = "page first-frame telemetry unavailable "
                "(load_fallback); activated on backend readiness";
        }
        else if (status.frames == 0)
        {
            result.reason = "page reported no rendered frames; activated "
                "on backend readiness";
        }
        else
        {
            result.reason = "page first-frame telemetry unavailable; "
                "activated on backend readiness";
        }
    }
    else
    {
        // Compatibility Show(): it does not wait for readiness. This is never
        // reported as a real first frame.
        result.switch_basis = "immediate_show";
        result.reason = "compatibility Show() activated after load request";
    }

    const std::string previous = RetireActive(instance->id);
    instance->previous_id = previous;
    instance->role = Role::Active;
    instance->backend->SetVisible(true);
    instance->visible = true;
    instance->state = status.state == "loading" ? DisplayState::Loading
                                                : DisplayState::Visible;
    instance->switch_basis = result.switch_basis;
    instance->switch_reason = result.reason;
    instance->real_first_frame = result.real_first_frame;
    instance->first_frame_ms = result.first_frame_ms;
    instance->evidence_epoch = status.evidence_epoch;
    instance->stability_started = false;
    instance->stability_since = 0.0;

    result.ok = true;
    result.instance_id = instance->id;
    result.previous_instance_id = previous;
    EmitSwitch(DisplaySwitchKind::Activated, *instance, previous,
               result.reason);
    EmitLifecycle(DisplayLifecycleKind::Activated, *instance);
    return result;
}

DisplayActivationResult DisplayHost::Activate(const std::string& instance_id)
{
    return ActivatePrepared(instance_id, true);
}

bool DisplayHost::Reactivate(const std::string& instance_id,
                             const std::string& task_id,
                             std::uint64_t& evidence_epoch,
                             std::string& error)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        error = "display instance is not live";
        return false;
    }
    if (instance->role != Role::Active)
    {
        // A prepared candidate is activated through Activate(); a retired
        // version belongs to an older turn and must not be brought back as
        // fresh evidence for a new one.
        error = "only the active display version can be reused";
        return false;
    }
    if (task_id.empty())
    {
        // Evidence must name the turn it was measured for; an unnamed reuse
        // would leave the journal attributing this epoch to the old turn.
        error = "reactivation needs the new turn identity";
        return false;
    }
    // Start the new measurement epoch before the view is shown. The web
    // backend arms its probe from SetVisible, so it then arms it for this new
    // epoch; when it is already visible, BeginEvidenceEpoch arms it directly
    // and the second arm request is a no-op in the page.
    const std::uint64_t epoch = instance->backend->BeginEvidenceEpoch();
    if (epoch == 0)
    {
        // The backend cannot delimit a new measurement. Reusing its old
        // evidence would let the previous turn's frame open this one's gate,
        // so the reactivation fails explicitly and the picture is untouched.
        error = "same artifact reused in a new turn, but the backend cannot "
                "start a fresh evidence epoch";
        return false;
    }
    // The instance now belongs to the new turn: every record written from
    // here on (journal, status, later evidence polls) names that turn.
    instance->task_id = task_id;
    // Same instance, same loaded resources: no new WebView and no reload.
    instance->backend->SetVisible(true);
    instance->visible = true;
    instance->state = DisplayState::Visible;
    instance->real_first_frame = false;
    instance->first_frame_ms = 0.0;
    instance->switch_basis = "reactivate";
    instance->switch_reason =
        "same artifact reused in a new turn; awaiting a fresh first frame";
    instance->evidence_epoch = epoch;
    evidence_epoch = instance->evidence_epoch;
    LOG_INFO("Display: reactivated " << instance->id
             << " for a new turn (evidence epoch " << evidence_epoch << ")");
    return true;
}

bool DisplayHost::SetEscapeHandler(const std::string& instance_id,
                                   std::function<bool()> handler)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        return false;
    }
    instance->backend->SetEscapeHandler(std::move(handler));
    return true;
}

std::string DisplayHost::Show(const DisplayArtifact& artifact,
                              const std::string& task_id, void* native_window,
                              DisplaySize size, std::string& error)
{
    // Compatibility path: prepare first, replace second. The previous answer
    // is never disposed before the next artifact has loaded, even here.
    const std::string candidate =
        Prepare(artifact, task_id, native_window, size, error);
    if (candidate.empty())
    {
        return std::string();
    }
    const DisplayActivationResult activation =
        ActivatePrepared(candidate, false);
    if (!activation.ok)
    {
        error = activation.error;
        Dispose(candidate);
        return std::string();
    }
    // Show() promises one live instance: release the replaced version without
    // the progressive stability window.
    for (const std::string& id : InstanceIds())
    {
        if (id != candidate)
        {
            Dispose(id);
        }
    }
    return candidate;
}

bool DisplayHost::Discard(const std::string& instance_id)
{
    const Instance* instance = Find(instance_id);
    if (instance == nullptr)
    {
        return false;
    }
    if (instance->role == Role::Active && instance->visible)
    {
        // The visible answer is removed by Dispose()/DisposeAll(), which is
        // an explicit desktop decision; background cleanup must not do it.
        return false;
    }
    return Dispose(instance_id);
}

std::vector<DisplaySwitchEvent> DisplayHost::TakeSwitchEvents()
{
    std::vector<DisplaySwitchEvent> events;
    events.swap(m_SwitchEvents);
    return events;
}

void DisplayHost::EmitSwitch(DisplaySwitchKind kind, const Instance& instance,
                             const std::string& previous_id,
                             const std::string& reason)
{
    DisplaySwitchEvent event;
    event.kind = kind;
    event.instance_id = instance.id;
    event.previous_instance_id = previous_id;
    event.artifact_id = instance.resolved.artifact.artifact_id;
    event.artifact_version = instance.resolved.artifact.version;
    event.switch_basis = instance.switch_basis;
    event.reason = reason;
    event.real_first_frame = instance.real_first_frame;
    event.first_frame_ms = instance.first_frame_ms;
    m_SwitchEvents.push_back(std::move(event));
}

void DisplayHost::EmitLifecycle(DisplayLifecycleKind kind,
                                const Instance& instance,
                                const std::string& error)
{
    // 512 events cover far more than one frame's transitions. If a caller
    // never drains, the oldest events are dropped and the loss is counted;
    // the queue must not become an unbounded leak.
    constexpr std::size_t kMaxQueuedLifecycleEvents = 512;
    if (m_LifecycleEvents.size() >= kMaxQueuedLifecycleEvents)
    {
        m_LifecycleEvents.erase(m_LifecycleEvents.begin());
        ++m_Usage.lifecycle_events_dropped;
    }
    DisplayLifecycleEvent event;
    event.kind = kind;
    event.instance_id = instance.id;
    event.task_id = instance.task_id;
    event.artifact_id = instance.resolved.artifact.artifact_id;
    event.artifact_version = instance.resolved.artifact.version;
    event.error = error;
    m_LifecycleEvents.push_back(std::move(event));
}

std::vector<DisplayLifecycleEvent> DisplayHost::TakeLifecycleEvents()
{
    std::vector<DisplayLifecycleEvent> events;
    events.swap(m_LifecycleEvents);
    return events;
}

DisplayResourceUsage DisplayHost::Resources() const
{
    DisplayResourceUsage usage = m_Usage;
    usage.instances = m_Instances.size();
    usage.active = 0;
    usage.prepared = 0;
    usage.retired = 0;
    usage.foreground = 0;
    usage.backends = 0;
    usage.artifact_bytes = 0;
    for (const auto& entry : m_Instances)
    {
        const Instance& instance = *entry.second;
        if (instance.backend != nullptr)
        {
            ++usage.backends;
        }
        switch (instance.role)
        {
        case Role::Active: ++usage.active; break;
        case Role::Prepared: ++usage.prepared; break;
        case Role::Retired: ++usage.retired; break;
        }
        if (instance.visible)
        {
            ++usage.foreground;
        }
        for (const DisplayArtifactFile& file :
             instance.resolved.artifact.files)
        {
            usage.artifact_bytes += file.bytes;
        }
    }
    return usage;
}

std::string DisplayHost::ResourcesJson() const
{
    const DisplayResourceUsage usage = Resources();
    std::ostringstream out;
    out << "{\"instances\":" << usage.instances
        << ",\"active\":" << usage.active
        << ",\"prepared\":" << usage.prepared
        << ",\"retired\":" << usage.retired
        << ",\"foreground\":" << usage.foreground
        << ",\"backends\":" << usage.backends
        << ",\"artifact_bytes\":" << usage.artifact_bytes
        << ",\"peak_instances\":" << usage.peak_instances
        << ",\"created_total\":" << usage.created_total
        << ",\"loaded_total\":" << usage.loaded_total
        << ",\"disposed_total\":" << usage.disposed_total
        << ",\"load_failed_total\":" << usage.load_failed_total
        << ",\"failed_total\":" << usage.failed_total
        << ",\"reloaded_total\":" << usage.reloaded_total
        << ",\"context_losses_total\":" << usage.context_losses_total
        << ",\"lifecycle_events_dropped\":"
        << usage.lifecycle_events_dropped
        << ",\"gpu_context\":null}";
    return out.str();
}

DisplayHost::Instance* DisplayHost::Find(const std::string& id)
{
    const auto found = m_Instances.find(id);
    return found == m_Instances.end() ? nullptr : found->second.get();
}

const DisplayHost::Instance* DisplayHost::Find(const std::string& id) const
{
    const auto found = m_Instances.find(id);
    return found == m_Instances.end() ? nullptr : found->second.get();
}

bool DisplayHost::Resize(const std::string& instance_id, DisplaySize size)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        return false;
    }
    instance->size = size;
    instance->backend->Resize(size);
    return true;
}

bool DisplayHost::SendInput(const std::string& instance_id,
                            const DisplayInput& input)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed || !instance->visible)
    {
        return false;
    }
    return instance->backend->Input(input);
}

bool DisplayHost::SetVisible(const std::string& instance_id, bool visible)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        return false;
    }
    instance->backend->SetVisible(visible);
    instance->visible = visible;
    instance->state = visible ? DisplayState::Visible : DisplayState::Paused;
    return true;
}

bool DisplayHost::Pause(const std::string& instance_id)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        return false;
    }
    instance->backend->Pause();
    instance->state = DisplayState::Paused;
    EmitLifecycle(DisplayLifecycleKind::Paused, *instance);
    return true;
}

bool DisplayHost::Resume(const std::string& instance_id)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        return false;
    }
    instance->backend->Resume();
    instance->state = instance->visible ? DisplayState::Visible
                                        : DisplayState::Ready;
    EmitLifecycle(DisplayLifecycleKind::Resumed, *instance);
    return true;
}

bool DisplayHost::Capture(const std::string& instance_id,
                          const std::string& png_path, std::string& error)
{
    const Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr
        || instance->disposed)
    {
        error = "display instance does not exist";
        return false;
    }
    if (instance->backend->Status().state == "disposed")
    {
        error = "display instance was disposed";
        return false;
    }
    return instance->backend->Capture(png_path, error);
}

bool DisplayHost::Cancel(const std::string& instance_id)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr)
    {
        return false;
    }
    instance->backend->Cancel();
    instance->state = DisplayState::Cancelled;
    return true;
}

bool DisplayHost::Dispose(const std::string& instance_id)
{
    Instance* instance = Find(instance_id);
    if (instance == nullptr)
    {
        return false;
    }
    instance->state = DisplayState::Disposing;
    if (instance->backend != nullptr)
    {
        instance->backend->Dispose();
    }
    instance->disposed = true;
    instance->state = DisplayState::Disposed;
    EmitLifecycle(DisplayLifecycleKind::Disposed, *instance);
    ++m_Usage.disposed_total;
    m_Instances.erase(instance_id);
    m_Order.erase(std::remove(m_Order.begin(), m_Order.end(), instance_id),
                  m_Order.end());
    return true;
}

void DisplayHost::DisposeAll()
{
    const std::vector<std::string> ids = InstanceIds();
    for (const std::string& id : ids)
    {
        Dispose(id);
    }
}

void DisplayHost::Poll(double now_seconds)
{
    // Stamp the stability clock of every instance that just changed roles.
    // Activate() has no clock argument, so the first frame after it starts
    // the window. The desktop already calls Poll() every frame.
    {
        const std::vector<std::string> ids = InstanceIds();
        for (const std::string& id : ids)
        {
            Instance* instance = Find(id);
            if (instance == nullptr || instance->role == Role::Prepared
                || instance->stability_started)
            {
                continue;
            }
            instance->stability_started = true;
            instance->stability_since = now_seconds;
        }
    }

    // A version that fails inside its stability window is rolled back before
    // the normal crash reload path can turn it into a "recovered" display.
    {
        const std::vector<std::string> ids = InstanceIds();
        for (const std::string& id : ids)
        {
            Instance* instance = Find(id);
            if (instance == nullptr || instance->backend == nullptr
                || instance->role != Role::Active)
            {
                continue;
            }
            const DisplayStatus status = instance->backend->Status();
            const bool failed = status.state == "crashed"
                || status.state == "failed" || status.state == "cancelled";
            if (!failed || !instance->stability_started
                || now_seconds - instance->stability_since
                    >= m_Limits.stability_seconds)
            {
                continue;
            }
            const std::string previous = instance->previous_id;
            const std::string failure = status.state + ": " + status.error;
            if (RollBack(*instance))
            {
                continue;
            }
            if (!previous.empty())
            {
                // The old version is already gone: say so instead of
                // pretending a rollback succeeded.
                EmitSwitch(DisplaySwitchKind::Degraded, *instance, previous,
                           "new version failed inside the stability window "
                           "and the previous version was already released ("
                           + failure + ")");
            }
        }
    }

    ReleaseRetired(now_seconds);

    const std::vector<std::string> ids = InstanceIds();
    for (const std::string& id : ids)
    {
        Instance* instance = Find(id);
        if (instance == nullptr || instance->backend == nullptr
            || instance->role == Role::Retired)
        {
            continue;
        }
        DisplayStatus status = instance->backend->Status();
        // Fold newly observed context losses into the host total exactly once.
        // A backend counter is monotonic while the instance lives; the delta
        // survives even after the instance is disposed.
        if (status.context_losses > instance->context_losses_seen)
        {
            m_Usage.context_losses_total +=
                status.context_losses - instance->context_losses_seen;
            instance->context_losses_seen = status.context_losses;
        }
        // Activate() records the verdict measured at switch time. When the
        // page had not painted yet, that verdict is the readiness fallback,
        // but the page/host probe may measure a real frame a few frames
        // later. Refresh the instance verdict only for evidence that belongs
        // to this instance's current epoch: a late frame from an earlier turn
        // or from a reactivated version carries another epoch and must never
        // upgrade this version's status.
        if (instance->role == Role::Active
            && status.evidence_epoch == instance->evidence_epoch
            && status.state != "crashed" && status.state != "failed")
        {
            const bool page_measured =
                status.first_frame_source == "page" && status.frames > 0;
            const bool host_measured =
                status.first_frame_source == "host_raf" && status.frames > 0;
            const bool native_measured =
                status.first_frame_source == "native_gl_swap";
            const bool proven = native_measured
                || ((page_measured || host_measured)
                    && status.content_verified);
            if (proven && !instance->real_first_frame)
            {
                instance->real_first_frame = true;
                instance->first_frame_ms = status.first_frame_ms;
            }
        }
        if (instance->state == DisplayState::Loading
            && status.state != "failed" && status.state != "cancelled")
        {
            if (status.state == "visible" || status.state == "ready")
            {
                instance->state = status.state == "visible"
                    ? DisplayState::Visible
                    : DisplayState::Ready;
                instance->visible = status.state == "visible";
            }
            else
            {
                // The load clock is host-local (steady seconds), not the
                // caller's clock: the desktop passes GLFW time and the check
                // tool passes its own, and neither shares an epoch with the
                // moment the instance was created.
                const double started = instance->loading_since == 0.0
                    ? SteadySeconds()
                    : instance->loading_since;
                if (SteadySeconds() - started
                    > m_Limits.load_timeout_seconds)
                {
                    instance->backend->Cancel();
                    instance->backend->SetVisible(false);
                    instance->state = DisplayState::Failed;
                    instance->error = "display load timed out";
                    if (!instance->failure_reported)
                    {
                        instance->failure_reported = true;
                        ++m_Usage.failed_total;
                        EmitLifecycle(DisplayLifecycleKind::Failed,
                                      *instance, instance->error);
                    }
                    continue;
                }
            }
        }
        if (status.state == "crashed")
        {
            if (instance->crash_reloads < m_Limits.max_crash_reloads)
            {
                ++instance->crash_reloads;
                instance->error.clear();
                std::string reload_error;
                instance->state = DisplayState::Loading;
                if (!instance->backend->Load(instance->resolved.artifact,
                                             reload_error))
                {
                    instance->state = DisplayState::Failed;
                    instance->error = "display reload failed: "
                        + reload_error;
                    if (!instance->failure_reported)
                    {
                        instance->failure_reported = true;
                        ++m_Usage.failed_total;
                        EmitLifecycle(DisplayLifecycleKind::Failed,
                                      *instance, instance->error);
                    }
                }
                else
                {
                    instance->backend->SetVisible(instance->visible);
                    instance->state = DisplayState::Visible;
                    ++m_Usage.reloaded_total;
                    EmitLifecycle(DisplayLifecycleKind::Reloaded, *instance);
                }
            }
            else
            {
                instance->state = DisplayState::Crashed;
                instance->error = "display backend crashed twice";
                if (!instance->failure_reported)
                {
                    instance->failure_reported = true;
                    ++m_Usage.failed_total;
                    EmitLifecycle(DisplayLifecycleKind::Failed, *instance,
                                  instance->error);
                }
            }
        }
        else if (status.state == "failed" && instance->state
                 != DisplayState::Failed)
        {
            instance->state = DisplayState::Failed;
            instance->error = status.error;
            if (!instance->failure_reported)
            {
                instance->failure_reported = true;
                ++m_Usage.failed_total;
                EmitLifecycle(DisplayLifecycleKind::Failed, *instance,
                              instance->error);
            }
        }
    }
}

bool DisplayHost::ProvenFirstFrame(const Instance& instance) const
{
    if (instance.backend == nullptr)
    {
        return false;
    }
    const DisplayStatus status = instance.backend->Status();
    // The native renderer reports its own swap; the web backend additionally
    // proves that the snapshot contained paint, not just a scheduled frame.
    if (status.first_frame_source == "native_gl_swap")
    {
        return true;
    }
    return (status.first_frame_source == "page"
            || status.first_frame_source == "host_raf")
        && status.content_verified;
}

bool DisplayHost::RestorePrevious(const std::string& instance_id,
                                  std::string& restored_id,
                                  std::string& error)
{
    Instance* active = Find(instance_id);
    if (active == nullptr || active->backend == nullptr
        || active->role != Role::Active)
    {
        error = "no active display to roll back";
        return false;
    }
    const std::string previous_id = active->previous_id;
    Instance* previous = previous_id.empty() ? nullptr : Find(previous_id);
    if (previous == nullptr || previous->role != Role::Retired
        || previous->disposed || previous->backend == nullptr)
    {
        error = "the previous version is no longer available";
        return false;
    }
    const std::string failed_id = active->id;
    previous->role = Role::Active;
    previous->backend->SetVisible(true);
    previous->visible = true;
    previous->state = DisplayState::Visible;
    previous->previous_id.clear();
    previous->stability_started = false;
    previous->stability_since = 0.0;
    EmitSwitch(DisplaySwitchKind::RolledBack, *previous, failed_id,
               "new version never proved a first frame; previous version "
               "restored");
    Dispose(failed_id);
    restored_id = previous->id;
    return true;
}

bool DisplayHost::RollBack(Instance& failed)
{
    // Newest retired version first; it replaced the one now failing.
    std::string previous_id;
    for (auto it = m_Order.rbegin(); it != m_Order.rend(); ++it)
    {
        Instance* candidate = Find(*it);
        if (candidate != nullptr && candidate->role == Role::Retired
            && !candidate->disposed && candidate->backend != nullptr)
        {
            previous_id = candidate->id;
            break;
        }
    }
    if (previous_id.empty())
    {
        return false;
    }
    const std::string failed_id = failed.id;
    Instance* previous = Find(previous_id);
    previous->role = Role::Active;
    previous->backend->SetVisible(true);
    previous->visible = true;
    previous->state = DisplayState::Visible;
    previous->previous_id.clear();
    previous->stability_started = false;
    previous->stability_since = 0.0;
    EmitSwitch(DisplaySwitchKind::RolledBack, *previous, failed_id,
               "new version failed inside the stability window; previous "
               "version restored");
    Dispose(failed_id);
    return true;
}

void DisplayHost::ReleaseRetired(double now_seconds)
{
    // An active version that replaced another one but has not proved a
    // first frame yet holds its predecessor past the normal stability window.
    // The old picture must still exist when the output gate gives up, so the
    // caller can restore it instead of leaving an unverified picture on the
    // stage. The hold is capped so a broken candidate cannot keep a second
    // renderer alive forever.
    bool holding_previous = false;
    for (const std::string& id : m_Order)
    {
        const Instance* active = Find(id);
        if (active == nullptr || active->role != Role::Active
            || active->previous_id.empty() || !active->stability_started)
        {
            continue;
        }
        if (!ProvenFirstFrame(*active)
            && now_seconds - active->stability_since
                < m_Limits.first_frame_hold_seconds)
        {
            holding_previous = true;
            break;
        }
    }
    const std::vector<std::string> ids = InstanceIds();
    for (const std::string& id : ids)
    {
        Instance* instance = Find(id);
        if (instance == nullptr || instance->role != Role::Retired
            || !instance->stability_started)
        {
            continue;
        }
        if (now_seconds - instance->stability_since
            < m_Limits.stability_seconds)
        {
            continue;
        }
        if (holding_previous
            && now_seconds - instance->stability_since
                < m_Limits.first_frame_hold_seconds)
        {
            continue;
        }
        EmitSwitch(DisplaySwitchKind::Released, *instance, "",
                   "stability window elapsed");
        Dispose(id);
    }
}

DisplayStatus DisplayHost::Status(const std::string& instance_id) const
{
    DisplayStatus out;
    out.instance_id = instance_id;
    const Instance* instance = Find(instance_id);
    if (instance == nullptr || instance->backend == nullptr)
    {
        out.state = "disposed";
        out.error = "display instance does not exist";
        return out;
    }
    out = instance->backend->Status();
    out.instance_id = instance->id;
    out.task_id = instance->task_id;
    out.backend = instance->backend->Capabilities().backend;
    out.requested_backend = instance->requested_backend;
    out.fallback = instance->fallback;
    out.fallback_reason = instance->fallback_reason;
    out.state = DisplayStateName(instance->state);
    out.artifact_id = instance->resolved.artifact.artifact_id;
    out.artifact_version = instance->resolved.artifact.version;
    switch (instance->role)
    {
    case Role::Active: out.instance_role = "active"; break;
    case Role::Prepared: out.instance_role = "prepared"; break;
    case Role::Retired: out.instance_role = "retired"; break;
    }
    out.switch_basis = instance->switch_basis;
    out.real_first_frame = instance->real_first_frame;
    out.evidence_epoch = instance->evidence_epoch;
    out.visible = instance->visible;
    if (!instance->error.empty())
    {
        out.error = instance->error;
    }
    return out;
}

std::vector<std::string> DisplayHost::InstanceIds() const
{
    return m_Order;
}

std::string DisplayHost::StatusJson() const
{
    std::ostringstream out;
    out << "{\"instances\":[";
    bool first = true;
    for (const std::string& id : m_Order)
    {
        if (!first)
        {
            out << ',';
        }
        first = false;
        out << Status(id).ToJson();
    }
    out << "]}";
    return out.str();
}

const ResolvedDisplayArtifact* DisplayHost::ArtifactOf(
    const std::string& instance_id) const
{
    const Instance* instance = Find(instance_id);
    return instance == nullptr ? nullptr : &instance->resolved;
}

bool DisplayHost::HasForeground() const
{
    for (const std::string& id : m_Order)
    {
        const Instance* instance = Find(id);
        if (instance != nullptr && instance->visible)
        {
            return true;
        }
    }
    return false;
}

std::string DisplayHost::ForegroundId() const
{
    for (auto it = m_Order.rbegin(); it != m_Order.rend(); ++it)
    {
        const Instance* instance = Find(*it);
        if (instance != nullptr && instance->visible)
        {
            return *it;
        }
    }
    return std::string();
}

} // namespace klina::display
