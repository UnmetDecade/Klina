#pragma once

#include "frontend/display/DisplayTypes.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace klina::display
{

// Everything a backend may learn about its host. It is data, not a handle to
// the desktop: no client, no daemon, no filesystem, no credential.
struct DisplayContext
{
    void* native_window = nullptr;  // GLFWwindow* on macOS; opaque here
    DisplaySize size;
    std::string instance_id;
    std::string task_id;
    std::string artifact_root;      // absolute, already validated by the store
    // Verified files of the artifact being loaded: relative manifest path ->
    // absolute path inside artifact_root. Backends serve only these paths; a
    // file that is not listed here does not exist as far as the display is
    // concerned.
    std::map<std::string, std::string> verified_files;
    std::string vendor_root;        // trusted build-time web dependencies
    std::function<void(const std::string&)> log;
};

class IDisplayBackend
{
public:
    virtual ~IDisplayBackend() = default;

    virtual DisplayCapabilities Capabilities() const = 0;
    // create attaches the backend to the host window and allocates resources.
    virtual bool Create(const DisplayContext& context, std::string& error) = 0;
    virtual bool Load(const DisplayArtifact& artifact, std::string& error) = 0;
    virtual void Resize(DisplaySize size) = 0;
    // Routes one input event to this instance. Returns false when the backend
    // cannot accept input now (not loaded, no surface); a backend that has no
    // input surface simply keeps the default.
    virtual bool Input(const DisplayInput& input)
    {
        (void)input;
        return false;
    }
    virtual void SetVisible(bool visible) = 0;
    // Host hook for a native key the page would otherwise consume itself.
    // Returning true swallows the event before the page sees it; false lets
    // the page keep its own handling (Escape closes a web display when no turn
    // is running). Backends without a native key surface keep the default.
    virtual void SetEscapeHandler(std::function<bool()> handler)
    {
        (void)handler;
    }
    // Starts a fresh first-frame measurement epoch for an already-loaded
    // instance and returns it. Used when the same artifact is shown for a new
    // turn: the new turn must measure its own first frame, never reuse the
    // previous turn's evidence. Backends with no measurement return 0.
    virtual std::uint64_t BeginEvidenceEpoch() { return 0; }
    virtual void Pause() = 0;
    virtual void Resume() = 0;
    // capture writes a PNG to `path` (host-owned, already containment-checked)
    // and returns false with a reason when the backend cannot snapshot now.
    virtual bool Capture(const std::string& path, std::string& error) = 0;
    virtual DisplayStatus Status() const = 0;
    virtual void Cancel() = 0;
    virtual void Dispose() = 0;
};

class IBackendFactory
{
public:
    virtual ~IBackendFactory() = default;
    virtual std::string Id() const = 0;
    // Declared without constructing a backend: selection must be cheap and
    // must not attach a render surface.
    virtual DisplayCapabilities Capabilities() const = 0;
    virtual std::unique_ptr<IDisplayBackend> Create() const = 0;
};

// Outcome of backend selection. When `id` is empty, `error` explains why no
// backend can render the artifact; `diagnosis` lists every registered backend
// and whether it accepts the kind, so the brain can revise with facts.
struct BackendSelection
{
    std::string id;
    bool fallback = false;
    std::string reason;
    std::string error;
    std::string diagnosis;
};

class BackendRegistry
{
public:
    bool Register(std::unique_ptr<IBackendFactory> factory);
    std::unique_ptr<IDisplayBackend> Create(const std::string& id) const;
    bool Has(const std::string& id) const;
    // Registration order, so selection is deterministic.
    std::vector<std::string> Ids() const;
    std::vector<DisplayCapabilities> Describe() const;

    // Backends whose declared input_formats include `kind`, in registration
    // order. An artifact is never converted to another kind to fit a backend.
    std::vector<std::string> Compatible(const std::string& kind) const;

    // Exact match first. If the requested backend is not registered at all,
    // fall back to the first backend that declares the artifact kind. A
    // registered backend that does not declare the kind is a manifest
    // contradiction and is refused rather than silently rerouted.
    BackendSelection Select(const std::string& requested,
                            const std::string& kind) const;

private:
    std::map<std::string, std::unique_ptr<IBackendFactory>> m_Factories;
    std::vector<std::string> m_Order;
};

} // namespace klina::display
