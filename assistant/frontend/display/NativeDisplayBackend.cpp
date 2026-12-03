#include "frontend/display/WebDisplayBackend.h"

#include <atomic>
#include <functional>

namespace klina::display
{
namespace
{

std::function<bool(const std::string&, std::string&)>& CaptureHookRef()
{
    static std::function<bool(const std::string&, std::string&)> hook;
    return hook;
}

DisplayCapabilities NativeCaps()
{
    DisplayCapabilities caps;
    caps.backend = "native_opengl";
    caps.version = "1.0";
    caps.input_formats = {"native_khse_scene"};
    caps.render_apis = {"opengl"};
    caps.interactive = true;
    caps.free_camera = true;
    caps.animation = true;
    caps.capture = true;
    caps.transparent_background = false;
    caps.offline_render = false;
    caps.screen_space_2d = false;
    caps.cpu_budget_mb = 512;
    caps.gpu_budget_mb = 512;
    caps.memory_budget_mb = 768;
    caps.isolation = "in-process-native";
    caps.security_level = "trusted-native";
    caps.platform = "macos";
    return caps;
}

class NativeOpenGlBackend final : public IDisplayBackend
{
public:
    DisplayCapabilities Capabilities() const override { return NativeCaps(); }

    bool Create(const DisplayContext& context, std::string& error) override
    {
        if (context.native_window == nullptr)
        {
            error = "native OpenGL backend needs a window handle";
            return false;
        }
        m_Size = context.size;
        m_State = "created";
        return true;
    }

    bool Load(const DisplayArtifact& artifact, std::string& error) override
    {
        if (artifact.kind != "native_khse_scene")
        {
            error = "native OpenGL backend only hosts native_khse_scene";
            return false;
        }
        m_Artifact = artifact;
        m_State = "ready";
        return true;
    }

    void Resize(DisplaySize size) override { m_Size = size; }
    void SetVisible(bool visible) override
    {
        m_Visible = visible;
        if (visible && m_State != "failed")
        {
            m_State = "visible";
        }
    }
    void Pause() override { m_State = "paused"; }
    void Resume() override
    {
        if (m_State != "failed")
        {
            m_State = m_Visible ? "visible" : "ready";
        }
    }

    bool Capture(const std::string& path, std::string& error) override
    {
        auto& hook = CaptureHookRef();
        if (!hook)
        {
            error = "native OpenGL capture hook is not installed";
            return false;
        }
        return hook(path, error);
    }

    DisplayStatus Status() const override
    {
        DisplayStatus status;
        status.backend = "native_opengl";
        status.state = m_State;
        status.visible = m_Visible;
        status.frames = m_Frames;
        status.load_ms = m_LoadMs;
        // Native load time is not a first-frame sample, and this backend has
        // no frame timing probe, so the rates stay unavailable.
        status.first_frame_ms = m_LoadMs;
        status.first_frame_source = "load_fallback";
        status.render_telemetry_available = false;
        status.details_json =
            "{\"native_scene\":true,\"capture_hook\":"
            + std::string(CaptureHookRef() ? "true" : "false") + "}";
        return status;
    }

    void Cancel() override { m_State = "cancelled"; }

    void Dispose() override
    {
        m_Artifact = DisplayArtifact();
        m_State = "disposed";
        m_Visible = false;
    }

private:
    DisplaySize m_Size;
    DisplayArtifact m_Artifact;
    std::string m_State = "created";
    bool m_Visible = false;
    std::uint64_t m_Frames = 0;
    double m_LoadMs = 0.0;
};

class NativeFactory final : public IBackendFactory
{
public:
    std::string Id() const override { return "native_opengl"; }
    DisplayCapabilities Capabilities() const override { return NativeCaps(); }
    std::unique_ptr<IDisplayBackend> Create() const override
    {
        return std::make_unique<NativeOpenGlBackend>();
    }
};

} // namespace

std::unique_ptr<IBackendFactory> MakeNativeOpenGlBackendFactory()
{
    return std::make_unique<NativeFactory>();
}

void SetNativeCaptureHook(
    std::function<bool(const std::string&, std::string&)> hook)
{
    CaptureHookRef() = std::move(hook);
}

} // namespace klina::display
