#include "apps/assistant/DefaultAssistant.h"

#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "apps/assistant/InProcessAssistantClient.h"
#include "apps/assistant/TurnService.h"
#include "apps/assistant/skills/SkillRouter.h"
#include "apps/assistant/skills/ToolLightSkill.h"
#include "apps/assistant/skills/WeatherSkill.h"
#include "apps/assistant/voice/AudioPlayer.h"
#include "apps/assistant/voice/KokoroSynthesizer.h"
#include "apps/assistant/voice/SaySynthesizer.h"
#include "frontend/scene/SceneJson.h"
#include "klina/client/IAssistantClient.h"
#include "klina/client_ipc/DaemonAssistantClient.h"
#include "klina/common/Log.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/intelligence/AssistantConfig.h"
#include "klina/ipc/RuntimePaths.h"
#include "klina/home/SimulatorAdapter.h"
#include "klina/home_tools/HomeTools.h"
#include "klina/security/Audit.h"
#include "klina/security/CommandJournal.h"
#include "klina/security/EmergencyStop.h"
#include "klina/security/PermissionRevocation.h"
#include "klina/tools/PolicyEngine.h"
#include "klina/tools/ProcessDispatchCoordinator.h"
#include "klina/tools/ToolExecutor.h"
#include "klina/tools/ToolRegistry.h"

namespace klina::app
{

namespace
{

// Owns every object the executor references. It is shared with TurnService so
// the runtime outlives the client and GUI. The demo runtime uses only the
// simulator gateway and the demo policy; there is no real HA path or network
// client here.
class DemoToolRuntime final : public domain::IToolInvoker
{
public:
    DemoToolRuntime()
        : m_Policy(tools::PolicyProfile::Demo)
        , m_Dispatch(m_Stop, m_Revocation)
    {
        auto gateway = std::make_shared<home::SimulatorAdapter>();
        for (domain::RegisteredTool& tool : home_tools::CreateHomeTools(gateway))
        {
            const common::Result<void> registered =
                m_Registry.Register(std::move(tool));
            if (!registered.ok())
            {
                throw std::runtime_error(
                    "duplicate home tool: " + registered.GetError().message);
            }
        }

        m_Executor = std::make_unique<tools::ToolExecutor>(
            tools::ToolExecutor::Dependencies{
                m_Registry, m_Registry, m_Policy, m_Journal, m_Audit,
                m_Stop, m_Revocation, m_Dispatch});

        m_Identity.id =
            domain::PrincipalId(common::Uuid::Generate());
        m_Identity.display_name = "local-owner";
        m_Identity.permission_version = m_Revocation.Version(m_Identity.id);
        m_Stop.Attach(&m_Dispatch);
    }

    ~DemoToolRuntime() override { m_Stop.Detach(&m_Dispatch); }

    common::Result<domain::ToolCallReceipt> Submit(
        const domain::ToolSubmitRequest& request) override
    {
        return m_Executor->Submit(request);
    }

    common::Result<domain::ToolCallReceipt> RetryCommand(
        const domain::RetryCommandRequest& request) override
    {
        return m_Executor->RetryCommand(request);
    }

    const domain::Principal& Identity() const { return m_Identity; }

private:
    tools::ToolRegistry m_Registry;
    tools::PolicyEngine m_Policy;
    security::InMemoryAuditRepository m_Audit;
    security::InMemoryCommandJournal m_Journal;
    security::EmergencyStopController m_Stop;
    security::PermissionRevocationRegistry m_Revocation;
    tools::ProcessDispatchCoordinator m_Dispatch;
    std::unique_ptr<tools::ToolExecutor> m_Executor;
    domain::Principal m_Identity;
};

std::unique_ptr<client::IAssistantClient> MakeAssistantClient()
{
    // The desktop and the web console share one daemon: turns submitted from
    // either side land in the same task store, audit trail and event stream.
    // The daemon owns the only tool executor and write path; the desktop only
    // holds the local daemon token. When no daemon socket/token exists the
    // self-contained in-process demo still runs, and KLINA_BACKEND=inprocess
    // forces it even with a daemon present.
    const char* backend = std::getenv("KLINA_BACKEND");
    const std::string mode = backend != nullptr ? backend : "";
    const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();
    const bool demo_only = mode == "inprocess" || mode == "demo";
    const bool daemon_ready =
        ::access(paths.socket_path.c_str(), F_OK) == 0
        && ::access(paths.token_path.c_str(), R_OK) == 0;
    if (!demo_only && (mode == "daemon" || daemon_ready))
    {
        client_ipc::DaemonClientOptions options;
        options.paths = paths;
        // Paired with the daemon's KLINA_TURN_STREAM flag. Default off keeps
        // the buffered contract and adds no extra IPC traffic.
        const char* stream = std::getenv("KLINA_TURN_STREAM");
        if (stream != nullptr && std::string(stream) == "1")
        {
            options.stream_poll_interval =
                std::chrono::milliseconds(50);
            LOG_INFO("Backend: ephemeral turn streaming enabled");
        }
        LOG_INFO("Backend: local daemon (" << paths.directory << ")");
        return std::make_unique<client_ipc::DaemonAssistantClient>(
            std::move(options));
    }
    LOG_INFO("Backend: in-process demo skills");

    auto tool_runtime = std::make_shared<DemoToolRuntime>();
    std::vector<std::unique_ptr<skills::ISkill>> skills;
    skills.push_back(std::make_unique<skills::WeatherSkill>());
    skills.push_back(std::make_unique<skills::ToolLightSkill>());
    return std::make_unique<InProcessAssistantClient>(TurnService(
        skills::SkillRouter(std::move(skills)), tool_runtime,
        tool_runtime->Identity()));
}

std::unique_ptr<voice::ISpeechSynthesizer> MakeSynthesizer()
{
    // Klina's selected voice is Kokoro zf_001 (24 kHz Chinese female). It is
    // the default when the local venv/script are installed; KLINA_TTS_ENGINE=say
    // forces the macOS system voice (Tingting) for machines without Kokoro.
    const char* engine = std::getenv("KLINA_TTS_ENGINE");
    const bool force_say =
        engine != nullptr && std::string(engine) == "say";
    const voice::KokoroSynthesizer::Config kokoro =
        voice::KokoroSynthesizer::DefaultConfig();
    const bool kokoro_ready =
        ::access(kokoro.pythonPath.c_str(), X_OK) == 0
        && ::access(kokoro.scriptPath.c_str(), R_OK) == 0;
    if (!force_say && kokoro_ready)
    {
        LOG_INFO("TTS: Kokoro (" << kokoro.voiceId << ")");
        return std::make_unique<voice::KokoroSynthesizer>(kokoro);
    }
    if (!force_say && engine != nullptr && std::string(engine) == "kokoro")
    {
        LOG_WARN("TTS: Kokoro is not installed at " << kokoro.pythonPath
                 << "; falling back to the system voice");
    }
    const voice::SaySynthesizer::Config config =
        voice::SaySynthesizer::DefaultConfig();
    LOG_INFO("TTS: macOS system voice (" << config.voice << ")");
    return std::make_unique<voice::SaySynthesizer>(config);
}

// Font selection is additive to the shared appearance object. That object is
// owned by modules/intelligence, which is frozen for this phase, so the
// composition root reads the one optional key directly instead of widening the
// module. Any malformed file or unknown value leaves the default atlas active
// (TextAtlas normalizes the name), matching the lenient appearance contract.
std::string ReadConfiguredFont(const std::string& runtimeDir)
{
    std::ifstream in(runtimeDir + "/assistant.json", std::ios::binary);
    if (!in)
    {
        return {};
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    if (text.size() > 256u * 1024u)
    {
        return {};
    }

    klina::scene::json::ParseLimits limits;
    limits.maxBytes = 256u * 1024u;
    limits.maxDepth = 32;
    limits.maxArrayElements = 4096;
    limits.maxObjectMembers = 4096;

    klina::scene::json::Value root;
    std::string error;
    if (!klina::scene::json::Parse(text, limits, root, error))
    {
        return {};
    }
    const klina::scene::json::Value* appearance =
        klina::scene::json::Find(root, "appearance");
    if (appearance == nullptr
        || appearance->type != klina::scene::json::Value::Type::Object)
    {
        return {};
    }
    std::string font;
    if (!klina::scene::json::ReadString(*appearance, "font", font))
    {
        return {};
    }
    return font;
}

// Read on every poll (about once a second). The web console writes
// assistant.json, so a voice or font chosen there reaches this window without
// a restart. Environment variables win, for offline demos.
AppearanceSettings ReadAppearance()
{
    AppearanceSettings settings;
    settings.voice = "zf_001";
    const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();
    const common::Result<intelligence::AssistantBook> book =
        intelligence::LoadAssistantBook(paths.directory);
    if (book.ok())
    {
        settings.voice = book.Value().appearance.voice;
        settings.subtitles = book.Value().appearance.subtitles;
        const intelligence::AssistantEffects& effects =
            book.Value().appearance.effects;
        settings.effects.coreGlow = effects.coreGlow;
        settings.effects.highlightCore = effects.highlightCore;
        settings.effects.horizontalStreak = effects.horizontalStreak;
        settings.effects.verticalPillar = effects.verticalPillar;
        settings.effects.energyRays = effects.energyRays;
        settings.effects.highlightBrightness =
            static_cast<float>(effects.highlightBrightness);
        settings.effects.highlightSize =
            static_cast<float>(effects.highlightSize);

        // Experience is presentation policy. The desktop applies a negative
        // or unknown mode as standard, so an old or hand-edited file can never
        // leave the window waiting for input it cannot accept.
        const intelligence::AssistantExperience& experience =
            book.Value().experience;
        ExperienceSettings& out = settings.experience;
        out.revision = experience.revision;
        out.postAnswerMode = experience.postAnswerMode;
        out.inactivityTimeoutSeconds =
            experience.exploration.inactivityTimeoutSeconds;
        out.mouseSensitivity = experience.exploration.mouseSensitivity;
        out.moveSpeed = experience.exploration.moveSpeed;
        out.sprintMultiplier = experience.exploration.sprintMultiplier;
        out.invertY = experience.exploration.invertY;
        out.collisionEnabled = experience.exploration.collisionEnabled;
        out.exploration = experience.postAnswerMode
                == intelligence::kPostAnswerExploration
            && experience.exploration.enabled;

        // Echo what is actually applied. The console reads this file to show
        // "已生效" instead of guessing. `seen_at_ms` is refreshed at most
        // every ten seconds so an open window is distinguishable from a
        // closed one without writing the disk once per frame.
        static std::int64_t lastAckMs = 0;
        static std::int64_t lastAckRevision = -2;
        const std::int64_t nowMs = common::UnixMillis(common::Now());
        if (experience.revision != lastAckRevision
            || nowMs - lastAckMs >= 10000)
        {
            intelligence::AssistantExperienceAck ack;
            ack.revision = experience.revision;
            ack.mode = experience.postAnswerMode;
            ack.applied_at_ms =
                experience.revision == lastAckRevision ? lastAckMs : nowMs;
            ack.seen_at_ms = nowMs;
            const common::Result<void> written =
                intelligence::WriteAssistantExperienceAck(paths.directory,
                                                          ack);
            if (written.ok())
            {
                lastAckMs = nowMs;
                lastAckRevision = experience.revision;
            }
        }
    }
    settings.font = ReadConfiguredFont(paths.directory);
    const char* voice = std::getenv("KLINA_TTS_VOICE");
    if (voice != nullptr && voice[0] != '\0')
    {
        settings.voice = voice;
    }
    const char* font = std::getenv("KLINA_FONT");
    if (font != nullptr && font[0] != '\0')
    {
        settings.font = font;
    }
    return settings;
}

} // namespace

std::unique_ptr<AssistantWindow> CreateDefaultAssistantWindow(
    const std::string& title)
{
    auto client = MakeAssistantClient();
    auto synthesizer = MakeSynthesizer();
    auto player = voice::CreateAudioPlayer();

    auto window = std::make_unique<AssistantWindow>(
        title, std::move(client), std::move(synthesizer), std::move(player));
    window->SetAppearanceProvider(ReadAppearance);
    return window;
}

} // namespace klina::app
