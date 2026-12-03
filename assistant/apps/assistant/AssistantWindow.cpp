#include "apps/assistant/AssistantWindow.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "apps/assistant/ExplorationCamera.h"
#include "apps/assistant/ReplyHonesty.h"
#include "apps/assistant/perception/MicrophoneVoice.h"
#include "frontend/display/DisplayTypes.h"
#include "frontend/display/WebDisplayBackend.h"
#include "frontend/hologram/detail/AssetRegistry.h"
#include "frontend/hologram/detail/FixedScene.h"
#include "frontend/hologram/detail/KhseAdapter.h"
#include "frontend/hologram/detail/KhseAssetGeometry.h"
#include "frontend/hologram/detail/KhseAnnotations.h"
#include "frontend/hologram/detail/TextAtlas.h"
#include "frontend/khse/KhseDocument.h"
#include "frontend/khse/KhseRuntime.h"
#include "frontend/khse/KhseTemplates.h"
#include "frontend/scene/SceneJson.h"
#include "frontend/scene/CourtesyGate.h"
#include "klina/common/Health.h"
#include "klina/common/Log.h"
#include "klina/ipc/RuntimePaths.h"

namespace klina::app
{

namespace
{

const char* EnvOr(const char* name, const char* fallback)
{
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' ? value : fallback;
}

// Stable within a process version of one native scene. The gate only needs an
// opaque version token; the scene key (command + reply + payload) is what
// makes two versions distinct.
std::string VisualSceneVersion(const std::string& key)
{
    unsigned long long hash = 1469598103934665603ULL;
    for (const unsigned char byte : key)
    {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return std::to_string(hash);
}

float SmoothStep(float edge0, float edge1, float value)
{
    const float t =
        std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Slab test for a world-space ray against an axis-aligned box. Entry/exit
// distances are returned; a ray that starts inside reports 0. Used by
// exploration picking, never by rendering.
bool RayAabbEntry(const khse::Vec3& origin, const khse::Vec3& direction,
                  const khse::Vec3& low, const khse::Vec3& high,
                  float& tEnter, float& tExit)
{
    tEnter = 0.0f;
    tExit = 3.4e38f;
    const float originAxis[3] = {origin.x, origin.y, origin.z};
    const float directionAxis[3] = {direction.x, direction.y, direction.z};
    const float lowAxis[3] = {low.x, low.y, low.z};
    const float highAxis[3] = {high.x, high.y, high.z};
    for (int axis = 0; axis < 3; ++axis)
    {
        if (std::abs(directionAxis[axis]) < 1.0e-6f)
        {
            if (originAxis[axis] < lowAxis[axis]
                || originAxis[axis] > highAxis[axis])
            {
                return false;
            }
            continue;
        }
        const float inverse = 1.0f / directionAxis[axis];
        float near = (lowAxis[axis] - originAxis[axis]) * inverse;
        float far = (highAxis[axis] - originAxis[axis]) * inverse;
        if (near > far)
        {
            std::swap(near, far);
        }
        tEnter = std::max(tEnter, near);
        tExit = std::min(tExit, far);
        if (tEnter > tExit)
        {
            return false;
        }
    }
    return true;
}

double WallNowSeconds()
{
    return std::chrono::duration<double>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string IsoTime(double unixSeconds)
{
    const std::time_t seconds = static_cast<std::time_t>(unixSeconds);
    std::tm local{};
    if (localtime_r(&seconds, &local) == nullptr)
    {
        return {};
    }
    char buffer[64] = {};
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S%z",
                      &local) == 0)
    {
        return {};
    }
    std::string text(buffer);
    // strftime emits +0800; ISO 8601 uses +08:00. Keep both fields consistent
    // by normalizing once here rather than at every write site.
    if (text.size() >= 5)
    {
        const std::size_t offset = text.size() - 5;
        if ((text[offset] == '+' || text[offset] == '-')
            && std::isdigit(static_cast<unsigned char>(text[offset + 1])))
        {
            text.insert(text.size() - 2, ":");
        }
    }
    return text;
}

} // namespace

AssistantWindow::AssistantWindow(
    const std::string& title,
    std::unique_ptr<client::IAssistantClient> client,
    std::unique_ptr<voice::ISpeechSynthesizer> synthesizer,
    std::unique_ptr<voice::IAudioPlayer> player)
    : m_Window(1280, 720, title, true, 4)
    , m_Renderer(std::make_unique<hologram::HologramRenderer>(
          m_Window.GetWidth(), m_Window.GetHeight()))
    , m_Client(std::move(client))
    , m_Session(std::make_unique<InteractionSession>(
          *m_Client, std::move(synthesizer), std::move(player), true))
{
    // The pointer stays visible by default. An always-hidden cursor makes the
    // HUD feel broken as soon as the mouse enters the window; KLINA_HIDE_CURSOR=1
    // restores the old kiosk look for screen recordings.
    const char* hide_cursor = std::getenv("KLINA_HIDE_CURSOR");
    m_Window.SetCursorVisible(
        hide_cursor == nullptr || std::string(hide_cursor) != "1");

    m_Window.SetFramebufferSizeCallback(
        [this](int width, int height)
        {
            m_Renderer->Resize(width, height);
            // The web display is a native view layered over the GL surface;
            // it does not resize with the renderer, so it is told explicitly.
            SyncDisplayGeometry();
            // Resize is a real measurement even with no artifact on stage.
            WriteVisualRuntimeContext();
        });

    m_Window.SetKeyCallback(
        [this](int key, int, int action, int)
        {
            OnKey(key, action);
        });
    m_Window.SetCursorPosCallback(
        [this](double xPos, double yPos)
        {
            OnCursorPos(xPos, yPos);
        });
    m_Window.SetScrollCallback(
        [this](double, double yOffset)
        {
            OnScroll(yOffset);
        });
    m_Window.SetMouseButtonCallback(
        [this](int button, int action, int)
        {
            OnMouseButton(button, action);
        });
    m_Window.SetFocusCallback(
        [this](bool focused)
        {
            OnFocusChanged(focused);
        });

    m_CapturePath = EnvOr("GOLDEN_CAPTURE", "");
    m_CaptureAt = static_cast<float>(std::atof(
        EnvOr("KLINA_CAPTURE_AT", "2.0")));
    m_QuitAfterCapture = std::getenv("KLINA_QUIT_AFTER_CAPTURE") != nullptr;
    m_ForcedState = EnvOr("KLINA_FORCE_STATE", "");
    m_ScenePath = EnvOr("KLINA_SCENE_FILE", "");
    if (!m_ScenePath.empty())
    {
        // Pinned scene: an explicit demo/screenshot override. The file is a
        // khse.scene document and takes the same Validate -> Compile ->
        // Prepare path a brain document does. Without it the scene is
        // resolved per turn from the command and the reply.
        LOG_INFO("Scene: pinned to " << m_ScenePath);
    }
    // Display Host: one registry, one artifact store, one live instance. The
    // registry describes what this build can actually render; the native
    // backend is always present, the web family only on macOS.
    m_DisplayRegistry = std::make_unique<display::BackendRegistry>();
#if defined(__APPLE__)
    m_DisplayRegistry->Register(display::MakeWebBackendFactory("threejs"));
    m_DisplayRegistry->Register(display::MakeWebBackendFactory("web"));
    m_DisplayRegistry->Register(display::MakeWebBackendFactory("canvas"));
    m_DisplayRegistry->Register(display::MakeWebBackendFactory("glb"));
#endif
    m_DisplayRegistry->Register(display::MakeNativeOpenGlBackendFactory());
    const display::DisplayLimits display_limits;
    m_DisplayStore = std::make_unique<display::ArtifactStore>(
        display::DefaultDisplayRoot(), display_limits);
    m_DisplayHost = std::make_unique<display::DisplayHost>(
        *m_DisplayRegistry, *m_DisplayStore, display_limits,
        display::DefaultDisplayVendorRoot());
    m_DisplayManifestPath = EnvOr("KLINA_DISPLAY_MANIFEST", "");
    m_RuntimeContextId = "vrctx-" + std::to_string(getpid()) + "-"
        + std::to_string(static_cast<long long>(WallNowSeconds()));
    // Publish the window-level viewport before the first turn so the Daemon
    // can inject a real size even when no artifact has ever been displayed.
    WriteVisualRuntimeContext();
    // Final-only delivery: an artifact is never displayed while the turn is
    // still running. The completed reply's display is prepared off screen and
    // activated only after the page reports its first frame, so the user never
    // sees a half-rendered page or an intermediate version.
    LOG_INFO("Display: final artifact prepared before it is shown");
    m_DisplayCapturePath = EnvOr("KLINA_DISPLAY_CAPTURE", "");
    m_DisplayCaptureAt = static_cast<float>(
        std::atof(EnvOr("KLINA_DISPLAY_CAPTURE_AT", "2.5")));
    if (!m_DisplayManifestPath.empty())
    {
        LOG_INFO("Display: pinned manifest " << m_DisplayManifestPath);
    }

    m_CaptureDir = EnvOr("KLINA_CAPTURE_DIR", "");
    if (!m_CaptureDir.empty())
    {
        const float fps = static_cast<float>(
            std::atof(EnvOr("KLINA_CAPTURE_FPS", "30")));
        m_CaptureInterval = fps > 0.0f ? 1.0f / fps : 1.0f / 30.0f;
        m_CaptureTimes.open(m_CaptureDir + "/times.csv", std::ios::trunc);
        m_CaptureTimes << "index,time\n";
        LOG_INFO("Capture: frame sequence -> " << m_CaptureDir << " @ "
                 << 1.0f / m_CaptureInterval << " fps");
    }
    m_AutoDemo = std::getenv("KLINA_AUTODEMO") != nullptr;
    m_ForceExplore = std::getenv("KLINA_FORCE_EXPLORE") != nullptr;
    m_ExploreAutopilot =
        std::getenv("KLINA_EXPLORE_AUTOPILOT") != nullptr;
    m_MicAutoArm = std::getenv("KLINA_MIC_ARM_TEST") != nullptr;
    m_AutoExitAfter = static_cast<float>(
        std::atof(EnvOr("KLINA_EXIT_AFTER", "0")));

    m_VoiceSim = std::getenv("KLINA_VOICE_SIM") != nullptr;
    if (m_VoiceSim)
    {
        m_VoiceRecognizer = std::make_unique<SimulatedVoiceRecognizer>();
        m_Voice = std::make_unique<VoicePerception>(
            *m_VoiceRecognizer, VoicePerceptionConfig{},
            VoicePerceptionCallbacks{
                [this](const std::string& utterance_id)
                { m_Session->Wake(utterance_id, "asr_fallback"); },
                [this](const std::string& utterance,
                       const std::string& utterance_id)
                { m_Session->SubmitFinal(utterance, utterance_id); },
                [this](const std::string& code, const std::string& message)
                { m_Session->VoiceError(code, message); }});
        LOG_INFO("Voice input: offline simulation (keyboard still works)");
    }

    const char* mic_setting = std::getenv("KLINA_MIC");
    const bool microphone_disabled =
        mic_setting != nullptr && std::string(mic_setting) == "0";
    if (!m_VoiceSim && microphone_disabled)
    {
        LOG_INFO("Voice input: microphone disabled (KLINA_MIC=0); keyboard "
                 "fallback active");
    }
    if (!m_VoiceSim && !microphone_disabled)
    {
        const std::string helper = MicrophoneVoice::LocateHelperApp();
        if (!helper.empty())
        {
            const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();
            const common::Result<void> directory =
                ipc::EnsureRuntimeDirectory(paths);
            if (directory.ok())
            {
                m_Microphone = std::make_unique<MicrophoneVoice>(
                    MicrophoneVoice::Callbacks{
                        [this](const std::string& utterance_id)
                        { m_Session->Wake(utterance_id, "asr_fallback"); },
                        [this](const std::string& utterance,
                               const std::string& utterance_id)
                        { m_Session->SubmitFinal(utterance, utterance_id); },
                        [this](const std::string& code,
                               const std::string& message)
                        { m_Session->VoiceError(code, message); },
                        [this](bool speaking)
                        { m_Session->NoteSpeechActivity(speaking); },
                        [this]() { m_MicReady = true; }},
                    helper, paths.directory + "/speech.sock");
                if (m_Microphone->Start())
                {
                    LOG_INFO("Voice input: microphone (zh-CN on-device); "
                             "say 嘿，克琳娜 then your command");
                }
                else
                {
                    m_Microphone.reset();
                    LOG_WARN("Voice input: microphone helper failed to start; "
                             "keyboard fallback active");
                }
            }
            else
            {
                LOG_WARN("Voice input: " << directory.GetError().message);
            }
        }
        else
        {
            LOG_INFO("Voice input: speech helper app not found; keyboard "
                     "fallback active");
        }
    }

    m_PreviousTime = m_Window.GetTime();

    LOG_INFO("Controls: SPACE = wake (嘿，克琳娜), ENTER = weather, "
             "K = dim the living-room light, ESC = quit; after an answer in "
             "exploration mode: mouse look, WASD, Space/Ctrl, Shift, wheel, "
             "click/Esc capture");
}

AssistantWindow::~AssistantWindow()
{
    // Record the desktop's own exit before the display is disposed: readers
    // then see app_running:false immediately instead of waiting 30 s for the
    // heartbeat to go stale (or for PID reuse to make it look alive).
    WriteVisualRuntimeContext(true);
    // A window closed while the answer is still playing must still leave a
    // truthful per-turn record: the terminal event already stamped the
    // completion time, and the gate/interaction facts observed since belong
    // to that record. A turn cut off before any terminal event is "aborted".
    if (m_Session != nullptr)
    {
        m_Session->SettleTimeline();
    }
    // The host owns every backend; disposing it here removes the web view
    // before the window's content view goes away.
    if (m_DisplayHost != nullptr)
    {
        m_DisplayHost->DisposeAll();
    }
}

// Everything one true-3D turn owns. Kept in the .cpp so the window header
// does not pull in the KHSE runtime and the text atlas.
struct AssistantWindow::KhseTurnState
{
    klina::khse::Document document;
    klina::khse::CompiledScene scene;
    hologram::detail::KhsePreparedScene prepared;
    hologram::detail::KhseAnnotationFrame annotations;
    // Stateful label layout: stable boxes, smooth scene-time transitions and
    // priority-based suppression across frames (see KhseAnnotations.h).
    hologram::detail::KhseAnnotationManager annotationManager;
    hologram::detail::TextAtlasMetrics metrics;
    // Font pack the metrics were loaded from; reloaded if the appearance
    // changes mid-turn.
    std::string metricsFont;
    float duration = 0.0f;
    // Wall clock at which the document first reached the stage, so the 12 s
    // takeoff starts when the user can see it (the reply and TTS start can
    // take several seconds). Negative until then.
    double startTime = -1.0;
    // Warn once per turn instead of once per frame.
    bool warnedSubmit = false;
    bool warnedAnnotations = false;
    // World-space volumes for exploration: camera collision (AABB per visible
    // part) and ray picking (same boxes, with the part's display name). Built
    // once when exploration begins; parts that animate during exploration move
    // a few pixels, which a coarse camera volume does not need to track.
    struct ExplorationVolume
    {
        klina::khse::Vec3 low;
        klina::khse::Vec3 high;
        std::string name;
    };
    std::vector<ExplorationVolume> volumes;
};

bool AssistantWindow::BuildKhseTurn(const std::string& command,
                                    const std::string& reply,
                                    const std::string& payloadJson)
{
    klina::khse::Document document;
    std::string origin;

    // Fixed scenes first. A home-device command and a weather question always
    // render their own scene, so a brain-authored document cannot change the
    // subject and cannot invent device or weather state: both scenes read
    // only the turn's tool audit. These scenes predate the KHSE document
    // protocol; they draw through the renderer's own channel.
    {
        auto fixed = std::make_unique<hologram::detail::FixedSceneSpec>();
        ReadFixedSceneInput(command, reply, payloadJson, *fixed);
        if (fixed->kind != hologram::detail::FixedSceneSpec::Kind::None)
        {
            m_HasKhse = false;
            m_Khse.reset();
            m_FixedScene = std::move(fixed);
            m_HasFixed = true;
            return true;
        }
    }

    // A KHSE document authored by the brain is the only source of a scene for
    // an answer turn. The desktop no longer invents a template scene when the
    // brain declined to draw: the spec makes visuals optional, and a locally
    // synthesised template for every reply is exactly the template-dominated
    // behaviour this protocol removes. A malformed or rejected document draws
    // nothing; the reply still arrives.
    bool haveDocument = false;
    if (!payloadJson.empty() && payloadJson != "{}")
    {
        scene::json::ParseLimits limits;
        limits.maxBytes = klina::khse::kMaxPresentationPayloadBytes;
        limits.maxDepth = 32;
        limits.maxArrayElements = 4096;
        limits.maxObjectMembers = 4096;
        scene::json::Value payload;
        std::string parseError;
        if (!scene::json::Parse(payloadJson, limits, payload, parseError))
        {
            LOG_WARN("KHSE: brain payload unreadable: " << parseError);
        }
        else
        {
            const scene::json::Value* presentation =
                scene::json::Find(payload, "presentation");
            std::string schema;
            if (presentation != nullptr
                && presentation->type == scene::json::Value::Type::Object
                && scene::json::ReadString(*presentation, "schema", schema)
                && schema == "khse.scene")
            {
                std::string text;
                scene::json::Serialize(*presentation, text);
                const klina::khse::ValidationResult validation =
                    klina::khse::Validate(text, &document);
                if (validation.ok)
                {
                    haveDocument = true;
                    origin = "brain document " + document.scene.id;
                }
                else
                {
                    LOG_WARN("KHSE: brain document rejected ("
                             << validation.diagnostics.size()
                             << " diagnostics, first "
                             << (validation.diagnostics.empty()
                                     ? std::string()
                                     : klina::khse::CodeName(
                                           validation.diagnostics[0].code))
                             << "); drawing no scene");
                }
            }
        }
    }

    if (!haveDocument)
    {
        return false;
    }

    return InstallKhseDocument(std::move(document), origin);
}

// The one installation path every KHSE document takes: the brain payload and
// the pinned demo file both compile and prepare here, so no caller can bypass
// Validate -> Compile -> Prepare.
bool AssistantWindow::InstallKhseDocument(klina::khse::Document document,
                                          const std::string& origin)
{
    klina::khse::GeometryRegistry registry;
    std::string assetError;
    if (!hologram::detail::BuildKhseGeometryRegistry(document, registry,
                                                     assetError))
    {
        LOG_WARN("KHSE: " << origin << " asset refused: " << assetError);
        return false;
    }
    const klina::khse::CompileResult compiled = klina::khse::Compile(
        document, registry);
    if (!compiled.ok)
    {
        LOG_WARN("KHSE: " << origin << " failed compile: "
                 << compiled.error.code << " " << compiled.error.message);
        return false;
    }

    auto state = std::make_unique<KhseTurnState>();
    state->document = std::move(document);
    state->scene = compiled.scene;
    std::string prepareError;
    if (!hologram::detail::PrepareKhseScene(state->scene, state->prepared,
                                            &prepareError))
    {
        LOG_WARN("KHSE: " << origin
                 << " failed prepare: " << prepareError);
        return false;
    }
    state->duration = state->scene.duration;
    state->metricsFont = m_AppliedFont;
    if (!state->scene.annotations.empty())
    {
        std::string metricsError;
        if (!hologram::detail::LoadTextAtlasMetricsForPack(
                hologram::detail::AssetRegistry::DefaultRoot(), m_AppliedFont,
                state->metrics, metricsError))
        {
            LOG_WARN("KHSE: text metrics unavailable: " << metricsError);
        }
    }

    LOG_INFO("KHSE: " << origin << " ("
             << state->scene.parts.size() << " parts, " << state->duration
             << " s) for this turn");
    m_Khse = std::move(state);
    m_HasKhse = true;
    m_HasFixed = false;
    m_FixedScene.reset();
    return true;
}

// Deterministic capture for the offline demo: one wake frame, one command
// frame, then silence so the VAD closes the segment. It exercises the same
// PushFrame path a real microphone backend would use.
void AssistantWindow::FeedSimulatedVoice(double now)
{
    if (!m_Voice || m_VoiceSim == false)
    {
        return;
    }
    if (!m_VoiceWoke && now > 1.0)
    {
        m_Voice->PushFrame(AudioFrame{0.42f, "嘿，克琳娜"});
        m_VoiceWoke = true;
    }
    // Two speech frames satisfy the VAD minimum; the second carries no text so
    // the transcript is the command spoken once.
    if (m_VoiceWoke && m_VoiceCommandFrames < 2
        && now > 1.7 + 0.08 * m_VoiceCommandFrames)
    {
        m_Voice->PushFrame(AudioFrame{
            0.40f,
            m_VoiceCommandFrames == 0 ? "查阅一下今天的天气" : std::string()});
        ++m_VoiceCommandFrames;
    }
    if (m_VoiceCommandFrames >= 2 && m_VoiceSilenceFrames < 4
        && now > 2.0 + 0.08 * m_VoiceSilenceFrames)
    {
        m_Voice->PushFrame(AudioFrame{0.0f, ""});
        ++m_VoiceSilenceFrames;
    }
}

void AssistantWindow::OnKey(int key, int action)
{
    // Exploration owns the movement keys, including their release edges: a
    // lost key-up is the classic stuck-camera bug, so press and release are
    // both consumed here rather than falling through to the turn shortcuts.
    if (m_Session->Exploring()
        && (action == GLFW_PRESS || action == GLFW_RELEASE))
    {
        const bool down = action == GLFW_PRESS;
        bool movement = true;
        switch (key)
        {
        case GLFW_KEY_W:
            m_ExploreKeys.forward = down;
            break;
        case GLFW_KEY_S:
            m_ExploreKeys.back = down;
            break;
        case GLFW_KEY_A:
            m_ExploreKeys.left = down;
            break;
        case GLFW_KEY_D:
            m_ExploreKeys.right = down;
            break;
        case GLFW_KEY_SPACE:
            m_ExploreKeys.up = down;
            break;
        case GLFW_KEY_LEFT_CONTROL:
        case GLFW_KEY_RIGHT_CONTROL:
            m_ExploreKeys.down = down;
            break;
        case GLFW_KEY_LEFT_SHIFT:
        case GLFW_KEY_RIGHT_SHIFT:
            m_ExploreKeys.sprint = down;
            break;
        default:
            movement = false;
            break;
        }
        if (movement)
        {
            if (down)
            {
                m_Session->NoteExplorationActivity();
            }
            return;
        }
    }

    if (action != GLFW_PRESS)
    {
        return;
    }

    switch (key)
    {
    case GLFW_KEY_ESCAPE:
        if (m_Session->Exploring())
        {
            // Esc always releases the pointer and stays in exploration; a
            // click on the frame recaptures. It never toggles capture back on,
            // because "Esc releases" is the documented escape hatch and must
            // be predictable even when the pointer was already released.
            CapturePointer(false);
            break;
        }
        if (m_Session->Presentation().phase
                == AssistantPresentationState::Phase::Thinking
            || m_Session->Presentation().phase
                == AssistantPresentationState::Phase::Speaking)
        {
            // Escape interrupts the running answer (gate, speech, synthesis
            // and the visual wait) instead of discarding the whole session. A
            // second Escape, now that the turn is idle, closes the window as
            // before.
            CancelActiveTurn();
            break;
        }
        m_Window.SetShouldClose();
        break;
    case GLFW_KEY_SPACE:
        // Space is vertical movement while exploring, handled above; outside
        // exploration it keeps its wake-word role.
        m_Session->Wake();
        if (m_Microphone
            && m_Session->Presentation().phase
                == AssistantPresentationState::Phase::Listening)
        {
            m_Microphone->ArmForCommand();
        }
        break;
    case GLFW_KEY_ENTER:
    case GLFW_KEY_KP_ENTER:
        m_Session->Submit("查阅一下今天的天气");
        break;
    case GLFW_KEY_K:
        m_Session->Submit("把客厅的灯调暗");
        break;
    default:
        break;
    }
}

void AssistantWindow::OnCursorPos(double xPos, double yPos)
{
    const double dx = xPos - m_LastCursorX;
    const double dy = yPos - m_LastCursorY;
    m_LastCursorX = xPos;
    m_LastCursorY = yPos;
    if (!m_HasCursorSample)
    {
        // First sample after start or after a capture change: a jump to the
        // real position must not rotate the camera.
        m_HasCursorSample = true;
        return;
    }
    if (!m_Session->Exploring() || !m_PointerCaptured || !m_Explore)
    {
        return;
    }
    m_Explore->Look(static_cast<float>(dx), static_cast<float>(dy));
    // Noise floor: sensor chatter below a couple of pixels does not count as
    // user activity, so a resting mouse cannot keep the scene alive.
    m_CursorNoise += static_cast<float>(std::abs(dx) + std::abs(dy));
    if (m_CursorNoise >= 2.0f)
    {
        m_CursorNoise = 0.0f;
        m_Session->NoteExplorationActivity();
    }
}

void AssistantWindow::OnScroll(double yOffset)
{
    if (!m_Session->Exploring() || !m_Explore
        || std::abs(yOffset) < 1.0e-4)
    {
        return;
    }
    // Wheel adjusts movement speed (the documented either/or choice). Positive
    // scroll steps speed up; the factor lives in ExplorationCamera.
    m_Explore->AdjustSpeed(static_cast<float>(yOffset));
    m_Session->NoteExplorationActivity();
}

void AssistantWindow::OnMouseButton(int button, int action)
{
    if (button != GLFW_MOUSE_BUTTON_LEFT || action != GLFW_PRESS
        || !m_Session->Exploring())
    {
        return;
    }
    if (!m_PointerCaptured)
    {
        // Pointer capture only ever follows a deliberate user action.
        CapturePointer(true);
        m_Session->NoteExplorationActivity();
        return;
    }
    // Click selects whatever the crosshair is on; clicking it again clears.
    const std::string picked = PickExplorationTarget();
    m_SelectedName = picked == m_SelectedName ? std::string() : picked;
    m_Session->NoteExplorationActivity();
}

void AssistantWindow::OnFocusChanged(bool focused)
{
    if (focused)
    {
        // Never recapture the pointer on refocus: the user came back from
        // another app and must still own their cursor.
        return;
    }
    CapturePointer(false);
    ClearExplorationInput();
    // The inactivity clock keeps running while unfocused (documented default);
    // on refocus the session Update sees the expired deadline and stands down.
}

void AssistantWindow::CapturePointer(bool captured)
{
    if (m_PointerCaptured == captured)
    {
        return;
    }
    m_PointerCaptured = captured;
    m_Window.SetCursorCaptured(captured);
    m_Window.SetRawMouseMotion(captured);
    m_HasCursorSample = false;
    m_CursorNoise = 0.0f;
    if (!captured)
    {
        ClearExplorationInput();
    }
}

void AssistantWindow::ClearExplorationInput()
{
    m_ExploreKeys = ExplorationKeys{};
    if (m_Explore)
    {
        m_Explore->SetMove(0.0f, 0.0f, 0.0f);
        m_Explore->SetSprint(false);
    }
}

void AssistantWindow::SetAppearanceProvider(AppearanceProvider provider)
{
    m_Appearance = std::move(provider);
}

void AssistantWindow::PollAppearance(double now)
{
    if (!m_Appearance || now < m_NextAppearancePoll)
    {
        return;
    }
    m_NextAppearancePoll = now + 1.0;
    const AppearanceSettings appearance = m_Appearance();
    // The atlas texture lives in the renderer, so a font change replaces it.
    // Empty means the default pack.
    const bool fontChanged = appearance.font != m_AppliedFont;
    m_AppliedFont = appearance.font;
    if (fontChanged)
    {
        // The renderer builds its scene and atlas in the constructor, so
        // switching means replacing it between two frames.
        m_Renderer = std::make_unique<hologram::HologramRenderer>(
            m_Window.GetWidth(), m_Window.GetHeight(), m_AppliedFont);
        LOG_INFO("Appearance: font set to "
                 << (m_AppliedFont.empty() ? "<default>" : m_AppliedFont));
    }
    if (!appearance.voice.empty() && appearance.voice != m_AppliedVoice)
    {
        m_AppliedVoice = appearance.voice;
        m_Session->SetVoice(appearance.voice);
        LOG_INFO("Appearance: voice set to " << appearance.voice);
    }
    const hologram::HologramEffects effects = appearance.effects;
    if (effects.coreGlow != m_Effects.coreGlow
        || effects.highlightCore != m_Effects.highlightCore
        || effects.horizontalStreak != m_Effects.horizontalStreak
        || effects.verticalPillar != m_Effects.verticalPillar
        || effects.energyRays != m_Effects.energyRays
        || effects.highlightBrightness != m_Effects.highlightBrightness
        || effects.highlightSize != m_Effects.highlightSize)
    {
        m_Effects = effects;
        LOG_INFO("Appearance: effects core=" << effects.coreGlow
                 << " highlight=" << effects.highlightCore
                 << " brightness=" << effects.highlightBrightness
                 << " size=" << effects.highlightSize
                 << " streak=" << effects.horizontalStreak
                 << " pillar=" << effects.verticalPillar
                 << " rays=" << effects.energyRays);
    }

    // Post-answer experience. Applying it here (the config seam) means a
    // console switch reaches the running session through the existing
    // assistant.json poll; there is no second IPC path. Turning exploration
    // off while the user is exploring exits immediately; turning it on only
    // affects the next answer.
    const ExperienceSettings& experience = appearance.experience;
    if (experience.exploration != m_Experience.exploration
        || experience.inactivityTimeoutSeconds
            != m_Experience.inactivityTimeoutSeconds)
    {
        m_Session->SetExploration(experience.exploration,
                                  static_cast<float>(
                                      experience.inactivityTimeoutSeconds));
        LOG_INFO("Experience: post-answer mode "
                 << (experience.exploration ? "exploration" : "standard")
                 << " (revision " << experience.revision << ", timeout "
                 << experience.inactivityTimeoutSeconds << " s)");
    }
    m_Experience = experience;
}

void AssistantWindow::PollRuntimeHealth(double now)
{
    if (now < m_NextHealthWrite)
    {
        return;
    }
    m_NextHealthWrite = now + 5.0;

    const double nowMs = std::chrono::duration<double, std::milli>(
                             std::chrono::system_clock::now()
                                 .time_since_epoch())
                             .count();
    if (m_HealthStartedMs <= 0.0)
    {
        m_HealthStartedMs = nowMs;
    }
    const auto millis = static_cast<std::int64_t>(nowMs);

    const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();
    const common::HealthStatus ttsHealthStatus = common::HealthStatus::Unknown;

    auto component = [&millis](const std::string& name,
                               common::HealthStatus status,
                               const std::string& impact) {
        common::HealthComponent item;
        item.name = name;
        item.status = status;
        item.checked_at =
            common::Timestamp(std::chrono::milliseconds(millis));
        if (status == common::HealthStatus::Healthy)
        {
            item.last_success_at = item.checked_at;
        }
        item.impact = impact;
        return item;
    };
    auto overall_of = [](const common::HealthSnapshot& snapshot) {
        common::HealthStatus overall = common::HealthStatus::Healthy;
        for (const common::HealthComponent& item : snapshot.components)
        {
            if (common::HealthStatusSeverity(item.status)
                >= common::HealthStatusSeverity(
                    common::HealthStatus::Degraded))
            {
                if (common::HealthStatusSeverity(item.status)
                    > common::HealthStatusSeverity(overall))
                {
                    overall = item.status;
                }
            }
        }
        return overall;
    };
    auto write = [this, &paths](const common::HealthSnapshot& snapshot) {
        const common::Result<void> written =
            common::WriteHealthSnapshot(paths.directory, snapshot);
        if (!written.ok() && !m_HealthWriteWarned)
        {
            m_HealthWriteWarned = true;
            LOG_WARN("Health: cannot write the desktop snapshot: "
                     << written.GetError().message);
        }
    };

    const AssistantPresentationState& presentation = m_Session->Presentation();
    common::HealthSnapshot desktop;
    desktop.process = "desktop";
    desktop.pid = static_cast<int>(::getpid());
    desktop.started_at = common::Timestamp(std::chrono::milliseconds(
        static_cast<std::int64_t>(m_HealthStartedMs)));
    desktop.checked_at =
        common::Timestamp(std::chrono::milliseconds(millis));
    desktop.last_success_at = desktop.checked_at;
    desktop.source = "desktop process";
    desktop.ttl_seconds = 15;

    desktop.components.push_back(component(
        "desktop", common::HealthStatus::Healthy,
        "The hologram, keyboard and console connection stop"));

    {
        common::HealthComponent voice = component(
            "voice", common::HealthStatus::Unavailable,
            "Wake word and voice commands are unavailable; keyboard works");
        const char* micSetting = std::getenv("KLINA_MIC");
        const bool micDisabled = micSetting != nullptr
            && std::string(micSetting) == "0";
        if (m_VoiceSim)
        {
            voice.status = common::HealthStatus::NotApplicable;
            voice.last_success_at = common::Timestamp{};
            voice.error_summary = "simulated voice input (KLINA_VOICE_SIM)";
        }
        else if (m_Microphone && m_MicReady)
        {
            voice.status = common::HealthStatus::Healthy;
            voice.error_summary = "zh-CN on-device recognition";
        }
        else if (m_Microphone)
        {
            voice.status = common::HealthStatus::Degraded;
            voice.last_success_at = common::Timestamp{};
            voice.error_code = "audio_device_not_ready";
            voice.error_summary =
                "the speech helper has not reported an audio device";
            voice.last_error_at = voice.checked_at;
        }
        else if (micDisabled)
        {
            voice.status = common::HealthStatus::NotConfigured;
            voice.last_success_at = common::Timestamp{};
            voice.error_summary = "microphone disabled (KLINA_MIC=0)";
        }
        else
        {
            voice.last_success_at = common::Timestamp{};
            voice.error_code = "speech_helper_unavailable";
            voice.error_summary =
                "the speech helper could not be started";
            voice.last_error_at = voice.checked_at;
        }
        desktop.components.push_back(std::move(voice));
    }

    {
        common::HealthComponent tts = component(
            "tts", ttsHealthStatus,
            "Spoken replies are unavailable; text still appears");
        if (presentation.last_tts_success_ms > 0
            && presentation.last_tts_success_ms
                >= presentation.last_tts_error_ms)
        {
            tts.status = common::HealthStatus::Healthy;
            tts.last_success_at = common::Timestamp(std::chrono::milliseconds(
                static_cast<std::int64_t>(
                    presentation.last_tts_success_ms)));
        }
        else if (presentation.last_tts_error_ms > 0)
        {
            tts.status = common::HealthStatus::Degraded;
            tts.error_code = "tts_failed";
            tts.error_summary = presentation.last_tts_error.empty()
                ? "the last speech synthesis failed"
                : presentation.last_tts_error;
            tts.last_error_at = common::Timestamp(std::chrono::milliseconds(
                static_cast<std::int64_t>(
                    presentation.last_tts_error_ms)));
        }
        else
        {
            tts.error_summary = "no reply has been spoken yet";
        }
        desktop.components.push_back(tts);
    }

    {
        common::HealthComponent display = component(
            "display", common::HealthStatus::NotApplicable,
            "Visual answers cannot be shown");
        if (m_DisplayHost == nullptr)
        {
            display.status = common::HealthStatus::Unavailable;
            display.error_code = "display_host_missing";
            display.error_summary = "the Display Host is not initialized";
            display.last_error_at = display.checked_at;
        }
        else if (m_DisplayInstance.empty())
        {
            display.error_summary = "no visual artifact is on stage";
        }
        else
        {
            const display::DisplayStatus status =
                m_DisplayHost->Status(m_DisplayInstance);
            if (!status.error.empty())
            {
                display.status = common::HealthStatus::Degraded;
                display.error_code = "display_error";
                display.error_summary = status.error;
                display.last_error_at = display.checked_at;
            }
            else if (status.real_first_frame && status.frames > 0)
            {
                display.status = common::HealthStatus::Healthy;
                display.error_summary = status.backend + " first frame in "
                    + std::to_string(static_cast<int>(status.load_ms))
                    + " ms";
            }
            else
            {
                display.error_code = "first_frame_unproven";
                display.error_summary =
                    "the active display has no measured first frame yet";
            }
        }
        desktop.components.push_back(std::move(display));
    }

    desktop.status = overall_of(desktop);
    write(desktop);

    // The TTS worker is a child of this process, so tts.json shares the
    // desktop PID. If the desktop dies both snapshots stop refreshing.
    common::HealthSnapshot tts;
    tts.process = "tts";
    tts.pid = desktop.pid;
    tts.started_at = desktop.started_at;
    tts.checked_at = desktop.checked_at;
    tts.last_success_at = desktop.last_success_at;
    tts.source = "desktop tts aggregator";
    tts.ttl_seconds = 15;
    common::HealthComponent worker = component(
        "tts_worker", ttsHealthStatus,
        "Spoken replies are unavailable; text still appears");
    if (presentation.last_tts_success_ms > 0
        && presentation.last_tts_success_ms >= presentation.last_tts_error_ms)
    {
        worker.status = common::HealthStatus::Healthy;
        worker.last_success_at = common::Timestamp(std::chrono::milliseconds(
            static_cast<std::int64_t>(presentation.last_tts_success_ms)));
        worker.error_summary = "last synthesis succeeded";
    }
    else if (presentation.last_tts_error_ms > 0)
    {
        worker.status = common::HealthStatus::Degraded;
        worker.error_code = "tts_failed";
        worker.error_summary = presentation.last_tts_error.empty()
            ? "the last speech synthesis failed"
            : presentation.last_tts_error;
        worker.last_error_at = common::Timestamp(std::chrono::milliseconds(
            static_cast<std::int64_t>(presentation.last_tts_error_ms)));
    }
    else
    {
        worker.error_summary = "no reply has been spoken yet";
    }
    tts.components.push_back(std::move(worker));
    tts.status = overall_of(tts);
    write(tts);
}

// Pinned scene file (KLINA_SCENE_FILE), reloaded when it changes. This path
// only exists for demos and fixed screenshots; the ordinary desktop resolves
// one scene per turn in UpdateTurnScene.
void AssistantWindow::PollScene(double now)
{
    if (m_ScenePath.empty() || now < m_NextScenePoll)
    {
        return;
    }
    m_NextScenePoll = now + 0.5;

    std::error_code error;
    const std::filesystem::file_time_type stamp =
        std::filesystem::last_write_time(m_ScenePath, error);
    if (error)
    {
        // Not written yet: the intent layer is still working on the answer.
        return;
    }
    if (m_HasScene && stamp == m_SceneWriteTime)
    {
        return;
    }

    std::ifstream file(m_ScenePath, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
    if (text.empty())
    {
        LOG_WARN("Scene: " << m_ScenePath << " is empty");
        return;
    }
    klina::khse::Document document;
    const klina::khse::ValidationResult validation =
        klina::khse::Validate(text, &document);
    if (!validation.ok)
    {
        LOG_WARN("Scene: " << m_ScenePath << " is not a khse.scene document ("
                 << validation.diagnostics.size() << " diagnostics)");
        return;
    }

    m_HasKhse = false;
    m_Khse.reset();
    if (!InstallKhseDocument(std::move(document), "file " + m_ScenePath))
    {
        return;
    }
    m_SceneWriteTime = stamp;
    m_SceneStart = now;
    m_HasScene = true;
}

display::DisplaySize AssistantWindow::CurrentDisplaySize() const
{
    int width = m_Window.GetWidth();
    int height = m_Window.GetHeight();
    if (m_Window.GetNativeHandle() != nullptr)
    {
        glfwGetFramebufferSize(m_Window.GetNativeHandle(), &width, &height);
    }
    display::DisplaySize size;
    size.width = std::max(1, width);
    size.height = std::max(1, height);
    size.dpr = std::max(0.5f, m_Window.GetContentScale());
    return size;
}

void AssistantWindow::WriteVisualRuntimeContext(bool shutting_down)
{
    const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();
    if (paths.directory.empty())
    {
        return;
    }

    const double wall = WallNowSeconds();
    display::DisplayStatus status;
    bool has_display = false;
    if (m_DisplayHost != nullptr && !m_DisplayInstance.empty())
    {
        status = m_DisplayHost->Status(m_DisplayInstance);
        has_display = status.state != "disposed";
    }

    int framebuffer_width = m_Window.GetWidth();
    int framebuffer_height = m_Window.GetHeight();
    if (m_Window.GetNativeHandle() != nullptr)
    {
        glfwGetFramebufferSize(m_Window.GetNativeHandle(),
                               &framebuffer_width, &framebuffer_height);
    }
    const double dpr = std::max(0.5f, m_Window.GetContentScale());
    const int native_width = std::max(
        1, static_cast<int>(std::lround(framebuffer_width / dpr)));
    const int native_height = std::max(
        1, static_cast<int>(std::lround(framebuffer_height / dpr)));

    const bool page_measured = has_display && status.viewport_width > 0
        && status.viewport_height > 0 && status.viewport_dpr > 0.0;
    const int viewport_width =
        page_measured ? status.viewport_width : native_width;
    const int viewport_height =
        page_measured ? status.viewport_height : native_height;
    const double viewport_dpr =
        page_measured ? status.viewport_dpr : dpr;
    const std::string source =
        page_measured ? "wkwebview_js" : "native_bounds";

    std::string identity = "none";
    if (has_display)
    {
        identity = status.instance_id + "|" + status.artifact_id + "|"
            + status.artifact_version + "|" + status.state + "|"
            + (status.real_first_frame ? "1" : "0");
    }
    const bool changed = !m_RuntimeContextWritten
        || shutting_down
        || viewport_width != m_RuntimeViewportWidth
        || viewport_height != m_RuntimeViewportHeight
        || viewport_dpr != m_RuntimeViewportDpr || source != m_RuntimeViewportSource
        || identity != m_RuntimeDisplayIdentity;
    if (!changed && wall < m_NextRuntimeContextHeartbeat)
    {
        return;
    }

    if (changed)
    {
        ++m_RuntimeContextRevision;
        if (!shutting_down)
        {
            m_RuntimeViewportWidth = viewport_width;
            m_RuntimeViewportHeight = viewport_height;
            m_RuntimeViewportDpr = viewport_dpr;
            m_RuntimeViewportSource = source;
            m_RuntimeDisplayIdentity = identity;
            // A shutdown record must keep the last real measurement time; it
            // must not look like a fresh viewport observation.
            m_RuntimeContextMeasuredAt =
                page_measured && status.viewport_measured_at > 0.0
                ? status.viewport_measured_at : wall;
        }
    }
    m_RuntimeContextHeartbeatAt = wall;
    m_NextRuntimeContextHeartbeat = wall + 10.0;

    using scene::json::Value;
    Value root;
    root.type = Value::Type::Object;
    const auto add_string = [&root](const char* key, const std::string& text) {
        Value member;
        member.type = Value::Type::String;
        member.text = text;
        root.members.emplace_back(key, std::move(member));
    };
    const auto add_number = [&root](const char* key, double number) {
        Value member;
        member.type = Value::Type::Number;
        member.number = number;
        root.members.emplace_back(key, std::move(member));
    };
    add_string("schema", "klina.visual-runtime-context.v1");
    add_string("context_id", m_RuntimeContextId);
    add_number("revision", static_cast<double>(m_RuntimeContextRevision));
    add_string("measured_at", IsoTime(m_RuntimeContextMeasuredAt));
    add_number("measured_at_unix", m_RuntimeContextMeasuredAt);
    add_string("heartbeat_at", IsoTime(m_RuntimeContextHeartbeatAt));
    add_number("heartbeat_at_unix", m_RuntimeContextHeartbeatAt);
    add_string("source", source);
    add_string("status", shutting_down ? "unavailable" : "available");
    if (shutting_down)
    {
        add_string("reason", "desktop is shutting down");
    }
    add_number("desktop_pid", static_cast<double>(getpid()));

    Value display;
    display.type = Value::Type::Object;
    const auto add_display_bool = [&display](const char* key, bool flag) {
        Value member;
        member.type = Value::Type::Bool;
        member.boolean = flag;
        display.members.emplace_back(key, std::move(member));
    };
    const auto add_display_string =
        [&display](const char* key, const std::string& text) {
            Value member;
            member.type = Value::Type::String;
            member.text = text;
            display.members.emplace_back(key, std::move(member));
        };
    const auto add_display_number =
        [&display](const char* key, double number) {
            Value member;
            member.type = Value::Type::Number;
            member.number = number;
            display.members.emplace_back(key, std::move(member));
        };
    add_display_bool("app_running", !shutting_down);
    std::string window_state = shutting_down ? "closed" : "visible";
    if (!shutting_down && m_Window.GetNativeHandle() != nullptr)
    {
        if (glfwGetWindowAttrib(m_Window.GetNativeHandle(), GLFW_ICONIFIED)
            == GLFW_TRUE)
        {
            window_state = "minimized";
        }
        else if (glfwGetWindowAttrib(m_Window.GetNativeHandle(), GLFW_VISIBLE)
                 != GLFW_TRUE)
        {
            window_state = "hidden";
        }
    }
    add_display_string("window_state", window_state);
    add_display_string("backend", has_display ? status.backend : "none");
    Value viewport;
    viewport.type = Value::Type::Object;
    Value width;
    width.type = Value::Type::Number;
    width.number = static_cast<double>(viewport_width);
    viewport.members.emplace_back("width", std::move(width));
    Value height;
    height.type = Value::Type::Number;
    height.number = static_cast<double>(viewport_height);
    viewport.members.emplace_back("height", std::move(height));
    display.members.emplace_back("viewport_css", std::move(viewport));
    add_display_number("device_pixel_ratio", viewport_dpr);
    add_display_string("orientation", viewport_width >= viewport_height
                                        ? "landscape" : "portrait");
    Value native_bounds;
    native_bounds.type = Value::Type::Object;
    Value nb_width;
    nb_width.type = Value::Type::Number;
    nb_width.number = static_cast<double>(native_width);
    native_bounds.members.emplace_back("width", std::move(nb_width));
    Value nb_height;
    nb_height.type = Value::Type::Number;
    nb_height.number = static_cast<double>(native_height);
    native_bounds.members.emplace_back("height", std::move(nb_height));
    display.members.emplace_back("native_view_bounds_css",
                                 std::move(native_bounds));
    Value framebuffer;
    framebuffer.type = Value::Type::Object;
    Value fb_width;
    fb_width.type = Value::Type::Number;
    fb_width.number = static_cast<double>(framebuffer_width);
    framebuffer.members.emplace_back("width", std::move(fb_width));
    Value fb_height;
    fb_height.type = Value::Type::Number;
    fb_height.number = static_cast<double>(framebuffer_height);
    framebuffer.members.emplace_back("height", std::move(fb_height));
    display.members.emplace_back("native_framebuffer_px",
                                 std::move(framebuffer));
    root.members.emplace_back("display", std::move(display));

    Value capabilities;
    capabilities.type = Value::Type::Object;
    const auto add_capability_bool =
        [&capabilities](const char* key, bool flag) {
            Value member;
            member.type = Value::Type::Bool;
            member.boolean = flag;
            capabilities.members.emplace_back(key, std::move(member));
        };
    const auto add_capability_string =
        [&capabilities](const char* key, const std::string& text) {
            Value member;
            member.type = Value::Type::String;
            member.text = text;
            capabilities.members.emplace_back(key, std::move(member));
        };
    const bool web_runtime = has_display
        && (status.backend == "threejs" || status.backend == "web"
            || status.backend == "canvas" || status.backend == "glb");
    add_capability_bool("web_runtime", web_runtime);
    add_capability_string("capabilities_status",
                          has_display ? "declared" : "unknown");
    Value render_apis;
    render_apis.type = Value::Type::Array;
    capabilities.members.emplace_back("render_apis", std::move(render_apis));
    add_capability_string("canvas_2d",
                          web_runtime ? "available" : "unknown");
    add_capability_string("svg", web_runtime ? "available" : "unknown");
    add_capability_string("screenshot_capture",
                          web_runtime ? "on_demand" : "unknown");
    add_capability_string("dom_diagnostics",
                          web_runtime ? "on_demand" : "unknown");
    Value khse_preview;
    khse_preview.type = Value::Type::Null;
    capabilities.members.emplace_back("khse_preview", std::move(khse_preview));
    root.members.emplace_back("capabilities", std::move(capabilities));

    if (has_display && !shutting_down)
    {
        Value active;
        active.type = Value::Type::Object;
        const auto add_active_string =
            [&active](const char* key, const std::string& text) {
                Value member;
                member.type = Value::Type::String;
                member.text = text;
                active.members.emplace_back(key, std::move(member));
            };
        const auto add_active_bool =
            [&active](const char* key, bool flag) {
                Value member;
                member.type = Value::Type::Bool;
                member.boolean = flag;
                active.members.emplace_back(key, std::move(member));
            };
        add_active_string("instance_id", status.instance_id);
        add_active_string("artifact_id", status.artifact_id);
        add_active_string("artifact_version", status.artifact_version);
        // DisplayStatus intentionally does not expose the manifest hash; the
        // artifact/version pair is the identity this layer can prove.
        add_active_string("content_hash", "");
        add_active_string("state", status.state);
        add_active_bool("real_first_frame", status.real_first_frame);
        const auto add_active_number =
            [&active](const char* key, double number) {
                Value member;
                member.type = Value::Type::Number;
                member.number = number;
                active.members.emplace_back(key, std::move(member));
            };
        // Last-display facts for the next turn. These are measurements from
        // the current instance, not a live same-turn feed.
        add_active_number("load_ms", status.load_ms);
        add_active_number("first_frame_ms", status.first_frame_ms);
        add_active_number("frames", static_cast<double>(status.frames));
        add_active_number("error_count",
                          static_cast<double>(status.error_count));
        add_active_string("last_error", status.last_error);
        add_active_string("first_frame_source", status.first_frame_source);
        add_active_bool("render_telemetry_available",
                        status.render_telemetry_available);
        root.members.emplace_back("active_display", std::move(active));
    }
    else
    {
        Value active;
        active.type = Value::Type::Null;
        root.members.emplace_back("active_display", std::move(active));
    }

    std::string encoded;
    scene::json::Serialize(root, encoded);
    if (encoded.size() > 16u * 1024u)
    {
        LOG_WARN("Runtime context: encoded record exceeds 16 KiB; not written");
        return;
    }

    std::error_code ignored;
    std::filesystem::create_directories(paths.directory, ignored);
    const std::string path =
        paths.directory + "/visual-runtime-context.json";
    const std::string temporary =
        path + ".tmp." + std::to_string(static_cast<long long>(getpid()));
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file)
        {
            LOG_WARN("Runtime context: cannot open " << temporary);
            return;
        }
        file.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
        file << '\n';
        if (!file)
        {
            LOG_WARN("Runtime context: write failed for " << temporary);
            return;
        }
    }
    ::chmod(temporary.c_str(), 0600);
    if (::rename(temporary.c_str(), path.c_str()) != 0)
    {
        LOG_WARN("Runtime context: rename failed for " << path);
        std::filesystem::remove(temporary, ignored);
        return;
    }
    m_RuntimeContextWritten = true;
}

void AssistantWindow::ReleaseDisplayCandidate()
{
    if (m_DisplayHost != nullptr && !m_DisplayPreparedInstance.empty())
    {
        WriteDisplayStatus(m_DisplayHost->Status(m_DisplayPreparedInstance));
        m_DisplayHost->Discard(m_DisplayPreparedInstance);
    }
    m_DisplayPreparedInstance.clear();
    m_DisplayPreparedKey.clear();
    m_DisplayPreparedTurnId.clear();
}

void AssistantWindow::TearDownDisplay()
{
    ReleaseDisplayCandidate();
    if (m_DisplayHost != nullptr && !m_DisplayInstance.empty())
    {
        // Record the last real state before the instance disappears; the
        // journal then shows failed/dismissed instead of a silent gap.
        WriteDisplayStatus(m_DisplayHost->Status(m_DisplayInstance));
        m_DisplayHost->Dispose(m_DisplayInstance);
    }
    m_DisplayInstance.clear();
    m_DisplayArtifactKey.clear();
    m_DisplayArtifactTurnId.clear();
    m_DisplayEvidenceTurnId.clear();
    m_DisplayEvidenceEpoch = 0;
    m_DisplayRollbackTurnId.clear();
    m_DisplayInputBaseline = 0;
    m_DisplayInputTurnId.clear();
    m_DisplayInputNoted = false;
    m_DisplayPinnedArtifactId.clear();
    m_DisplayPinnedVersion.clear();
    m_DisplayHiddenForTurn = false;
    m_DisplayStatusSignature.clear();
}

void AssistantWindow::WriteDisplayStatus(const display::DisplayStatus& status)
{
    const std::string signature =
        status.instance_id + "\x1f" + status.state + "\x1f"
        + (status.visible ? "1" : "0") + "\x1f" + status.error + "\x1f"
        + status.artifact_version + "\x1f" + status.instance_role + "\x1f"
        + status.switch_basis + "\x1f" + status.first_frame_source + "\x1f"
        + status.first_frame_evidence + "\x1f"
        + std::to_string(status.evidence_epoch) + "\x1f"
        + std::to_string(status.frames);
    if (signature == m_DisplayStatusSignature)
    {
        return;
    }
    m_DisplayStatusSignature = signature;

    const std::filesystem::path root(display::DefaultDisplayRoot());
    const std::filesystem::path directory = root.parent_path();
    if (directory.empty())
    {
        return;
    }
    std::error_code ignored;
    std::filesystem::create_directories(directory, ignored);
    const std::filesystem::path journal =
        directory / "display-status.jsonl";

    using scene::json::Value;
    Value record;
    record.type = Value::Type::Object;
    const auto add_string = [&record](const char* key,
                                      const std::string& text) {
        Value member;
        member.type = Value::Type::String;
        member.text = text;
        record.members.emplace_back(key, std::move(member));
    };
    const auto add_number = [&record](const char* key, double number) {
        Value member;
        member.type = Value::Type::Number;
        member.number = number;
        record.members.emplace_back(key, std::move(member));
    };
    const auto add_bool = [&record](const char* key, bool flag) {
        Value member;
        member.type = Value::Type::Bool;
        member.boolean = flag;
        record.members.emplace_back(key, std::move(member));
    };
    const double now = std::chrono::duration<double>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    add_number("ts", now);
    if (m_Session != nullptr)
    {
        add_string("session_id",
                   m_Session->SessionId().Value().ToString());
    }
    add_string("instance_id", status.instance_id);
    add_string("task_id", status.task_id);
    add_string("artifact_id", status.artifact_id);
    if (!status.artifact_version.empty())
    {
        add_string("artifact_version", status.artifact_version);
    }
    if (!status.instance_role.empty())
    {
        add_string("instance_role", status.instance_role);
    }
    if (!status.switch_basis.empty())
    {
        add_string("switch_basis", status.switch_basis);
        add_bool("real_first_frame", status.real_first_frame);
    }
    add_string("backend", status.backend);
    add_string("state", status.state);
    add_bool("visible", status.visible);
    add_bool("content_verified", status.content_verified);
    if (!status.first_frame_source.empty())
    {
        add_string("first_frame_source", status.first_frame_source);
        add_number("first_frame_ms", status.first_frame_ms);
        // The gate accepts page/host_raf only when a non-empty, non-uniform
        // frame was actually captured. Record that conjunction explicitly so
        // the journal alone can show why a first frame was trusted.
        const bool real_source =
            status.first_frame_source == "page"
            || status.first_frame_source == "host_raf";
        add_bool("first_frame_proven",
                 real_source && status.frames > 0
                     && status.content_verified);
    }
    // What the evidence actually proves. "raf_scheduled" is render-scheduling
    // evidence, not proof of composited pixels; "page_reported" is the page's
    // own claim. The epoch makes stale evidence from an earlier turn visible.
    if (!status.first_frame_evidence.empty()
        && status.first_frame_evidence != "none")
    {
        add_string("first_frame_evidence", status.first_frame_evidence);
    }
    add_number("evidence_epoch", static_cast<double>(status.evidence_epoch));
    add_bool("render_telemetry_available",
             status.render_telemetry_available);
    add_number("frames", static_cast<double>(status.frames));
    if (status.render_telemetry_available)
    {
        add_number("fps", static_cast<double>(status.fps));
        add_number("frame_p50_ms", static_cast<double>(status.frame_p50_ms));
        add_number("frame_p95_ms", static_cast<double>(status.frame_p95_ms));
    }
    if (!status.error.empty())
    {
        add_string("error", status.error);
    }
    std::string encoded;
    scene::json::Serialize(record, encoded);
    std::ofstream file(journal, std::ios::app);
    if (file)
    {
        file << encoded << '\n';
    }
}

void AssistantWindow::SyncDisplayGeometry()
{
    if (m_DisplayHost == nullptr || m_DisplayInstance.empty())
    {
        return;
    }
    display::DisplayStatus status =
        m_DisplayHost->Status(m_DisplayInstance);
    if (status.state == "disposed")
    {
        // A rollback disposed the failed version; the previous one is back on
        // screen. Follow the host instead of treating the stage as empty.
        const std::string foreground = m_DisplayHost->ForegroundId();
        if (foreground.empty())
        {
            m_DisplayInstance.clear();
            m_DisplayArtifactKey.clear();
            m_DisplayArtifactTurnId.clear();
            return;
        }
        LOG_INFO("Display: following foreground after replacement ("
                 << foreground << ")");
        m_DisplayInstance = foreground;
        InstallEscapeInterrupt(foreground);
        status = m_DisplayHost->Status(foreground);
        m_DisplayArtifactKey =
            status.artifact_id + "|" + status.artifact_version;
    }
    WriteDisplayStatus(status);
    // Escape inside the page, an unrecoverable backend failure, or a cancel
    // all end the display. The host decides that; the page cannot close
    // anything else.
    if (status.dismissed || status.state == "failed"
        || status.state == "crashed" || status.state == "cancelled")
    {
        if (status.dismissed)
        {
            LOG_INFO("Display: dismissed by page");
        }
        else
        {
            LOG_WARN("Display: stopped (" << status.state << "): "
                     << status.error);
        }
        m_DisplayHost->Dispose(m_DisplayInstance);
        m_DisplayInstance.clear();
        return;
    }
    const display::DisplaySize size = CurrentDisplaySize();
    if (size.width != m_DisplaySize.width
        || size.height != m_DisplaySize.height
        || size.dpr != m_DisplaySize.dpr)
    {
        m_DisplayHost->Resize(m_DisplayInstance, size);
        m_DisplaySize = size;
    }
}

void AssistantWindow::PollDisplayManifest(double now)
{
    if (m_DisplayManifestPath.empty() || m_DisplayHost == nullptr
        || now < m_NextDisplayPoll)
    {
        return;
    }
    m_NextDisplayPoll = now + 0.5;
    std::error_code error;
    const std::filesystem::file_time_type stamp =
        std::filesystem::last_write_time(m_DisplayManifestPath, error);
    if (error)
    {
        return;
    }
    if (!m_DisplayInstance.empty() && stamp == m_DisplayManifestTime)
    {
        return;
    }
    std::ifstream file(m_DisplayManifestPath, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
    if (text.empty())
    {
        LOG_WARN("Display: " << m_DisplayManifestPath << " is empty");
        return;
    }
    const display::DisplayArtifactParseResult parsed =
        display::ParseDisplayArtifact(text, 128u * 1024u, 64,
                                      8u * 1024u * 1024u);
    if (!parsed.ok)
    {
        LOG_WARN("Display: manifest rejected: " << parsed.error);
        return;
    }
    TearDownDisplay();
    std::string show_error;
    const std::string id = m_DisplayHost->Show(
        parsed.artifact, "pinned", m_Window.GetNativeHandle(),
        CurrentDisplaySize(), show_error);
    if (id.empty())
    {
        LOG_WARN("Display: could not show " << parsed.artifact.artifact_id
                 << ": " << show_error);
        return;
    }
    m_DisplayInstance = id;
    InstallEscapeInterrupt(id);
    m_DisplayHiddenForTurn = false;
    m_DisplaySize = CurrentDisplaySize();
    m_DisplayManifestTime = stamp;
    m_DisplayCaptureDone = false;
    // Pinned mode is a debug seam, not a shortcut around the gate. Keep the
    // artifact's own identity so a reply can be checked against it, and never
    // treat it as the identity of the reply itself.
    m_DisplayPinnedArtifactId = parsed.artifact.artifact_id;
    m_DisplayPinnedVersion = parsed.artifact.version;
    const display::DisplayStatus status = m_DisplayHost->Status(id);
    m_DisplayEvidenceEpoch = status.evidence_epoch;
    m_DisplayEvidenceTurnId.clear();
    WriteDisplayStatus(status);
    LOG_INFO("Display: pinned " << parsed.artifact.artifact_id << " via "
             << parsed.artifact.backend << " (" << id << ")");
}

// The display route is independent of the KHSE route: a payload with a valid
// `display` manifest is shown by its own backend even when no KHSE document
// was installed, and a KHSE-only turn leaves the stage to the renderer.
void AssistantWindow::UpdateTurnDisplay()
{
    if (m_DisplayHost == nullptr || !m_DisplayManifestPath.empty())
    {
        return;
    }
    // While exploring the user is looking at a native scene; a web page that
    // was dismissed or replaced must not pop back over it.
    if (m_Session->Exploring())
    {
        return;
    }
    const AssistantPresentationState& state = m_Session->Presentation();
    const bool failed =
        state.taskPhase == AssistantPresentationState::TaskPhase::Failed
        || state.taskPhase == AssistantPresentationState::TaskPhase::Cancelled;
    const bool working =
        state.taskPhase == AssistantPresentationState::TaskPhase::Accepted
        || state.taskPhase == AssistantPresentationState::TaskPhase::Running;
    // A shown artifact is interactive content, not a transient answer badge:
    // it stays on the stage after the turn goes idle so the user can rotate,
    // zoom and inspect it. It is replaced by the next turn's payload, or
    // disposed when the page dismisses itself.
    //
    // While a new turn is being generated its lastSpeech is cleared. The old
    // artwork must not keep covering the stage through that window: a native
    // web display sits over the GL surface, so the Thinking orb would be
    // invisible behind it and the window would look stuck on the previous
    // answer. Hide the instance instead of disposing it, and restore it if
    // the turn fails or is cancelled.
    if (working && state.lastSpeech.empty())
    {
        // No artifact is displayed before the reply. During the thinking
        // window the stage only holds artwork inherited from an earlier turn,
        // which is hidden (not disposed) so the orb is visible; a failed or
        // cancelled turn restores it.
        const bool own_artwork = !m_DisplayArtifactTurnId.empty()
            && !state.activeTurn.IsNil()
            && m_DisplayArtifactTurnId
                == state.activeTurn.Value().ToString();
        if (!own_artwork && !m_DisplayInstance.empty()
            && !m_DisplayHiddenForTurn)
        {
            if (m_DisplayHost->SetVisible(m_DisplayInstance, false))
            {
                m_DisplayHiddenForTurn = true;
                LOG_INFO("Display: hidden while the new turn is thinking ("
                         << m_DisplayInstance << ")");
            }
        }
        return;
    }
    // A turn that produced no replacement artwork must not leave the stage
    // blank: restore the last valid answer. This covers failure, cancellation
    // and a completed turn without speech or a display payload.
    const bool no_replacement =
        failed
        || (state.taskPhase == AssistantPresentationState::TaskPhase::Completed
            && state.lastSpeech.empty());
    if (no_replacement)
    {
        if (failed)
        {
            // A failed or cancelled turn's unpublished candidate must not stay
            // loaded: the user keeps the last version that actually rendered.
            ReleaseDisplayCandidate();
        }
        if (m_DisplayHiddenForTurn && !m_DisplayInstance.empty()
            && m_DisplayHost->SetVisible(m_DisplayInstance, true))
        {
            m_DisplayHiddenForTurn = false;
            LOG_INFO("Display: restored after the turn produced no artwork ("
                     << m_DisplayInstance << ")");
        }
        return;
    }
    if (state.lastSpeech.empty())
    {
        return;
    }
    if (scene::IsCourtesyExchange(state.lastCommand, state.lastSpeech))
    {
        TearDownDisplay();
        m_DisplayKey.clear();
        return;
    }

    // The turn id is part of the key: the same question asked twice in a row
    // produces the same command and payload, but it is a new turn and its
    // artifact must be shown again rather than treated as already handled.
    //
    // The id is latched instead of read live: the session clears activeTurn
    // when the turn ends (speech finished), which used to change the key
    // mid-turn and re-show the identical artifact. Show() disposes the old
    // native view first, so that second show made the screen flash once right
    // as the voice stopped. Keeping the last non-nil id makes the key stable
    // for the whole turn while still distinguishing a genuinely new one.
    if (!state.activeTurn.IsNil())
    {
        m_DisplayTurnId = state.activeTurn.Value().ToString();
    }
    std::string key = m_DisplayTurnId;
    key.push_back('\x1F');
    key += state.lastCommand;
    key.push_back('\x1F');
    key += state.lastPayloadJson;
    if (m_DisplayKey == key)
    {
        return;
    }
    // Mark the turn handled even when it carries no display: parsing the
    // payload once per turn is enough, and a dismissed artifact must not be
    // shown again for the same reply.
    m_DisplayKey = std::move(key);

    scene::json::Value payload;
    scene::json::ParseLimits limits;
    limits.maxBytes = 96u * 1024u;
    std::string parse_error;
    if (!scene::json::Parse(state.lastPayloadJson, limits, payload,
                            parse_error)
        || payload.type != scene::json::Value::Type::Object)
    {
        TearDownDisplay();
        return;
    }
    const scene::json::Value* display_value =
        scene::json::Find(payload, "display");
    if (display_value == nullptr
        || display_value->type != scene::json::Value::Type::Object)
    {
        LOG_INFO("Display: payload has no display object ("
                 << state.lastPayloadJson.size() << " bytes)");
        // An answer without a replacement artifact ends the previous answer's
        // visual, exactly as before. Atomic switching only applies when there
        // *is* a new version to prepare.
        TearDownDisplay();
        return;
    }
    std::string manifest;
    scene::json::Serialize(*display_value, manifest);
    const std::string task_id = state.activeTurn.IsNil()
        ? m_DisplayTurnId
        : state.activeTurn.Value().ToString();
    // Final-only delivery: the artifact carried by the completed reply is the
    // first and only one this turn may display. Prepare it off screen; the
    // old version keeps the stage until the page reports its first frame.
    std::string stage_error;
    std::string artifact_id;
    std::string version;
    std::string failure_stage;
    if (!StageDisplayArtifact(manifest, task_id, stage_error, &artifact_id,
                              &version, &failure_stage))
    {
        if (!m_DisplayWarned)
        {
            LOG_WARN("Display: could not prepare final artifact: "
                     << stage_error);
            m_DisplayWarned = true;
        }
        if (m_Session != nullptr)
        {
            // The final-only candidate could not be prepared or reactivated.
            // The old version keeps the stage; text and speech are released
            // with a note naming the exact stage that failed.
            m_Session->NoteVisualGateFailed(
                failure_stage.empty() ? "prepare" : failure_stage,
                stage_error, artifact_id, version);
        }
        // The previous artwork was only hidden for the thinking window; no
        // replacement instance exists, so put it back. The stage keeps the
        // last valid picture while the text names the exact failure.
        if (m_DisplayHost != nullptr && m_DisplayHiddenForTurn
            && !m_DisplayInstance.empty()
            && m_DisplayHost->SetVisible(m_DisplayInstance, true))
        {
            m_DisplayHiddenForTurn = false;
            // The turn's own rollback has nothing left to undo: the failed
            // version never got an instance to replace it with.
            m_DisplayRollbackTurnId = task_id;
            LOG_INFO("Display: restored " << m_DisplayInstance
                     << " after the new artwork failed to prepare");
        }
        return;
    }
    m_DisplayWarned = false;
    // Final-only boundary: this exact artifact and version is the one the
    // gate may open for. A different id/version is rejected by the session.
    if (m_Session != nullptr && !artifact_id.empty())
    {
        m_Session->NoteVisualGateCandidate(artifact_id, version, task_id,
                                           "web");
    }
}

bool AssistantWindow::StageDisplayArtifact(const std::string& manifest,
                                           const std::string& task_id,
                                           std::string& error,
                                           std::string* artifact_id,
                                           std::string* version,
                                           std::string* failure_stage)
{
    if (failure_stage != nullptr)
    {
        *failure_stage = "prepare";
    }
    if (m_DisplayHost == nullptr)
    {
        error = "display host is unavailable";
        return false;
    }
    const display::DisplayArtifactParseResult parsed =
        display::ParseDisplayArtifact(manifest, 32u * 1024u, 64,
                                      8u * 1024u * 1024u);
    if (!parsed.ok)
    {
        error = parsed.error;
        return false;
    }
    if (artifact_id != nullptr)
    {
        *artifact_id = parsed.artifact.artifact_id;
    }
    if (version != nullptr)
    {
        *version = parsed.artifact.version;
    }
    // artifact ids are unique per publication; the version makes the key
    // stable even when a publisher reuses an id across turns.
    const std::string key =
        parsed.artifact.artifact_id + "|" + parsed.artifact.version;
    if (!key.empty() && key == m_DisplayPreparedKey)
    {
        // Same candidate already prepared for this same turn: idempotent.
        return true;
    }
    if (!key.empty() && key == m_DisplayArtifactKey
        && !m_DisplayInstance.empty())
    {
        if (task_id == m_DisplayArtifactTurnId
            && m_DisplayEvidenceTurnId == task_id)
        {
            // Same artifact/version repeated inside one turn is idempotent; it
            // must not hide the picture or reload anything.
            return true;
        }
        // Same content identity, new turn identity. The content is already
        // loaded, so reactivate the live instance instead of creating another
        // WebView or reloading resources. The backend starts a fresh evidence
        // epoch: this turn must measure its own first frame.
        std::uint64_t epoch = 0;
        std::string reactivate_error;
        if (!m_DisplayHost->Reactivate(m_DisplayInstance, task_id, epoch,
                                       reactivate_error))
        {
            // The instance is left exactly as it was; the caller turns this
            // into an explicit gate failure while the valid picture stays up.
            if (failure_stage != nullptr)
            {
                *failure_stage = "reactivate";
            }
            error = "same artifact could not be reactivated for this turn: "
                + reactivate_error;
            return false;
        }
        m_DisplayArtifactTurnId = task_id;
        m_DisplayEvidenceTurnId = task_id;
        m_DisplayEvidenceEpoch = epoch;
        m_DisplayHiddenForTurn = false;
        m_DisplayCaptureDone = false;
        m_DisplayInputTurnId = task_id;
        m_DisplayInputBaseline =
            m_DisplayHost->Status(m_DisplayInstance).user_input_events;
        m_DisplayInputNoted = false;
        WriteDisplayStatus(m_DisplayHost->Status(m_DisplayInstance));
        LOG_INFO("Display: reactivated " << key << " for turn " << task_id
                 << " (evidence epoch " << epoch << ")");
        return true;
    }
    // A newer publication replaces the not-yet-shown candidate. The visible
    // version keeps the stage; the host refuses a candidate from another turn.
    ReleaseDisplayCandidate();
    const std::string id = m_DisplayHost->Prepare(
        parsed.artifact, task_id, m_Window.GetNativeHandle(),
        CurrentDisplaySize(), error);
    if (m_Session != nullptr)
    {
        m_Session->NoteVisualPrepare(!id.empty());
    }
    if (id.empty())
    {
        return false;
    }
    m_DisplayPreparedInstance = id;
    m_DisplayPreparedKey = key;
    m_DisplayPreparedTurnId = task_id;
    m_DisplayWarned = false;
    WriteDisplayStatus(m_DisplayHost->Status(id));
    LOG_INFO("Display: prepared " << parsed.artifact.artifact_id
             << " version " << parsed.artifact.version << " via "
             << parsed.artifact.backend << " (" << id << ")");
    return true;
}

void AssistantWindow::PollDisplayPrepared(double now)
{
    (void)now;
    if (m_DisplayHost == nullptr || m_DisplayPreparedInstance.empty())
    {
        return;
    }
    const AssistantPresentationState& state = m_Session->Presentation();
    if (!state.activeTurn.IsNil() && !m_DisplayPreparedTurnId.empty()
        && state.activeTurn.Value().ToString() != m_DisplayPreparedTurnId)
    {
        LOG_INFO("Display: candidate belongs to a previous turn; discarded");
        ReleaseDisplayCandidate();
        return;
    }
    const display::DisplayStatus candidate =
        m_DisplayHost->Status(m_DisplayPreparedInstance);
    if (candidate.state == "failed" || candidate.state == "crashed"
        || candidate.state == "cancelled")
    {
        WriteDisplayStatus(candidate);
        LOG_WARN("Display: candidate " << candidate.artifact_id
                 << " failed (" << candidate.state << "): "
                 << candidate.error << "; keeping the visible version");
        if (m_Session != nullptr)
        {
            // A candidate that failed before showing anything is exactly what
            // the output gate must turn into an honest text+speech answer.
            if (m_Session->VisualGate().required
                && m_Session->VisualGate().Waiting())
            {
                m_Session->NoteVisualGateFailed(
                    "render", candidate.error, candidate.artifact_id,
                    candidate.artifact_version);
            }
            else
            {
                m_Session->NoteVisualRenderFailed();
            }
        }
        ReleaseDisplayCandidate();
        return;
    }
    const display::DisplayActivationResult activation =
        m_DisplayHost->Activate(m_DisplayPreparedInstance);
    if (!activation.ok)
    {
        // Not ready on this frame; the next frame retries. A candidate that
        // died is caught by the status check above.
        return;
    }
    const std::string key = m_DisplayPreparedKey;
    const std::string turn = m_DisplayPreparedTurnId;
    m_DisplayInstance = activation.instance_id;
    InstallEscapeInterrupt(activation.instance_id);
    m_DisplayArtifactKey = key;
    m_DisplayArtifactTurnId = turn;
    m_DisplayPreparedInstance.clear();
    m_DisplayPreparedKey.clear();
    m_DisplayPreparedTurnId.clear();
    m_DisplayHiddenForTurn = false;
    m_DisplaySize = CurrentDisplaySize();
    m_DisplayCaptureDone = false;
    const display::DisplayStatus status =
        m_DisplayHost->Status(activation.instance_id);
    // This instance now measures evidence for this turn and this epoch only.
    m_DisplayEvidenceTurnId = turn;
    m_DisplayEvidenceEpoch = status.evidence_epoch;
    m_DisplayInputTurnId = turn;
    m_DisplayInputBaseline = status.user_input_events;
    m_DisplayInputNoted = false;
    WriteDisplayStatus(status);
    if (m_Session != nullptr)
    {
        m_Session->NoteVisualActivation(activation.real_first_frame,
                                        activation.switch_basis,
                                        status.first_frame_source);
        // The gate opens only on a real frame. Backend readiness and
        // load_fallback are recorded but never release text or speech; the
        // late-evidence poll keeps watching this instance.
        if (m_Session->VisualGate().required)
        {
            const VisualGateStatus& gate = m_Session->VisualGate();
            if (gate.artifactId.empty()
                && !status.artifact_id.empty()
                && !status.artifact_version.empty())
            {
                m_Session->NoteVisualGateCandidate(
                    status.artifact_id, status.artifact_version, turn, "web");
            }
            if (gate.Waiting())
            {
                m_Session->NoteVisualGateFirstFrame(
                    activation.real_first_frame, status.first_frame_source,
                    gate.artifactId, gate.version, gate.turnId);
            }
        }
    }
    LOG_INFO("Display: activated " << status.artifact_id << " version "
             << status.artifact_version << " basis="
             << activation.switch_basis << " real_first_frame="
             << (activation.real_first_frame ? "yes" : "no")
             << (activation.previous_instance_id.empty()
                     ? std::string()
                     : " previous=" + activation.previous_instance_id));
}

// The gate does not trust the activation verdict alone. While it is waiting,
// this poll watches the visible instance for its own measured frame: a page's
// first_frame_ms (source "page") or the host-injected requestAnimationFrame
// probe ("host_raf"). A frame counter alone is not enough - the counter is
// also advanced by the page's own telemetry - so the source must name a real
// measurement. For web surfaces the host must also have found opaque,
// non-uniform content in its own snapshot: rAF keeps running on a blank or
// fully transparent document, and that must not open the gate.
void AssistantWindow::PollVisualGateEvidence()
{
    if (m_Session == nullptr || m_DisplayHost == nullptr
        || m_DisplayInstance.empty())
    {
        return;
    }
    const VisualGateStatus& gate = m_Session->VisualGate();
    if (!gate.required || !gate.Waiting() || gate.turnId.empty())
    {
        return;
    }
    if (m_DisplayArtifactTurnId.empty()
        || m_DisplayArtifactTurnId != gate.turnId)
    {
        return; // an older instance is still visible; nothing to measure
    }
    // The instance must be measuring evidence for this very turn. A reused
    // artifact was reactivated with a fresh epoch, so a report that still
    // carries the previous epoch is not this turn's first frame.
    if (m_DisplayEvidenceTurnId != gate.turnId)
    {
        return;
    }
    const display::DisplayStatus status =
        m_DisplayHost->Status(m_DisplayInstance);
    if (status.evidence_epoch != m_DisplayEvidenceEpoch)
    {
        return; // stale measurement from an earlier epoch
    }
    // Visibility-aware gate: while the window is hidden, minimised or
    // occluded, WebKit suspends the render loop, so a missing first frame
    // says nothing about the artifact. Tell the session to pause the
    // first-frame deadline instead of counting it as a failed render. The
    // session bounds both the pause and the total wall clock and never opens
    // the gate on this report.
    if (!status.visibility_reason.empty())
    {
        m_Session->NoteVisualGateVisibility(
            status.window_verifiable, status.visibility_reason, gate.turnId);
    }
    if (status.state == "failed" || status.state == "crashed"
        || status.state == "cancelled")
    {
        m_Session->NoteVisualGateFailed("render", status.error,
                                        gate.artifactId, gate.version);
        return;
    }
    const bool measured =
        (status.first_frame_source == "page"
         || status.first_frame_source == "host_raf")
        && status.frames > 0 && status.content_verified;
    if (measured)
    {
        m_Session->NoteVisualGateFirstFrame(
            true, status.first_frame_source, gate.artifactId, gate.version,
            gate.turnId);
    }
}

// Real interaction evidence for the turn's display. The backend counts only OS
// pointer/scroll events that landed on the visible web view; the manifest's
// `interaction.controls` list is never read here, so advertising a control and
// actually using one cannot be confused. One observed increase per turn is
// recorded; the baseline was taken when this instance became the turn's
// display, so input that belonged to an earlier answer does not count.
void AssistantWindow::PollVisualInteraction()
{
    if (m_Session == nullptr || m_DisplayHost == nullptr
        || m_DisplayInstance.empty() || m_DisplayInputNoted
        || m_DisplayInputTurnId.empty())
    {
        return;
    }
    const AssistantPresentationState& state = m_Session->Presentation();
    if (state.activeTurn.IsNil()
        || state.activeTurn.Value().ToString() != m_DisplayInputTurnId)
    {
        return; // the turn is over; later inspection belongs to no turn
    }
    const display::DisplayStatus status =
        m_DisplayHost->Status(m_DisplayInstance);
    if (!status.visible
        || status.user_input_events <= m_DisplayInputBaseline)
    {
        return;
    }
    m_DisplayInputNoted = true;
    m_Session->NoteVisualInteraction(true);
    LOG_INFO("Display: real user input (" << status.last_user_input
             << ") on " << m_DisplayInstance << " for turn "
             << m_DisplayInputTurnId);
}

// The output gate failed: the turn's display never proved it painted a first
// frame. When the active version replaced an earlier one, put that earlier
// version back instead of leaving an unverified surface on stage. The host
// keeps the predecessor alive while the new one is unproven, so this works
// even after the 20 s gate deadline. One attempt per failed turn; when no
// predecessor is left, the gate's failure note already says why.
void AssistantWindow::RollbackUnprovenDisplay()
{
    if (m_Session == nullptr || m_DisplayHost == nullptr
        || m_DisplayInstance.empty())
    {
        return;
    }
    const VisualGateStatus& gate = m_Session->VisualGate();
    if (!gate.required || gate.state != VisualGateState::Failed
        || gate.turnId.empty() || gate.turnId == m_DisplayRollbackTurnId)
    {
        return;
    }
    m_DisplayRollbackTurnId = gate.turnId;
    std::string restored_id;
    std::string error;
    if (!m_DisplayHost->RestorePrevious(m_DisplayInstance, restored_id,
                                        error))
    {
        LOG_INFO("Display: no previous version to restore after gate failure ("
                 << error << ")");
        return;
    }
    AdoptRestoredDisplay(restored_id);
    LOG_WARN("Display: restored " << m_DisplayArtifactKey
             << " (reset after " << m_DisplayInstance
             << "); the failed turn keeps the last valid picture");
}

// The restored picture belongs to the earlier turn; the failed or cancelled
// turn must not claim its evidence or input. A later request for the same
// identity reactivates it cleanly with a fresh epoch.
void AssistantWindow::AdoptRestoredDisplay(const std::string& restored_id)
{
    if (m_DisplayHost == nullptr || restored_id.empty())
    {
        return;
    }
    const display::DisplayStatus restored = m_DisplayHost->Status(restored_id);
    m_DisplayInstance = restored_id;
    m_DisplayArtifactKey = restored.artifact_id + "|"
        + restored.artifact_version;
    m_DisplayArtifactTurnId.clear();
    m_DisplayEvidenceTurnId.clear();
    m_DisplayEvidenceEpoch = 0;
    m_DisplayHiddenForTurn = false;
    m_DisplayCaptureDone = false;
    m_DisplayInputTurnId.clear();
    m_DisplayInputNoted = false;
    InstallEscapeInterrupt(restored_id);
    WriteDisplayStatus(restored);
}

// Escape during Thinking/Speaking is the user interrupt. It performs the
// visual half of the cancellation before the session is reset to Idle: the
// turn's unpublished candidate is discarded, an activated-but-unproven
// version gives the stage back to the version it replaced, and a picture that
// was merely hidden for the thinking window is shown again. Then the session
// cancels the task, which clears the gate, stops speech/synthesis and writes
// the "cancelled" timeline record.
void AssistantWindow::CancelActiveTurn()
{
    if (m_Session == nullptr)
    {
        return;
    }
    if (m_DisplayHost != nullptr)
    {
        ReleaseDisplayCandidate();
        if (!m_DisplayInstance.empty())
        {
            const display::DisplayStatus status =
                m_DisplayHost->Status(m_DisplayInstance);
            const std::string turn_id =
                m_Session->Presentation().activeTurn.IsNil()
                    ? std::string()
                    : m_Session->Presentation().activeTurn.Value().ToString();
            const bool own_artwork = !turn_id.empty()
                && m_DisplayArtifactTurnId == turn_id;
            bool handled = false;
            if (own_artwork && !status.real_first_frame)
            {
                std::string restored_id;
                std::string error;
                if (m_DisplayHost->RestorePrevious(m_DisplayInstance,
                                                   restored_id, error))
                {
                    AdoptRestoredDisplay(restored_id);
                    LOG_WARN("Display: restored " << m_DisplayArtifactKey
                             << " (reset after " << m_DisplayInstance
                             << "); the cancelled turn keeps the last valid "
                                "picture");
                    handled = true;
                }
            }
            if (!handled && m_DisplayHiddenForTurn
                && m_DisplayHost->SetVisible(m_DisplayInstance, true))
            {
                m_DisplayHiddenForTurn = false;
                LOG_INFO("Display: restored after the turn was cancelled ("
                         << m_DisplayInstance << ")");
            }
        }
    }
    m_Session->Cancel();
    LOG_INFO("Interaction: turn cancelled by the user; text, speech and the "
             "visual wait are released");
}

void AssistantWindow::InstallEscapeInterrupt(const std::string& instance_id)
{
    if (m_DisplayHost == nullptr || instance_id.empty())
    {
        return;
    }
    m_DisplayHost->SetEscapeHandler(instance_id,
        [this]() { return InterruptFromDisplayKey(); });
}

bool AssistantWindow::InterruptFromDisplayKey()
{
    if (m_Session == nullptr)
    {
        return false;
    }
    const AssistantPresentationState::Phase phase =
        m_Session->Presentation().phase;
    if (phase != AssistantPresentationState::Phase::Thinking
        && phase != AssistantPresentationState::Phase::Speaking)
    {
        // No turn is running: the page keeps its own Escape (close display).
        return false;
    }
    CancelActiveTurn();
    return true;
}

// Pinned manifest mode (KLINA_DISPLAY_MANIFEST) is a debug seam:
// the artifact is already on screen before the turn exists. It still may not
// bypass the output gate. When the reply names exactly the pinned artifact,
// the pinned instance is reactivated for this turn (candidate registration ->
// fresh evidence epoch -> first-frame evidence -> release). Every other case
// is an explicit, explained failure, never a silent wait for the 20 s timeout.
// The pinned identity is compared with the reply's identity; it is never
// substituted for it.
void AssistantWindow::PollPinnedVisualGate()
{
    if (m_DisplayManifestPath.empty() || m_Session == nullptr)
    {
        return;
    }
    const VisualGateStatus& gate = m_Session->VisualGate();
    if (!gate.required || !gate.Waiting()
        || gate.state != VisualGateState::AwaitingDecision
        || gate.turnId.empty())
    {
        return;
    }
    if (m_DisplayHost == nullptr || m_DisplayInstance.empty()
        || m_DisplayPinnedArtifactId.empty())
    {
        // The pinned artifact never reached the stage. Say so now instead of
        // letting the generic decision timeout be the first explanation.
        m_Session->NoteVisualGateFailed(
            "pinned_mode",
            "no pinned display is live; pinned mode cannot satisfy this "
            "turn");
        return;
    }
    const AssistantPresentationState& state = m_Session->Presentation();
    scene::json::Value payload;
    scene::json::ParseLimits limits;
    limits.maxBytes = 96u * 1024u;
    std::string parse_error;
    const scene::json::Value* display = nullptr;
    if (scene::json::Parse(state.lastPayloadJson, limits, payload, parse_error)
        && payload.type == scene::json::Value::Type::Object)
    {
        display = scene::json::Find(payload, "display");
    }
    if (display == nullptr
        || display->type != scene::json::Value::Type::Object)
    {
        m_Session->NoteVisualGateFailed(
            "pinned_mode",
            "pinned display is showing, but the reply names no display "
            "artifact; pinned mode cannot satisfy this turn");
        return;
    }
    std::string artifact_id;
    std::string version;
    scene::json::ReadString(*display, "artifact_id", artifact_id);
    scene::json::ReadString(*display, "version", version);
    if (artifact_id.empty() || version.empty())
    {
        m_Session->NoteVisualGateFailed(
            "pinned_mode",
            "pinned display needs the reply's own artifact_id and "
            "version", artifact_id, version);
        return;
    }
    if (artifact_id != m_DisplayPinnedArtifactId
        || version != m_DisplayPinnedVersion)
    {
        m_Session->NoteVisualGateFailed(
            "pinned_mode",
            "pinned display shows " + m_DisplayPinnedArtifactId + "@"
                + m_DisplayPinnedVersion + " but the reply names "
                + artifact_id + "@" + version, artifact_id, version);
        return;
    }
    if (!m_Session->NoteVisualGateCandidate(artifact_id, version,
                                            gate.turnId, "pinned"))
    {
        // The session rejected the candidate; its own fence/timeout handling
        // owns what happens next. Do not retry every frame.
        return;
    }
    std::uint64_t epoch = 0;
    std::string reactivate_error;
    if (!m_DisplayHost->Reactivate(m_DisplayInstance, gate.turnId, epoch,
                                   reactivate_error))
    {
        m_Session->NoteVisualGateFailed(
            "reactivate",
            "pinned display could not be reactivated: " + reactivate_error,
            artifact_id, version);
        return;
    }
    m_DisplayArtifactTurnId = gate.turnId;
    m_DisplayEvidenceTurnId = gate.turnId;
    m_DisplayEvidenceEpoch = epoch;
    m_DisplayHiddenForTurn = false;
    m_DisplayCaptureDone = false;
    const display::DisplayStatus reactivated =
        m_DisplayHost->Status(m_DisplayInstance);
    m_DisplayInputTurnId = gate.turnId;
    m_DisplayInputBaseline = reactivated.user_input_events;
    m_DisplayInputNoted = false;
    WriteDisplayStatus(reactivated);
    LOG_INFO("Display: pinned artifact reactivated for turn " << gate.turnId
             << " (evidence epoch " << epoch << ")");
}

void AssistantWindow::DrainDisplaySwitchEvents()
{
    if (m_DisplayHost == nullptr)
    {
        return;
    }
    for (const display::DisplaySwitchEvent& event :
         m_DisplayHost->TakeSwitchEvents())
    {
        LOG_INFO("Display switch: "
                 << display::DisplaySwitchKindName(event.kind)
                 << " instance=" << event.instance_id
                 << " previous=" << event.previous_instance_id
                 << " artifact=" << event.artifact_id << "@"
                 << event.artifact_version << " basis="
                 << event.switch_basis << " real_first_frame="
                 << (event.real_first_frame ? "yes" : "no")
                 << " reason=" << event.reason);
        if (event.kind == display::DisplaySwitchKind::RolledBack
            || event.kind == display::DisplaySwitchKind::Degraded)
        {
            // A version that failed inside its stability window is a render
            // failure even though Activate() once succeeded.
            if (m_Session != nullptr)
            {
                if (m_Session->VisualGate().required
                    && m_Session->VisualGate().Waiting())
                {
                    m_Session->NoteVisualGateFailed(
                        "rollback", event.reason, event.artifact_id,
                        event.artifact_version);
                }
                else
                {
                    m_Session->NoteVisualRenderFailed();
                }
            }
            // RollBack() already put the previous version back on screen; the
            // shell only has to follow it. With no previous version the stage
            // is honestly degraded, not "rolled back".
            const std::string foreground = m_DisplayHost->ForegroundId();
            if (!foreground.empty())
            {
                m_DisplayInstance = foreground;
                InstallEscapeInterrupt(foreground);
                const display::DisplayStatus status =
                    m_DisplayHost->Status(foreground);
                m_DisplayArtifactKey =
                    status.artifact_id + "|" + status.artifact_version;
                m_DisplayHiddenForTurn = false;
                WriteDisplayStatus(status);
            }
            else if (event.kind == display::DisplaySwitchKind::Degraded)
            {
                LOG_WARN("Display: new version failed and no previous "
                         "version is left; stage has no artwork");
            }
        }
    }
}

void AssistantWindow::DrainDisplayLifecycleEvents()
{
    if (m_DisplayHost == nullptr)
    {
        return;
    }
    using scene::json::Value;
    for (const display::DisplayLifecycleEvent& event :
         m_DisplayHost->TakeLifecycleEvents())
    {
        LOG_INFO("Display lifecycle: "
                 << display::DisplayLifecycleKindName(event.kind)
                 << " instance=" << event.instance_id
                 << " artifact=" << event.artifact_id << "@"
                 << event.artifact_version
                 << (event.error.empty() ? "" : " error=" + event.error));
        Value record;
        record.type = Value::Type::Object;
        const auto add_string = [&record](const char* key,
                                          const std::string& text) {
            Value member;
            member.type = Value::Type::String;
            member.text = text;
            record.members.emplace_back(key, std::move(member));
        };
        const double now = std::chrono::duration<double>(
                               std::chrono::system_clock::now()
                                   .time_since_epoch())
                               .count();
        Value timestamp;
        timestamp.type = Value::Type::Number;
        timestamp.number = now;
        record.members.emplace_back("ts", std::move(timestamp));
        add_string("event", "lifecycle");
        add_string("lifecycle", display::DisplayLifecycleKindName(event.kind));
        add_string("instance_id", event.instance_id);
        add_string("task_id", event.task_id);
        add_string("artifact_id", event.artifact_id);
        add_string("artifact_version", event.artifact_version);
        if (!event.error.empty())
        {
            add_string("error", event.error);
        }
        std::string encoded;
        scene::json::Serialize(record, encoded);

        const std::filesystem::path directory =
            std::filesystem::path(display::DefaultDisplayRoot()).parent_path();
        if (directory.empty())
        {
            continue;
        }
        std::error_code ignored;
        std::filesystem::create_directories(directory, ignored);
        std::ofstream file(directory / "display-lifecycle.jsonl",
                           std::ios::app);
        if (file)
        {
            file << encoded << '\n';
        }
    }
}

// One scene per turn: the reply that was just produced decides what the
// hologram shows. The scene is dropped as soon as the turn ends, so the next
// question never inherits the previous answer's visuals.
void AssistantWindow::UpdateTurnScene()
{
    if (!m_ScenePath.empty())
    {
        return;
    }
    // A published display owns the stage while it is up: its backend renders
    // the subject in its native format and no KHSE document is built
    // underneath it.
    if (!m_DisplayInstance.empty())
    {
        return;
    }

    // Exploration owns the scene after the turn has ended: the document must
    // stay installed for as long as the user is looking at it. The session
    // exits the phase first (timeout, voice, console switch), and only then
    // does the normal teardown below run.
    if (m_Session->Exploring())
    {
        return;
    }

    const AssistantPresentationState& state = m_Session->Presentation();
    // A final reply carrying a display manifest is shown by its web backend;
    // compiling a native document underneath it would put two subjects on the
    // same stage. The display route owns that turn.
    {
        scene::json::Value payload;
        scene::json::ParseLimits limits;
        limits.maxBytes = 96u * 1024u;
        std::string parse_error;
        if (scene::json::Parse(state.lastPayloadJson, limits, payload,
                               parse_error)
            && payload.type == scene::json::Value::Type::Object)
        {
            const scene::json::Value* display =
                scene::json::Find(payload, "display");
            if (display != nullptr
                && display->type == scene::json::Value::Type::Object)
            {
                return;
            }
        }
    }
    const auto taskPhase = state.taskPhase;
    const bool failed =
        taskPhase == AssistantPresentationState::TaskPhase::Failed
        || taskPhase == AssistantPresentationState::TaskPhase::Cancelled;
    const bool turnActive =
        taskPhase != AssistantPresentationState::TaskPhase::None && !failed;

    // A new turn clears the reply text, so there is nothing to show yet; a
    // failed turn never gets a scene. Both drop the old visual at once.
    if (state.lastSpeech.empty() || failed)
    {
        m_HasScene = false;
        m_HasKhse = false;
        m_Khse.reset();
        m_HasFixed = false;
        m_FixedScene.reset();
        m_SceneKey.clear();
        return;
    }
    if (!turnActive)
    {
        // The turn ended. Hold the scene until the orb has travelled home so
        // the exit is one continuous motion rather than a cut to black.
        if (!m_HasScene || m_OrbDock <= 0.03f)
        {
            m_HasScene = false;
            m_HasKhse = false;
            m_Khse.reset();
            m_HasFixed = false;
            m_FixedScene.reset();
            m_SceneKey.clear();
        }
        return;
    }

    std::string key = state.lastCommand;
    key.push_back('\x1F');
    key += state.lastSpeech;
    // The brain's presentation is part of the scene identity: a new hint for
    // the same reply must rebuild the plan.
    key.push_back('\x1F');
    key += state.lastPayloadJson;
    // A wake-up courtesy reply gets no scene: the orb keeps turning and the
    // session drops into listening. Re-checked every frame because there is no
    // plan to mark this key as handled.
    if (scene::IsCourtesyExchange(state.lastCommand, state.lastSpeech))
    {
        m_HasScene = false;
        m_HasKhse = false;
        m_HasFixed = false;
        m_FixedScene.reset();
        return;
    }
    if (key == m_SceneKey)
    {
        return;
    }

    // Device and weather scenes read only the turn's tool audit and own the
    // turn. Everything else is drawn solely from the brain-authored KHSE
    // document; there is no local template route and no fallback stage.
    if (BuildKhseTurn(state.lastCommand, state.lastSpeech,
                      state.lastPayloadJson))
    {
        m_SceneKey = std::move(key);
        m_SceneStart = m_Window.GetTime();
        m_HasScene = true;
        // The gate now knows exactly which native scene it is waiting for.
        // Its first frame is only evidence after it has actually rendered and
        // the surface has been presented.
        if (m_Session != nullptr && !state.activeTurn.IsNil())
        {
            const std::string artifact =
                m_HasKhse ? std::string("khse") : std::string("home-devices");
            m_Session->NoteVisualGateCandidate(
                artifact, VisualSceneVersion(m_SceneKey),
                state.activeTurn.Value().ToString(),
                m_HasKhse ? "native_khse" : "native_fixed");
        }
        return;
    }
    m_HasKhse = false;
    m_Khse.reset();
    m_HasFixed = false;
    m_FixedScene.reset();

    // KHSE is the only scene protocol. If neither a fixed device/weather scene
    // nor a valid brain document exists, the stage stays empty and the turn is
    // a logged, explicit outcome - never a locally invented template or a 2D
    // card.
    LOG_WARN("Scene: no KHSE document could be installed for this turn ("
             << state.lastCommand.size() << " byte command, "
             << state.lastSpeech.size() << " byte reply); leaving the stage "
             << "empty");
    if (m_Session != nullptr)
    {
        const VisualGateStatus& gate = m_Session->VisualGate();
        if (gate.required && gate.Waiting() && gate.artifactId.empty())
        {
            // The reply claimed a visual (a khse.scene or a home-device
            // command) but nothing can be installed. The old version stays;
            // the answer proceeds with a deterministic note.
            m_Session->NoteVisualGateFailed(
                "build", "no visual scene could be installed");
        }
    }
    m_HasScene = false;
    m_SceneKey = std::move(key);
    m_SceneStart = m_Window.GetTime();
}

bool AssistantWindow::BeginExplorationCamera()
{
    if (!m_HasKhse || m_Khse == nullptr || !m_Khse->prepared.ok)
    {
        return false;
    }
    KhseTurnState& turn = *m_Khse;
    const int width = std::max(1, m_Window.GetWidth());
    const int height = std::max(1, m_Window.GetHeight());
    const float aspect =
        static_cast<float>(width) / static_cast<float>(height);

    // Sample the scene where it is standing when the answer ends: one-shot
    // performances hold their final pose, loops keep their cycle clock but the
    // snapshot only needs to be close enough to place the camera and volumes.
    float time = 0.0f;
    if (turn.startTime >= 0.0)
    {
        time = std::max(0.0f,
                        static_cast<float>(m_Window.GetTime() - turn.startTime));
    }
    const float duration = turn.document.scene.duration;
    if (duration > 1.0e-3f)
    {
        time = std::min(time, duration - 1.0e-3f);
    }

    khse::Pose pose;
    khse::CompileError error;
    if (!khse::EvaluatePose(turn.document, time, pose, &error))
    {
        LOG_WARN("Explore: pose unavailable: " << error.code << ": "
                 << error.message);
        return false;
    }
    khse::CameraState director;
    if (!khse::EvaluateCamera(turn.document, time, aspect, director, &error))
    {
        LOG_WARN("Explore: camera unavailable: " << error.code << ": "
                 << error.message);
        return false;
    }
    khse::ApplyAutoFraming(turn.document, turn.scene, pose, aspect, director);

    khse::Vec3 center{};
    float radius = 0.0f;
    if (!khse::SubjectBounds(turn.document, turn.scene, pose, center, radius)
        || radius <= 1.0e-3f)
    {
        center = khse::Vec3{0.0f, 0.0f, 0.0f};
        radius = 4.0f;
    }

    // Collect collision volumes and pick names from the posed parts. Only
    // parts with real triangles become obstacles: a circle drawn as an orbit
    // edge has an AABB the size of the whole disc, and blocking that would
    // fence the camera out of the system it is meant to explore.
    turn.volumes.clear();
    std::vector<std::string> annotationText(turn.document.objects.size());
    for (const khse::Annotation& annotation : turn.document.annotations)
    {
        if (annotation.anchor.object.empty() || annotation.text.empty())
        {
            continue;
        }
        for (std::size_t index = 0; index < turn.document.objects.size();
             ++index)
        {
            if (turn.document.objects[index].id == annotation.anchor.object)
            {
                if (annotationText[index].empty())
                {
                    annotationText[index] = annotation.text;
                }
                break;
            }
        }
    }

    ExplorationWorld world;
    world.fovDegrees =
        std::clamp(turn.document.camera.fovDegrees, 20.0f, 90.0f);
    world.nearPlane = std::max(0.01f, turn.document.camera.nearPlane);
    world.farPlane = std::max(turn.document.camera.farPlane, radius * 8.0f);
    // Per-scene bounds scaled to the subject: a solar system gets room for the
    // outer orbits, an engine only a couple of body lengths.
    const float extent = std::max(radius * 2.2f, 1.0f);
    world.boundsMin = khse::Vec3{center.x - extent, center.y - extent,
                                 center.z - extent};
    world.boundsMax = khse::Vec3{center.x + extent, center.y + extent,
                                 center.z + extent};
    // A camera sphere scaled to the subject, so clearance reads the same on a
    // 20 m aircraft and a 1 m engine.
    world.safeRadius = std::clamp(radius * 0.02f, 0.02f, 0.5f);

    for (std::size_t i = 0; i < turn.scene.parts.size(); ++i)
    {
        const khse::CompiledPart& part = turn.scene.parts[i];
        if (i >= turn.prepared.parts.size()
            || !turn.prepared.parts[i].mesh
            || part.mesh.indices.empty()
            || part.objectIndex >= pose.world.size()
            || part.objectIndex >= pose.visible.size()
            || pose.visible[part.objectIndex] == 0u)
        {
            continue;
        }
        const std::vector<Vertex>& vertices =
            turn.prepared.parts[i].mesh->vertices;
        if (vertices.empty())
        {
            continue;
        }
        khse::Vec3 low{3.4e38f, 3.4e38f, 3.4e38f};
        khse::Vec3 high{-3.4e38f, -3.4e38f, -3.4e38f};
        const glm::mat4 model =
            hologram::detail::KhseToGlm(pose.world[part.objectIndex]);
        for (const Vertex& vertex : vertices)
        {
            const glm::vec4 world4 = model * glm::vec4(vertex.position, 1.0f);
            low.x = std::min(low.x, world4.x);
            low.y = std::min(low.y, world4.y);
            low.z = std::min(low.z, world4.z);
            high.x = std::max(high.x, world4.x);
            high.y = std::max(high.y, world4.y);
            high.z = std::max(high.z, world4.z);
        }
        const khse::Vec3 size = khse::Sub(high, low);
        if (khse::Length(size) <= 1.0e-3f)
        {
            continue;
        }
        KhseTurnState::ExplorationVolume volume;
        volume.low = low;
        volume.high = high;
        const khse::Object& object = turn.document.objects[part.objectIndex];
        volume.name = annotationText[part.objectIndex].empty()
            ? object.id
            : annotationText[part.objectIndex];
        turn.volumes.push_back(std::move(volume));

        ExplorationCollider collider;
        collider.center = khse::Scale(khse::Add(low, high), 0.5f);
        collider.halfExtents = khse::Scale(size, 0.5f);
        world.colliders.push_back(collider);
    }

    ExplorationCameraSettings settings;
    settings.mouseSensitivity =
        static_cast<float>(std::clamp(m_Experience.mouseSensitivity, 0.02, 1.0));
    settings.invertY = m_Experience.invertY;
    settings.collisionEnabled = m_Experience.collisionEnabled;
    // Movement is scaled with the subject so every scene has a comparable
    // "cross the body in a few seconds" feel. The reference subject radius is
    // 4 world units at the configured 3.0 u/s.
    const float scale = std::clamp(radius / 4.0f, 0.35f, 3.0f);
    settings.moveSpeed =
        static_cast<float>(std::clamp(m_Experience.moveSpeed, 0.2, 20.0))
        * scale;
    settings.sprintMultiplier = static_cast<float>(
        std::clamp(m_Experience.sprintMultiplier, 1.0, 6.0));
    settings.minSpeed = 0.4f * scale;
    settings.maxSpeed = 18.0f * scale;

    m_Explore = std::make_unique<ExplorationCamera>();
    if (!m_Explore->Begin(director, world, settings))
    {
        m_Explore.reset();
        return false;
    }
    m_ExploringCamera = true;
    m_SelectedName.clear();
    m_HoverName.clear();
    m_HudLabel.clear();
    m_HudLabelMix = 0.0f;
    m_HudFade = 0.0f;
    m_HasCursorSample = false;
    ClearExplorationInput();
    LOG_INFO("Explore: entered at (" << director.position.x << ", "
             << director.position.y << ", " << director.position.z
             << ") speed " << settings.moveSpeed << " u/s, "
             << world.colliders.size() << " colliders, timeout "
             << m_Session->ExplorationTimeoutSeconds() << " s");
    return true;
}

void AssistantWindow::EndExplorationCamera()
{
    // Order matters for safety: drop capture and keys first so the next frame
    // cannot move a camera that is about to disappear.
    CapturePointer(false);
    ClearExplorationInput();
    m_Explore.reset();
    m_ExploringCamera = false;
    m_HoverName.clear();
    m_SelectedName.clear();
    m_HudLabel.clear();
    m_HudLabelMix = 0.0f;
    m_HudFade = 0.0f;
    m_HasCursorSample = false;
    LOG_INFO("Explore: left exploration");
}

void AssistantWindow::UpdateExploration(float dt)
{
    // The session decides whether an answer may be explored; the shell only
    // reports the physical fact of a compiled scene being on stage.
    m_Session->SetSceneAvailable(m_HasKhse && m_Khse != nullptr
                                 && m_Khse->prepared.ok);
    // Capture run only: a pinned scene is the answer, so enter Exploring as
    // soon as it is installed. No audio plays, so EndOfSpeech never fires.
    if (m_ForceExplore && !m_ForceExploreEntered && !m_Session->Exploring())
    {
        m_Session->SetExploration(true, 300.0f);
        m_Session->BeginExplorationForDemo();
        // Remember only a successful entry: the first frames can run before
        // the pinned scene finishes preparing, and the seam must keep trying
        // until it has one. After that the real 300 s timeout is observable.
        m_ForceExploreEntered = m_Session->Exploring();
    }
    const bool exploring = m_Session->Exploring();
    if (exploring && !m_ExploringCamera)
    {
        // Scene missing or broken: do not fake an empty exploration. The
        // session's next Update sees no scene and drops to standby by itself.
        if (!BeginExplorationCamera())
        {
            m_Session->SetSceneAvailable(false);
        }
    }
    if (!exploring)
    {
        if (m_ExploringCamera)
        {
            EndExplorationCamera();
        }
        m_HudFade = std::max(0.0f, m_HudFade - dt * 3.0f);
        return;
    }

    if (m_Explore)
    {
        if (m_ExploreAutopilot)
        {
            // §11.3 capture path: hold the handoff shot, approach, then swing
            // about 36 degrees for a side view. These are the same
            // SetMove/Look calls a user's keys and mouse make; the camera and
            // collision code see nothing special.
            m_AutopilotElapsed += dt;
            const float t = m_AutopilotElapsed;
            m_ExploreKeys = ExplorationKeys{};
            m_Session->NoteExplorationActivity();
            if (t >= 1.0f && t < 2.4f)
            {
                m_ExploreKeys.forward = true;
            }
            else if (t >= 2.8f && t < 3.9f)
            {
                // ~36 degrees at the default 0.12 deg/px sensitivity: enough
                // to read the side of the subject while keeping it framed.
                m_Explore->Look(300.0f * dt, 0.0f);
            }
        }
        // Released pointer = paused input. The camera still damps to a stop,
        // but WASD is ignored until the user recaptures.
        const bool inputActive = m_PointerCaptured || m_ExploreAutopilot;
        m_Explore->SetMove(
            inputActive
                ? static_cast<float>(m_ExploreKeys.forward)
                    - static_cast<float>(m_ExploreKeys.back)
                : 0.0f,
            inputActive
                ? static_cast<float>(m_ExploreKeys.right)
                    - static_cast<float>(m_ExploreKeys.left)
                : 0.0f,
            inputActive
                ? static_cast<float>(m_ExploreKeys.up)
                    - static_cast<float>(m_ExploreKeys.down)
                : 0.0f);
        m_Explore->SetSprint(inputActive && m_ExploreKeys.sprint);
        m_Explore->Update(dt);
    }
    m_HoverName = PickExplorationTarget();

    // Local label policy: only the part under the crosshair (or the clicked
    // selection) gets a name, and it fades out when the user looks away. The
    // teaching labels stay a director-camera device; that is the spec's
    // "exploration reduces label density" without letting boxes pile up on a
    // moving camera.
    const std::string& active =
        !m_SelectedName.empty() ? m_SelectedName : m_HoverName;
    if (!active.empty())
    {
        m_HudLabel = active;
        m_HudLabelSelected = !m_SelectedName.empty();
    }
    const float labelTarget = active.empty() ? 0.0f : 1.0f;
    const float labelRate = labelTarget > m_HudLabelMix ? 12.0f : 5.0f;
    m_HudLabelMix +=
        (labelTarget - m_HudLabelMix) * std::min(1.0f, labelRate * dt);
    m_HudFade = std::min(1.0f, m_HudFade + dt * 2.0f);
}

std::string AssistantWindow::PickExplorationTarget() const
{
    if (!m_Khse || !m_Explore || m_Khse->volumes.empty())
    {
        return std::string();
    }
    const int width = std::max(1, m_Window.GetWidth());
    const int height = std::max(1, m_Window.GetHeight());
    const float aspect =
        static_cast<float>(width) / static_cast<float>(height);
    const khse::CameraState camera = m_Explore->CameraState(aspect);
    const khse::Vec3 origin = camera.position;
    const khse::Vec3 forward =
        khse::Normalize(khse::Sub(camera.target, origin));
    const khse::Vec3 right = khse::Normalize(khse::Cross(forward, camera.up));
    const khse::Vec3 up = khse::Cross(right, forward);

    // Captured pointer: the crosshair is the centre of the frame. Released
    // pointer: the ordinary cursor position selects, so hover still works.
    float ndcX = 0.0f;
    float ndcY = 0.0f;
    if (!m_PointerCaptured)
    {
        double cursorX = 0.0;
        double cursorY = 0.0;
        m_Window.GetCursorPos(cursorX, cursorY);
        ndcX = static_cast<float>(cursorX / width * 2.0 - 1.0);
        ndcY = static_cast<float>(1.0 - cursorY / height * 2.0);
    }
    const float tanHalf =
        std::tan(m_Khse->document.camera.fovDegrees * 0.5f
                 * 3.14159265358979323846f / 180.0f);
    const khse::Vec3 direction = khse::Normalize(khse::Add(
        forward, khse::Add(khse::Scale(right, ndcX * tanHalf * aspect),
                           khse::Scale(up, ndcY * tanHalf))));

    float best = 3.4e38f;
    const std::string* bestName = nullptr;
    for (const KhseTurnState::ExplorationVolume& volume : m_Khse->volumes)
    {
        float tEnter = 0.0f;
        float tExit = 0.0f;
        if (!RayAabbEntry(origin, direction, volume.low, volume.high,
                          tEnter, tExit))
        {
            continue;
        }
        if (tEnter < best)
        {
            best = tEnter;
            bestName = &volume.name;
        }
    }
    return bestName != nullptr ? *bestName : std::string();
}

int AssistantWindow::Run()
{
    while (!m_Window.ShouldClose())
    {
        m_Window.PollEvents();

        const double now = m_Window.GetTime();
        const float dt = static_cast<float>(
            std::clamp(now - m_PreviousTime, 0.0, 0.1));
        m_PreviousTime = now;

        PollAppearance(now);
        PollRuntimeHealth(now);
        PollScene(now);
        // Display Host first: a published artifact claims the stage for the
        // turn, so the native scene builder below is skipped instead of
        // compiling a document nobody will see.
        PollDisplayManifest(now);
        UpdateTurnDisplay();
        PollPinnedVisualGate();
        UpdateTurnScene();
        if (m_DisplayHost != nullptr)
        {
            m_DisplayHost->Poll(now);
            PollDisplayPrepared(now);
            DrainDisplaySwitchEvents();
            DrainDisplayLifecycleEvents();
            PollVisualGateEvidence();
            PollVisualInteraction();
            SyncDisplayGeometry();
        }
        // Cheap no-op unless the viewport/display changed or 10 s passed.
        WriteVisualRuntimeContext();

        // Automated demo hook: wake, then speak the weather answer. Used for
        // end-to-end checks of TTS + audio without typing. The voice demo
        // drives the same entry points, so it replaces this hook.
        if (m_AutoDemo && !m_VoiceSim)
        {
            if (!m_AutoWoke && now > 1.0)
            {
                m_AutoWoke = true;
                m_Session->Wake();
            }
            if (!m_AutoSubmitted && now > 1.6)
            {
                m_AutoSubmitted = true;
                // The command is overridable so a harness can check that two
                // different questions really produce two different scenes.
                m_Session->Submit(
                    EnvOr("KLINA_AUTODEMO_COMMAND", "查阅一下今天的天气"));
            }
        }

        if (m_MicAutoArm && !m_MicAutoArmed && m_Microphone && m_MicReady
            && now > 1.5)
        {
            // Diagnostic path for automated checks; SPACE does the same. Wait
            // for the helper's audio device: arming before it is listening
            // would be lost.
            m_MicAutoArmed = true;
            m_Session->Wake();
            m_Microphone->ArmForCommand();
        }

        FeedSimulatedVoice(now);
        if (m_Microphone)
        {
            m_Microphone->Drain();
        }
        const AssistantPresentationState::Phase phase_before =
            m_Session->Presentation().phase;
        m_Session->Update(dt);
        RollbackUnprovenDisplay();
        const AssistantPresentationState::Phase phase_after =
            m_Session->Presentation().phase;
        if (phase_before == AssistantPresentationState::Phase::Listening
            && phase_after == AssistantPresentationState::Phase::Idle)
        {
            // Wake/listen ended locally (timeout or error). Drop any partial
            // capture so it cannot leak into the
            // next session.
            if (m_Microphone)
            {
                m_Microphone->Reset();
            }
            if (m_Voice)
            {
                m_Voice->Reset();
            }
        }
        // After a reply the session reopens listening for a few seconds on
        // its own. Arm the microphone on that edge so the listener can answer
        // again without repeating the wake word; the reset above fires when
        // the window closes and the phase returns to Idle.
        const bool follow_up = m_Session->FollowUpListening();
        if (follow_up && !m_FollowUpArmed)
        {
            m_FollowUpArmed = true;
            if (m_Microphone)
            {
                m_Microphone->ArmForCommand();
            }
        }
        else if (!follow_up)
        {
            m_FollowUpArmed = false;
        }
        // Exploration keeps the microphone live: only actual reply audio
        // mutes capture. Tying this to speakMix would silence the wake word for
        // the whole post-answer session.
        if (m_Microphone)
        {
            m_Microphone->SetMuted(m_Session->AudioPlaying());
        }

        // Free camera, pointer capture and inactivity activity for EXPLORING.
        // Runs after the session Update so a reply that just ended starts
        // exploration in the same frame the phase changes.
        UpdateExploration(dt);

        hologram::HologramFrame frame;
        frame.time = static_cast<float>(now);
        frame.width = m_Window.GetWidth();
        frame.height = m_Window.GetHeight();
        frame.dpr = m_Window.GetContentScale();

        const VisualWeights& visual = m_Session->Visual();
        frame.idleMix = visual.idleMix;
        frame.listenMix = visual.listenMix;
        frame.thinkMix = visual.thinkMix;
        frame.speakMix = visual.speakMix;
        frame.audioLevel = visual.audioLevel;
        frame.activityMix = visual.activityMix;
        frame.errorMix = visual.errorMix;
        frame.effects = m_Effects;

        // Visual-first output gate. The answer text is held while the
        // gate waits for a real first frame; the status line takes its place.
        // Text is released with the visual, speech one short lead later, so
        // the front stage is always visual -> text -> voice. The gate object
        // is a session member and stays valid for the render call below.
        const VisualGateStatus& gate = m_Session->VisualGate();

        // Live reply subtitle. While the gate waits, a deterministic status
        // line is shown instead of the final answer. Once released, the text
        // may still be growing; it is drawn independently of TTS.
        hologram::detail::TextRun replyRun;
        const std::string& liveText = gate.textAllowed
            ? m_Session->Presentation().visibleText
            : gate.statusText;
        if (!liveText.empty() && !m_Session->Presentation().activeTurn.IsNil())
        {
            replyRun.utf8 = liveText;
            replyRun.anchor = glm::vec2(
                static_cast<float>(frame.width) * 0.5f,
                static_cast<float>(frame.height) - 42.0f * frame.dpr);
            replyRun.align = scene::TextAlign::Center;
            replyRun.pixelSize =
                (gate.textAllowed ? 17.0f : 15.0f) * frame.dpr;
            replyRun.maxWidth = static_cast<float>(frame.width) * 0.82f;
            replyRun.maxLines = 4;
            replyRun.color = gate.textAllowed
                ? glm::vec4(0.88f, 0.94f, 1.0f, 0.88f)
                : glm::vec4(0.74f, 0.82f, 0.92f, 0.72f);
            frame.replyText = &replyRun;
        }

        // Visual-only override for screenshots of a single state.
        if (!m_ForcedState.empty())
        {
            frame.idleMix = m_ForcedState == "idle" ? 1.0f : 0.0f;
            frame.listenMix = m_ForcedState == "listen" ? 1.0f : 0.0f;
            frame.thinkMix = m_ForcedState == "think" ? 1.0f : 0.0f;
            frame.speakMix = m_ForcedState == "speak" ? 1.0f : 0.0f;
            frame.audioLevel =
                m_ForcedState == "speak" ? 0.72f : 0.0f;
        }

        // The orb makes room for any scene that is on stage: it shrinks to
        // the answer badge, travels to the top-left, and only then does the
        // scene claim the centre. Ambient scenes used to keep the orb in the
        // middle, where its kernel sat inside the diagram and competed with
        // the answer. Moved by one eased value so entry and exit are mirror
        // images (home first, then grow).
        // A KHSE document is a performance authored against the spoken answer
        // (a 12 s takeoff, a cycle of an engine), so it enters when speaking
        // begins rather than while the brain is still thinking.
        // The gate needs an independent preview mix. A native scene normally
        // enters only when speakMix rises, but speech itself waits for the
        // scene's first frame: without a preview the two would deadlock. The
        // preview stages the same t=0 pose and docks the orb, and survives
        // the short text-before-speech lead so the scene does not blink.
        const bool gateHoldsScene = gate.required
            && gate.state != VisualGateState::Failed
            && (gate.Waiting()
                || (gate.state == VisualGateState::Ready
                    && !m_Session->AudioPlaying()));
        const float gatePreviewMix = gateHoldsScene ? 1.0f : 0.0f;
        const float baseSceneMix = std::max(frame.speakMix, gatePreviewMix);
        const bool sceneOnStage = m_HasScene && (m_HasKhse || m_HasFixed)
            && baseSceneMix > 0.02f;
        const float dockTarget = sceneOnStage ? 1.0f : 0.0f;
        const float dockTau = dockTarget > m_OrbDock ? 0.55f : 0.40f;
        m_OrbDock +=
            (dockTarget - m_OrbDock) * (1.0f - std::exp(-dt / dockTau));
        frame.orbDock = m_OrbDock;

        float sceneMix = 0.0f;
        if (m_HasScene && (m_HasKhse || m_HasFixed))
        {
            sceneMix = baseSceneMix;
            sceneMix *= SmoothStep(0.50f, 0.92f, m_OrbDock);
        }

        // KHSE true-3D turn: sample the compiled document at the turn clock,
        // lay its labels out in screen space, and hand both to the renderer.
        // Only while the scene owns the stage — the renderer does not gate
        // these channels itself, and a stale wireframe must not linger after
        // the orb has travelled home.
        hologram::detail::Frame3D khseFrame;
        // True when a native scene was actually submitted this frame. The
        // gate may only take its evidence after SwapBuffers: RendererFirstFrame
        // and SurfacePresented both have to have happened.
        bool nativeFrameSubmitted = false;
        // Exploration HUD (control hint + hover/selection label). Declared in
        // the loop scope so the renderer's pointer stays valid for the call.
        hologram::detail::KhseAnnotationFrame exploreHud;
        const bool khseOnStage =
            m_HasKhse && m_Khse != nullptr && sceneMix > 0.02f;
        if (khseOnStage)
        {
            KhseTurnState& turn = *m_Khse;
            if (turn.startTime < 0.0)
            {
                turn.startTime = now;
            }
            float khseTime =
                std::max(0.0f, static_cast<float>(now - turn.startTime));
            // Looping documents (the engine cycle) repeat until the turn
            // ends, so the scene clock wraps exactly like PlaybackClock.
            const float khseDuration = turn.document.scene.duration;
            const float spoken = m_Session->SpeechProgress();
            if (turn.document.scene.loop && khseDuration > 1.0e-4f)
            {
                khseTime = std::fmod(khseTime, khseDuration);
            }
            else if (spoken >= 0.0f && khseDuration > 1.0e-3f)
            {
                // One-shot scenes are performances authored against the
                // spoken answer, and the answer usually runs far longer than
                // the authored `duration` (an 8 s diagram against 30 s of
                // speech). Map the clock onto how much of the answer has
                // actually been delivered, so the whole performance spans
                // the speech instead of finishing early and standing still -
                // three quarters of a reply spent on a frozen frame reads as
                // a hung program, not as a composed shot.
                khseTime = std::clamp(spoken, 0.0f, 1.0f)
                    * khseDuration;
                khseTime = std::min(khseTime, khseDuration - 1.0e-3f);
            }
            else if (khseDuration > 1.0e-3f)
            {
                // No spoken clock (silent clip or player without progress):
                // hold the last pose. Stop the clock just inside the duration
                // so the final frame keeps what the author placed at its end.
                khseTime = std::min(khseTime, khseDuration - 1.0e-3f);
            }
            // While the gate waits for proof, the preview shows the authored
            // initial pose. Advancing the performance before the user can see
            // it would spend the opening beat off screen.
            if (gate.required && gate.Waiting())
            {
                khseTime = 0.0f;
            }
            const int width = m_Window.GetWidth();
            const int height = m_Window.GetHeight();
            const float dpr = m_Window.GetContentScale();

            hologram::detail::KhseFrameOptions khseOptions;
            khseOptions.width = width;
            khseOptions.height = height;
            khseOptions.dpr = dpr;
            khseOptions.quality =
                hologram::detail::KhseQualityFromEnvironment();
            // Exploration replaces the director shot with the free camera. The
            // state is a local so it stays valid for the duration of Submit.
            khse::CameraState exploreCamera;
            if (m_Session->Exploring() && m_ExploringCamera && m_Explore)
            {
                const float aspect = static_cast<float>(width)
                    / static_cast<float>(std::max(height, 1));
                exploreCamera = m_Explore->CameraState(aspect);
                khseOptions.cameraOverride = &exploreCamera;
            }
            std::string error;
            if (!hologram::detail::SubmitKhseScene(
                    turn.document, turn.scene, turn.prepared,
                    khseTime, khseOptions, khseFrame, &error))
            {
                if (!turn.warnedSubmit)
                {
                    LOG_WARN("KHSE: submit failed: " << error);
                    turn.warnedSubmit = true;
                }
            }
            else
            {
                frame.extra3d = &khseFrame;
                frame.blackBackdrop = true;
                nativeFrameSubmitted = true;

                // Teaching labels are placed against the director camera. Once
                // exploration owns the view their boxes would be anchored to a
                // shot nobody is looking through, so the HUD keeps only the
                // hovered/selected object's name and the label density drops.
                if (!m_Session->Exploring() && !turn.scene.annotations.empty())
                {
                    if (turn.metricsFont != m_AppliedFont)
                    {
                        std::string metricsError;
                        if (!hologram::detail::LoadTextAtlasMetricsForPack(
                                hologram::detail::AssetRegistry::DefaultRoot(),
                                m_AppliedFont, turn.metrics, metricsError))
                        {
                            LOG_WARN("KHSE: text metrics unavailable: "
                                     << metricsError);
                        }
                        turn.metricsFont = m_AppliedFont;
                    }
                    hologram::detail::KhseAnnotationLayoutOptions
                        annotationOptions;
                    annotationOptions.width = width;
                    annotationOptions.height = height;
                    annotationOptions.dpr = dpr;
                    const float aspect = static_cast<float>(width)
                        / static_cast<float>(std::max(height, 1));
                    const bool keepOutOk =
                        hologram::detail::KhseSubjectKeepOut(
                            turn.document, turn.scene, khseTime, aspect,
                            width, height, 10.0f * dpr,
                            annotationOptions.keepOut);
                    std::string annotationError;
                    if (!keepOutOk
                        || !turn.annotationManager.Layout(
                            turn.document, khseTime, aspect, turn.metrics,
                            annotationOptions, turn.annotations,
                            &annotationError))
                    {
                        if (!turn.warnedAnnotations)
                        {
                            LOG_WARN("KHSE: annotations failed"
                                     << (annotationError.empty()
                                             ? std::string()
                                             : ": " + annotationError));
                            turn.warnedAnnotations = true;
                        }
                    }
                    else if (turn.annotations.onScreenCount > 0)
                    {
                        frame.khseText = &turn.annotations;
                    }
                }

                // Exploration HUD: scene name, one fading control line and,
                // at most, one hovered/selected object name. The director's
                // annotation frame is deliberately not inherited: those boxes
                // were placed for a camera nobody is looking through, and
                // pinning them on screen is exactly the "labels piled up on a
                // fixed layer" failure the exploration mode must avoid. A part
                // gets its local name only while it is under the crosshair (or
                // selected), and the tag fades out when the user looks away.
                if (m_Session->Exploring() && m_ExploringCamera)
                {
                    const float fade = m_HudFade;
                    if (fade > 0.01f)
                    {
                        if (!turn.document.scene.title.empty())
                        {
                            hologram::detail::TextRun title;
                            title.utf8 = turn.document.scene.title;
                            title.anchor = glm::vec2(
                                static_cast<float>(width) * 0.5f,
                                40.0f * dpr);
                            title.align = scene::TextAlign::Center;
                            title.pixelSize = 16.0f * dpr;
                            // Center alignment measures from the anchor only
                            // when maxWidth is 0; a wrapping box would put the
                            // centred line at anchor + (maxWidth - width) / 2
                            // and push a short title to the right edge.
                            title.maxWidth = 0.0f;
                            title.maxLines = 1;
                            title.color = glm::vec4(0.80f, 0.90f, 1.0f,
                                                    0.55f * fade);
                            exploreHud.runs.push_back(std::move(title));
                        }

                        hologram::detail::TextRun hint;
                        hint.utf8 = (m_PointerCaptured || m_ExploreAutopilot)
                            ? "鼠标 视角 · WASD 移动 · Space/Ctrl 升降 · "
                              "Shift 加速 · 滚轮 调速 · Esc 释放鼠标"
                            : "点击画面或按 Esc 重新捕获鼠标 · "
                              "直接说话即可提问";
                        hint.anchor = glm::vec2(24.0f * dpr,
                                                static_cast<float>(height)
                                                    - 30.0f * dpr);
                        hint.align = scene::TextAlign::Left;
                        hint.pixelSize = 14.0f * dpr;
                        hint.maxWidth = static_cast<float>(width) - 48.0f * dpr;
                        hint.maxLines = 1;
                        hint.color =
                            glm::vec4(0.62f, 0.82f, 1.0f, 0.72f * fade);
                        exploreHud.runs.push_back(std::move(hint));

                        // Teaching labels stay readable in exploration, but
                        // only the few nearest to the free camera: a fixed
                        // pile would contradict the reduced-density rule as
                        // much as removing them entirely. Anchors and leaders
                        // are projected through the exploration camera, and
                        // the posed objects still track the scene clock.
                        if (turn.metricsFont != m_AppliedFont)
                        {
                            std::string metricsError;
                            if (!hologram::detail::LoadTextAtlasMetricsForPack(
                                    hologram::detail::AssetRegistry::DefaultRoot(),
                                    m_AppliedFont, turn.metrics, metricsError))
                            {
                                LOG_WARN("KHSE: text metrics unavailable: "
                                         << metricsError);
                            }
                            turn.metricsFont = m_AppliedFont;
                        }
                        khse::Pose labelPose;
                        if (khse::EvaluatePose(turn.document, khseTime,
                                               labelPose))
                        {
                            struct LabelCandidate
                            {
                                float distance = 0.0f;
                                std::size_t index = 0;
                            };
                            std::vector<LabelCandidate> candidates;
                            for (std::size_t i = 0;
                                 i < turn.document.annotations.size(); ++i)
                            {
                                const khse::Annotation& annotation =
                                    turn.document.annotations[i];
                                if (annotation.type == "scene_title"
                                    || annotation.anchor.object.empty()
                                    || !hologram::detail::
                                           KhseAnnotationVisibleAt(
                                               turn.document, annotation,
                                               khseTime))
                                {
                                    continue;
                                }
                                for (std::size_t o = 0;
                                     o < turn.document.objects.size(); ++o)
                                {
                                    if (turn.document.objects[o].id
                                        != annotation.anchor.object)
                                    {
                                        continue;
                                    }
                                    if (o >= labelPose.world.size())
                                    {
                                        break;
                                    }
                                    const khse::Mat4& matrix = labelPose.world[o];
                                    const khse::Vec3 origin{
                                        matrix.m[12], matrix.m[13],
                                        matrix.m[14]};
                                    candidates.push_back(
                                        {khse::Length(khse::Sub(
                                             origin, exploreCamera.position)),
                                         i});
                                    break;
                                }
                            }
                            // Four labels at most, nearest first. The budget
                            // is the "reduced density" the exploration mode
                            // promises; the hover/selection tag adds at most
                            // one more name under the crosshair.
                            constexpr std::size_t kLabelBudget = 4;
                            std::sort(candidates.begin(), candidates.end(),
                                      [](const LabelCandidate& left,
                                         const LabelCandidate& right)
                                      {
                                          return left.distance < right.distance;
                                      });
                            if (candidates.size() > kLabelBudget)
                            {
                                candidates.resize(kLabelBudget);
                            }
                            if (!candidates.empty())
                            {
                                khse::Document focused = turn.document;
                                focused.annotations.clear();
                                for (const LabelCandidate& candidate :
                                     candidates)
                                {
                                    focused.annotations.push_back(
                                        turn.document.annotations[
                                            candidate.index]);
                                }
                                const float labelAspect =
                                    static_cast<float>(width)
                                    / static_cast<float>(std::max(height, 1));
                                hologram::detail::
                                    KhseAnnotationLayoutOptions labelOptions;
                                labelOptions.width = width;
                                labelOptions.height = height;
                                labelOptions.dpr = dpr;
                                labelOptions.camera = &exploreCamera;
                                if (!hologram::detail::KhseSubjectKeepOut(
                                        turn.document, turn.scene, khseTime,
                                        labelAspect, width, height,
                                        10.0f * dpr, labelOptions.keepOut,
                                        &exploreCamera))
                                {
                                    labelOptions.keepOut.clear();
                                }
                                // The scene name is a fixed band at the top
                                // of the frame drawn by a different layer, so
                                // the label solver cannot see it. Reserve the
                                // band explicitly: a teaching label stacked
                                // over the title (the engine's 火花塞 did) is
                                // unreadable even when the two boxes never
                                // formally collide.
                                if (!turn.document.scene.title.empty())
                                {
                                    hologram::detail::TextRun titleMeasure;
                                    titleMeasure.utf8 = turn.document.scene.title;
                                    titleMeasure.anchor = glm::vec2(
                                        static_cast<float>(width) * 0.5f,
                                        40.0f * dpr);
                                    titleMeasure.align = scene::TextAlign::Center;
                                    titleMeasure.pixelSize = 16.0f * dpr;
                                    titleMeasure.maxWidth = 0.0f;
                                    titleMeasure.maxLines = 1;
                                    const hologram::detail::TextLayout measured =
                                        hologram::detail::LayoutText(
                                            turn.metrics, titleMeasure);
                                    const float pad = 8.0f * dpr;
                                    labelOptions.keepOut.push_back(glm::vec4(
                                        static_cast<float>(width) * 0.5f
                                            - measured.width * 0.5f - pad,
                                        40.0f * dpr - pad,
                                        measured.width + 2.0f * pad,
                                        measured.height + 2.0f * pad));
                                }
                                hologram::detail::KhseAnnotationFrame labels;
                                std::string labelError;
                                if (hologram::detail::LayoutKhseAnnotations(
                                        focused, khseTime, labelAspect,
                                        turn.metrics, labelOptions, labels,
                                        &labelError))
                                {
                                    for (hologram::detail::TextRun& run :
                                         labels.runs)
                                    {
                                        run.color.a *= fade;
                                        exploreHud.runs.push_back(
                                            std::move(run));
                                    }
                                    for (hologram::detail::KhseAnnotationLeader&
                                             leader : labels.leaders)
                                    {
                                        leader.color.a *= fade;
                                        exploreHud.leaders.push_back(leader);
                                    }
                                }
                                else if (!labelError.empty())
                                {
                                    LOG_WARN("KHSE: exploration labels failed: "
                                             << labelError);
                                }
                            }
                        }

                        if (!m_HudLabel.empty() && m_HudLabelMix > 0.01f)
                        {
                            hologram::detail::TextRun tag;
                            tag.utf8 =
                                (m_HudLabelSelected ? "选中 · " : "")
                                + m_HudLabel;
                            tag.anchor = glm::vec2(
                                static_cast<float>(width) * 0.5f,
                                static_cast<float>(height) * 0.5f
                                    + 26.0f * dpr);
                            tag.align = scene::TextAlign::Center;
                            tag.pixelSize = 15.0f * dpr;
                            tag.maxWidth = static_cast<float>(width) * 0.6f;
                            tag.maxLines = 2;
                            tag.color = glm::vec4(0.85f, 0.93f, 1.0f,
                                                  0.85f * fade
                                                      * m_HudLabelMix);
                            exploreHud.runs.push_back(std::move(tag));
                        }
                    }
                    frame.khseText = &exploreHud;
                }
            }
        }

        // Fixed scene: the home-device constellation or the weather diorama.
        // Same staging as a KHSE turn (the orb has docked, the scene owns the
        // centre), but the renderer draws it from the facts collected at turn
        // start. The turn clock drives the badge ignition once per reply.
        if (m_HasFixed && m_FixedScene && sceneMix > 0.02f)
        {
            m_FixedScene->mix = sceneMix;
            m_FixedScene->time = static_cast<float>(now);
            m_FixedScene->sceneTime =
                (gate.required && gate.Waiting())
                ? 0.0f
                : std::max(0.0f, static_cast<float>(now - m_SceneStart));
            m_FixedScene->dock = m_OrbDock;
            frame.fixedScene = m_FixedScene.get();
            frame.blackBackdrop = true;
            nativeFrameSubmitted = true;
        }

        m_Renderer->Render(frame);

        if (!m_CaptureDir.empty() && now >= m_NextCaptureAt)
        {
            char name[64] = {};
            std::snprintf(name, sizeof(name), "/frame_%05d.bmp",
                          m_CaptureIndex);
            m_Renderer->SaveScreenshot(m_CaptureDir + name);
            if (m_CaptureTimes.is_open())
            {
                // Flush per frame: the process is routinely stopped with a
                // signal after capture, which would otherwise truncate the
                // buffered manifest and desynchronise the sequence.
                m_CaptureTimes << m_CaptureIndex << "," << now << "\n";
                m_CaptureTimes.flush();
            }
            ++m_CaptureIndex;
            m_NextCaptureAt = now + m_CaptureInterval;
        }

        // A web display is a native WKWebView surface, so the GL screenshot
        // cannot see it. KLINA_DISPLAY_CAPTURE asks the backend for its own
        // snapshot (PNG) instead, through the same Display Host capture path
        // used by the preview tools.
        if (!m_DisplayCaptureDone && !m_DisplayCapturePath.empty()
            && !m_DisplayInstance.empty() && now >= m_DisplayCaptureAt)
        {
            std::string capture_error;
            if (m_DisplayHost->Capture(m_DisplayInstance,
                                       m_DisplayCapturePath,
                                       capture_error))
            {
                LOG_INFO("Display: captured " << m_DisplayCapturePath);
                if (m_QuitAfterCapture)
                {
                    m_Window.SetShouldClose();
                }
            }
            else
            {
                LOG_WARN("Display: capture failed: " << capture_error);
            }
            // One attempt per instance: a capture that cannot succeed now
            // would fail every frame and flood the log.
            m_DisplayCaptureDone = true;
        }

        if (!m_CaptureDone && !m_CapturePath.empty()
            && now >= m_CaptureAt)
        {
            m_Renderer->SaveScreenshot(m_CapturePath);
            m_CaptureDone = true;
            if (m_QuitAfterCapture)
            {
                m_Window.SetShouldClose();
            }
        }

        if (m_AutoExitAfter > 0.0f && now >= m_AutoExitAfter)
        {
            m_Window.SetShouldClose();
        }

        m_Window.SwapBuffers();

        // Native first-frame evidence, taken only after the surface was
        // presented. A submitted scene that never reached SwapBuffers does
        // not count, and the placeholder native_opengl backend never renders
        // at all, so it can never open the gate.
        if (nativeFrameSubmitted && m_Session != nullptr)
        {
            const VisualGateStatus& nativeGate = m_Session->VisualGate();
            if (nativeGate.required && nativeGate.Waiting()
                && !nativeGate.artifactId.empty())
            {
                LOG_INFO("Visual gate: native RendererFirstFrame + "
                         "SurfacePresented (" << nativeGate.artifactId
                         << "|" << nativeGate.version << ")");
                m_Session->NoteVisualGateFirstFrame(
                    true, "native_gl_swap", nativeGate.artifactId,
                    nativeGate.version, nativeGate.turnId);
            }
        }
    }

    LOG_INFO("Assistant: exit");
    return 0;
}

} // namespace klina::app
