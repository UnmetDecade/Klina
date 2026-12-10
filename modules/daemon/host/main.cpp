// Daemon host: the only process that composes tools, policy, the simulator
// gateway, agents, durable storage and the IPC server. The desktop talks to it
// over a local AF_UNIX socket and never holds a Home Assistant credential.
//
// Environment:
//   KLINA_RUNTIME_DIR  runtime directory (socket + token + database)
//   KLINA_DB_PATH      overrides the SQLite file location
//   KLINA_LLM_*        headless fallback when the console saved no settings
//   KLINA_SECURITY_AGENT "on" registers the read-only security guard agent
//   KLINA_MCP          "on" is refused without a configured local transport
//   KLINA_EXTERNAL_AGENT is refused without an explicitly configured backend
//   KLINA_DAEMON_SYNC_TURNS=1 runs turns inline (worker_count=0); this is the
//                      temporary rollback switch for the async turn path
//
// The production assistant is SettingsAssistantAgent: the console chooses a
// local model, a remote model or an external agent, and every proposed tool
// call still goes through ToolExecutor + Policy + WriteGate. There is no
// deterministic rule planner in this process.
//
//   KLINA_HA_URL                 opt in to the real Home Assistant backend
//   KLINA_HA_READ_CREDENTIAL     Keychain ref for the read credential
//   KLINA_HA_WRITE_CREDENTIAL    Keychain ref for the write credential
//   KLINA_HA_READ_CREDENTIAL_FILE  0600 file inside the runtime directory
//   KLINA_HA_WRITE_CREDENTIAL_FILE 0600 file inside the runtime directory
//
// HA mode requires a build with -DKLINA_BUILD_HA=ON. Every real write still
// goes through ToolExecutor + Policy + WriteGate; the simulator stays the
// default backend.

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "klina/agents/AgentRuntime.h"
#include "klina/agents/Agents.h"
#include "klina/agents/Automation.h"
#include "klina/common/Health.h"
#include "klina/common/Log.h"
#include "klina/common/Result.h"
#include "klina/common/Uuid.h"
#include "klina/daemon/AssistantBackends.h"
#include "klina/daemon/BridgeSupervisor.h"
#include "klina/daemon/DaemonIpcHandler.h"
#include "klina/daemon/DaemonService.h"
#include "klina/daemon/DeviceService.h"
#include "klina/daemon/VisualRuntimeContext.h"
#include "klina/home/Home.h"
#include "klina/home/HomeAssistantAdapter.h"
#include "klina/home/HomeAssistantClient.h"
#include "klina/home/SimulatorAdapter.h"
#include "klina/home_tools/HomeTools.h"
#include "klina/intelligence/AssistantConfig.h"
#include "klina/intelligence/Conversation.h"
#include "klina/ipc/IpcServer.h"
#include "klina/ipc/RuntimePaths.h"
#include "klina/memory/MemoryManager.h"
#include "klina/security/Audit.h"
#include "klina/security/Credential.h"
#include "klina/security/EmergencyStop.h"
#include "klina/security/PermissionRevocation.h"
#include "klina/security/WriteGate.h"
#include "klina/storage/SqliteStores.h"
#include "klina/tools/PolicyEngine.h"
#include "klina/tools/ProcessDispatchCoordinator.h"
#include "klina/tools/ToolExecutor.h"
#include "klina/tools/ToolRegistry.h"
#include "klina/credentials/FileCredentialStore.h"

#if defined(KLINA_HA_TRANSPORT)
#include "klina/home/CurlHttpClient.h"
#endif
#if defined(__APPLE__)
#include "klina/credentials/MacKeychainCredentialStore.h"
#else
#include "klina/credentials/UnavailableCredentialStore.h"
#endif

namespace agents = klina::agents;
namespace common = klina::common;
namespace credentials = klina::credentials;
namespace daemonsvc = klina::daemon;
namespace domain = klina::domain;
namespace home = klina::home;
namespace home_tools = klina::home_tools;
namespace intelligence = klina::intelligence;
namespace ipc = klina::ipc;
namespace memory = klina::memory;
namespace protocol = klina::protocol;
namespace security = klina::security;
namespace storage = klina::storage;
namespace tools = klina::tools;

namespace
{

volatile std::sig_atomic_t g_StopRequested = 0;

void HandleSignal(int)
{
    g_StopRequested = 1;
}

std::string Environment(const char* name)
{
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

common::HealthStatus WorstStatus(common::HealthStatus left,
                                 common::HealthStatus right)
{
    return common::HealthStatusSeverity(right)
            > common::HealthStatusSeverity(left)
        ? right
        : left;
}

common::HealthComponent MakeComponent(std::string name,
                                      common::HealthStatus status,
                                      common::Timestamp checked_at,
                                      std::string impact)
{
    common::HealthComponent component;
    component.name = std::move(name);
    component.status = status;
    component.checked_at = checked_at;
    if (status == common::HealthStatus::Healthy)
    {
        component.last_success_at = checked_at;
    }
    component.impact = std::move(impact);
    return component;
}

// Stable local owner. A fixed id keeps conversation and memory ownership
// consistent across daemon restarts; it is not a credential.
domain::PrincipalId LocalOwnerId()
{
    common::Uuid parsed;
    if (common::Uuid::TryParse("3f2504e0-4f89-41d3-9a0c-0305e82c3301", parsed))
    {
        return domain::PrincipalId(parsed);
    }
    return domain::PrincipalId(common::Uuid::Generate());
}

void InstallSignalHandlers()
{
    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);
}

int Run()
{
    const common::Timestamp daemon_started = common::Now();
    const ipc::RuntimePaths paths = ipc::ResolveRuntimePaths();
    const common::Result<void> directory = ipc::EnsureRuntimeDirectory(paths);
    if (!directory.ok())
    {
        LOG_ERROR("daemon: " << directory.GetError().message);
        return 1;
    }
    const common::Result<std::string> token =
        ipc::EnsureAccessToken(paths.token_path);
    if (!token.ok())
    {
        LOG_ERROR("daemon: " << token.GetError().message);
        return 1;
    }

    const std::string database_path = Environment("KLINA_DB_PATH").empty()
        ? paths.directory + "/klina.db"
        : Environment("KLINA_DB_PATH");
    const common::Result<std::shared_ptr<storage::SqliteStores>> opened =
        storage::SqliteStores::Open(database_path);
    if (!opened.ok())
    {
        LOG_ERROR("daemon: cannot open the store: "
                  << opened.GetError().message);
        return 1;
    }
    const std::shared_ptr<storage::SqliteStores> store = opened.Value();

    // Startup reconciliation never replays a call; it only proves what the
    // durable stores agree on. A dirty result keeps the write gate closed.
    const storage::ReconciliationReport reconciliation =
        store->ReconcileStartup();
    if (!reconciliation.Clean())
    {
        LOG_WARN("daemon: " << reconciliation.inconsistent.size()
                            << " inconsistent recovery entries; real writes "
                               "stay disabled");
    }

    // ---- Real Home Assistant backend (opt-in, fail-closed) ----------------
    const std::string ha_url = Environment("KLINA_HA_URL");
    const std::string ha_read_credential =
        Environment("KLINA_HA_READ_CREDENTIAL");
    const std::string ha_write_credential =
        Environment("KLINA_HA_WRITE_CREDENTIAL");
    const std::string ha_read_file =
        Environment("KLINA_HA_READ_CREDENTIAL_FILE");
    const std::string ha_write_file =
        Environment("KLINA_HA_WRITE_CREDENTIAL_FILE");
    const bool ha_keychain = !ha_read_credential.empty()
        || !ha_write_credential.empty();
    const bool ha_files = !ha_read_file.empty() || !ha_write_file.empty();
    const bool ha_requested = !ha_url.empty() || ha_keychain || ha_files;
    if (ha_requested && ha_url.empty())
    {
        LOG_ERROR("daemon: HA mode needs KLINA_HA_URL");
        return 1;
    }
    if (ha_keychain && ha_files)
    {
        LOG_ERROR("daemon: choose either Keychain refs or credential files, "
                  "not both");
        return 1;
    }
    if (ha_keychain
        && (ha_read_credential.empty() || ha_write_credential.empty()))
    {
        LOG_ERROR("daemon: HA mode needs both KLINA_HA_READ_CREDENTIAL and "
                  "KLINA_HA_WRITE_CREDENTIAL");
        return 1;
    }
    if (ha_files && (ha_read_file.empty() || ha_write_file.empty()))
    {
        LOG_ERROR("daemon: HA file mode needs both "
                  "KLINA_HA_READ_CREDENTIAL_FILE and "
                  "KLINA_HA_WRITE_CREDENTIAL_FILE");
        return 1;
    }
    if (ha_requested)
    {
        const std::string& read_ref =
            ha_files ? ha_read_file : ha_read_credential;
        const std::string& write_ref =
            ha_files ? ha_write_file : ha_write_credential;
        if (read_ref == write_ref)
        {
            LOG_ERROR("daemon: HA read and write credentials must be distinct");
            return 1;
        }
    }
#if !defined(KLINA_HA_TRANSPORT)
    if (ha_requested)
    {
        LOG_ERROR("daemon: this build has no Home Assistant transport; "
                  "reconfigure with -DKLINA_BUILD_HA=ON");
        return 1;
    }
#endif

    const std::string ha_selected_read =
        ha_files ? ha_read_file : ha_read_credential;
    const std::string ha_selected_write =
        ha_files ? ha_write_file : ha_write_credential;

    std::shared_ptr<home::IHomeGateway> gateway =
        std::make_shared<home::SimulatorAdapter>();
    // The registry and state store exist in every composition, not only HA.
    // The console's device page and the full agent's MCP tools use them; the
    // simulator keeps its live state in the gateway, so DeviceService falls
    // back to GetState when the store has no entry.
    std::unique_ptr<home::DeviceRegistry> device_registry =
        std::make_unique<home::DeviceRegistry>();
    std::unique_ptr<home::DeviceStateStore> device_states =
        std::make_unique<home::DeviceStateStore>();
    std::shared_ptr<home::HomeAssistantAdapter> ha_adapter;
    std::unique_ptr<security::ICredentialStore> credential_store;
    // Startup evidence for the health snapshot. Discovery is not retried
    // here; the console can retry it explicitly from the device tab.
    bool ha_discovery_ok = false;
    std::string ha_discovery_summary;
    common::Timestamp ha_discovery_at{};

#if defined(KLINA_HA_TRANSPORT)
    std::unique_ptr<home::CurlHttpClient> ha_http;
    std::unique_ptr<home::HomeAssistantClient> ha_client;
    if (ha_requested)
    {
        if (ha_files)
        {
            credential_store =
                std::make_unique<credentials::FileCredentialStore>(
                    paths.directory);
        }
        else
        {
#if defined(__APPLE__)
            credential_store =
                std::make_unique<credentials::MacKeychainCredentialStore>();
#else
            credential_store =
                std::make_unique<credentials::UnavailableCredentialStore>();
#endif
        }
        ha_http = std::make_unique<home::CurlHttpClient>();
        ha_client = std::make_unique<home::HomeAssistantClient>(
            ha_url, *ha_http, *credential_store,
            security::CredentialRef{ha_selected_read},
            security::CredentialRef{ha_selected_write});
        ha_adapter = std::make_shared<home::HomeAssistantAdapter>(
            *ha_client, *device_registry, *device_states,
            /*resolve_areas=*/true);
        gateway = ha_adapter;
        const auto discovered = ha_adapter->Discover();
        ha_discovery_at = common::Now();
        if (discovered.ok())
        {
            ha_discovery_ok = true;
            ha_discovery_summary = std::to_string(discovered.Value().size())
                + " device(s) discovered";
            LOG_INFO("daemon: Home Assistant at "
                     << ha_url << " discovered " << discovered.Value().size()
                     << " device(s)");
        }
        else
        {
            ha_discovery_summary = discovered.GetError().message;
            LOG_WARN("daemon: Home Assistant discovery failed: "
                     << discovered.GetError().message
                     << " (retry from the console device tab)");
        }
    }
#endif

    if (ha_adapter == nullptr)
    {
        const common::Result<std::vector<home::Device>> discovered =
            gateway->Discover();
        if (discovered.ok())
        {
            for (const home::Device& device : discovered.Value())
            {
                device_registry->Add(device);
            }
        }
    }

    tools::ToolRegistry registry;
    for (domain::RegisteredTool& tool : home_tools::CreateHomeTools(gateway))    {
        const common::Result<void> registered = registry.Register(std::move(tool));
        if (!registered.ok())
        {
            LOG_ERROR("daemon: " << registered.GetError().message);
            return 1;
        }
    }

    // Home is the authorized real-device profile: L1/L2 allowed, L3 still
    // denied. The simulator keeps Demo.
    const tools::PolicyProfile profile =
        ha_requested ? tools::PolicyProfile::Home : tools::PolicyProfile::Demo;
    tools::PolicyEngine policy(profile);

    security::EmergencyStopController stop;
    security::PermissionRevocationRegistry revocation;
    tools::ProcessDispatchCoordinator dispatch(stop, revocation);
    stop.Attach(&dispatch);

    // The gate is checked before preparation and again after the dispatch
    // permit exists. Every flag comes from observed state, never from env.
    std::unique_ptr<security::RealDeviceWriteGate> write_gate;
    if (ha_requested)
    {
        security::WriteGateConfig gate_config;
        gate_config.real_home_backend = true;
        gate_config.home_assistant_build = true;
        gate_config.durable_audit = store->Database()->IsDurable();
        gate_config.durable_journal = gate_config.durable_audit;
        gate_config.secure_credential_store =
            credential_store != nullptr && credential_store->IsSecure()
            && credential_store->IsAvailable();
        gate_config.separate_read_credential =
            ha_selected_read != ha_selected_write;
        gate_config.non_demo_policy = profile != tools::PolicyProfile::Demo;
        gate_config.live_emergency_stop = true;
        gate_config.live_revocation = true;
        gate_config.startup_reconciled = reconciliation.Clean();
        write_gate =
            std::make_unique<security::RealDeviceWriteGate>(gate_config);
        const common::Result<void> gate = write_gate->Check();
        if (gate.ok())
        {
            LOG_INFO("daemon: real-device write gate is open");
        }
        else
        {
            LOG_WARN("daemon: real-device write gate is closed: "
                     << gate.GetError().message);
        }
    }

    tools::ToolExecutor executor(
        tools::ToolExecutor::Dependencies{registry, registry, policy, *store,
                                          *store, stop, revocation, dispatch,
                                          store.get(), write_gate.get()});

    domain::Principal principal;
    principal.id = LocalOwnerId();
    principal.display_name = "local-owner";
    principal.permission_version = revocation.Version(principal.id);

    // DeviceService exists in both simulator and HA compositions. In the
    // simulator, ListEntities still fails closed (there is no HA adapter),
    // while list/power/brightness work and go through ToolExecutor.
    auto device_service = std::make_unique<daemonsvc::DeviceService>(
        *device_registry, *device_states, *gateway, executor, principal,
        ha_adapter.get());

    std::vector<domain::ToolDefinition> definitions;
    for (const char* tool_id :
         {"home.turn_on", "home.turn_off", "home.set_brightness"})
    {
        const std::optional<domain::ToolDefinition> definition =
            registry.Find(tool_id);
        if (definition.has_value())
        {
            definitions.push_back(*definition);
        }
    }

    // The assistant reads runtime_dir/assistant.json on every turn, so the
    // console can switch between a local model, a remote model and an external
    // agent without restarting the daemon. It is the only planner: there is no
    // deterministic home rule that could pre-empt it.
    memory::MemoryManager memory_manager(*store);
    intelligence::ConversationManager conversations(*store);
    intelligence::ContextBuilder context(
        *store, &memory_manager,
        [] { return std::string("local home daemon"); });

    const auto assistant_context =
        [&context, &principal, &device_registry, &gateway, &paths](
            const domain::AgentTask& task) {
            std::string text = context.Build(
                principal, task.session_id, task.request_text);
            std::vector<home::Device> devices;
            if (device_registry != nullptr)
            {
                devices = device_registry->All();
            }
            else
            {
                const common::Result<std::vector<home::Device>> discovered =
                    gateway->Discover();
                if (discovered.ok())
                {
                    devices = discovered.Value();
                }
            }
            text += "\n<devices>\n";
            for (const home::Device& device : devices)
            {
                text += "- " + device.id.Value() + " | " + device.name;
                if (!device.area.empty())
                {
                    text += " | " + device.area;
                }
                text += " | capabilities:";
                for (const home::Capability capability : device.capabilities)
                {
                    text += " ";
                    text += home::CapabilityName(capability);
                }
                text += "\n";
            }
            text += "</devices>\n";
            // Window-level facts written by the desktop. This is read fresh
            // on every turn; an absent/dead/stale file is reported as such,
            // never replaced by a default resolution.
            text += daemonsvc::BuildVisualRuntimePrompt(paths.directory);
            text += "Argument schemas: home.turn_on and home.turn_off take "
                    "{\"device_id\": string}; home.set_brightness takes "
                    "{\"device_id\": string, \"brightness\": string 0..100}. "
                    "Always use an exact device_id from the list.\n";
            text += "Reply in Chinese, concise and suitable for speech. For a "
                    "plain question put the answer in reply and use an empty "
                    "calls array.\n";
            return text;
        };

    // Ephemeral turn streaming is opt-in. The hub is the only high-frequency
    // path and it is deliberately not the durable store: a token delta must
    // never reach SQLite or the replayable PollEvents queue.
    std::shared_ptr<daemonsvc::TurnStreamHub> stream_hub;
    if (Environment("KLINA_TURN_STREAM") == "1")
    {
        stream_hub = std::make_shared<daemonsvc::TurnStreamHub>();
        LOG_INFO("daemon: ephemeral turn streaming enabled");
    }
    agents::ExternalAgentStreamProvider stream_provider;
    if (stream_hub != nullptr)
    {
        stream_provider = [stream_hub](const std::string& session_id,
                                       const std::string& turn_id) {
            return stream_hub->SinkFor(session_id, turn_id);
        };
    }

    agents::AgentRegistry registry_agents;
    const std::shared_ptr<daemonsvc::SettingsAssistantAgent> assistant =
        std::make_shared<daemonsvc::SettingsAssistantAgent>(
            paths.directory, assistant_context,
            intelligence::CurlHttpPost, stream_provider);
    if (!registry_agents.Register(assistant).ok())
    {
        LOG_ERROR("daemon: cannot register the assistant agent");
        return 1;
    }
    // Optional capabilities are independently switchable and default OFF. The
    // security guard is read-only by construction (it declares no tools), so
    // enabling it cannot add a write path.
    if (Environment("KLINA_SECURITY_AGENT") == "on")
    {
        if (!registry_agents.Register(std::make_shared<agents::SecurityAgent>())
                 .ok())
        {
            LOG_ERROR("daemon: cannot register the security agent");
            return 1;
        }
        LOG_INFO("daemon: security guard agent enabled (read-only)");
    }
    if (Environment("KLINA_MCP") == "on")
    {
        LOG_WARN("daemon: KLINA_MCP is set but no local MCP transport is "
                 "configured; MCP stays disabled");
    }
    if (!Environment("KLINA_EXTERNAL_AGENT").empty()
        && Environment("KLINA_EXTERNAL_AGENT") != "off")
    {
        LOG_WARN("daemon: KLINA_EXTERNAL_AGENT is unused; choose the external "
                 "agent mode in the console settings instead");
    }

    agents::AgentScheduler scheduler(registry_agents);
    // The observer is assigned after the service exists; the slot keeps the
    // runtime construction order independent of the service construction.
    std::function<void(const domain::TaskId&)> on_committed;
    agents::AgentRuntimeConfig runtime_config;
    runtime_config.post_commit_observer =
        [&on_committed](const domain::TaskId& task_id) {
            if (on_committed)
            {
                on_committed(task_id);
            }
        };
    agents::AgentRuntime runtime(registry_agents, scheduler, executor,
                                 definitions, store.get(),
                                 std::move(runtime_config));

    // Last observed model turn, used only by the health snapshot. It is
    // written under a mutex because the recorder runs on worker threads while
    // the health writer runs on the main loop.
    std::mutex turn_evidence_mutex;
    common::Timestamp last_turn_at{};
    bool last_turn_ok = false;
    std::string last_turn_error;

    const auto turn_recorder =
        [&conversations, &memory_manager, &principal, &store,
         &turn_evidence_mutex, &last_turn_at, &last_turn_ok,
         &last_turn_error](const domain::AgentTask& task) {
            // Best effort only; never affects the task outcome. The daemon
            // service also guards this call.
            if (task.status == domain::TaskStatus::Completed
                || task.status == domain::TaskStatus::Failed)
            {
                std::lock_guard<std::mutex> guard(turn_evidence_mutex);
                last_turn_at = task.updated_at;
                last_turn_ok = task.status == domain::TaskStatus::Completed;
                last_turn_error = last_turn_ok
                    ? std::string()
                    : (task.error.message.empty() ? "task failed"
                                                  : task.error.message);
            }
            conversations.EnsureSession(task.session_id, "Klina");
            conversations.RecordUser(task.session_id, task.turn_id,
                                     task.request_text);
            if (!task.reply.empty())
            {
                conversations.RecordAssistant(task.session_id, task.turn_id,
                                              task.reply);
            }

            // A task that actually used tools becomes an evidence-backed
            // Observed memory. Plain question/answer turns stay in the
            // conversation only; they are not "experience".
            if (task.status != domain::TaskStatus::Completed
                && task.status != domain::TaskStatus::Failed)
            {
                return;
            }
            const std::vector<domain::TaskEvent> events =
                store->ListEvents(task.task_id);
            std::size_t tool_calls = 0;
            for (const domain::TaskEvent& event : events)
            {
                if (event.kind == domain::TaskEventKind::ToolCallFinished
                    || event.kind == domain::TaskEventKind::ToolResult)
                {
                    ++tool_calls;
                }
            }
            if (tool_calls == 0)
            {
                return;
            }
            const common::Result<domain::MemoryId> remembered =
                memory_manager.RememberTaskOutcome(principal, task);
            if (!remembered.ok())
            {
                LOG_WARN("daemon: could not record task memory: "
                         << remembered.GetError().message);
            }
        };

    // worker_count == 0 is the rollback/compatibility mode; the default is 1.
    const bool sync_turns =
        Environment("KLINA_DAEMON_SYNC_TURNS") == "1";
    daemonsvc::DaemonService::Dependencies service_dependencies{
        runtime, *store, principal, 4096, turn_recorder, nullptr, 1, 64,
        std::chrono::milliseconds(5000), nullptr, nullptr};
    service_dependencies.worker_count = sync_turns ? 0 : 1;
    service_dependencies.stream_hub = stream_hub;
    service_dependencies.session_renamer =
        [&conversations](const domain::SessionId& session_id,
                         const std::string& title) {
            return conversations.RenameSession(session_id, title);
        };
    service_dependencies.cancel_remote =
        [&assistant](const domain::AgentTask& task, const std::string& reason) {
            // Bounded inside SettingsAssistantAgent (3 s) so a dead bridge
            // cannot hold the cancel request open. The local cancellation is
            // already committed before this runs.
            const bool acknowledged = assistant->CancelTurn(task, reason);
            if (!acknowledged)
            {
                LOG_WARN("daemon: executor did not confirm cancel for turn "
                         << task.turn_id.Value().ToString());
            }
            return acknowledged;
        };
    daemonsvc::DaemonService service(std::move(service_dependencies));
    const auto reindex_visual = [&assistant]() {
        return assistant->ReindexVisualProjects();
    };
    const auto visual_lifecycle =
        [&assistant](const std::string& payload_json) {
            return assistant->VisualProjectLifecycle(payload_json);
        };
    daemonsvc::DaemonIpcHandler handler(service, device_service.get(), false,
                                        &memory_manager, principal,
                                        reindex_visual, visual_lifecycle);
    on_committed = [&service](const domain::TaskId& task_id) {
        service.OnTaskCommitted(task_id);
    };

    // Startup order: recovery before any worker exists, workers before IPC.
    // Recovery never replays a tool call; it converts unfinished work into a
    // terminal failure event that the desktop can observe.
    std::vector<domain::AgentTask> persistence_failures;
    const std::vector<domain::AgentTask> recovered =
        service.RecoverUnfinished(&persistence_failures);
    if (!recovered.empty())
    {
        LOG_WARN("daemon: " << recovered.size()
                            << " unfinished task(s) require recovery");
    }
    if (!persistence_failures.empty())
    {
        LOG_ERROR("daemon: " << persistence_failures.size()
                             << " recovered task(s) could not be persisted; "
                                "durable state still shows them unfinished");
    }
    const common::Result<void> workers = service.Start();
    if (!workers.ok())
    {
        LOG_ERROR("daemon: cannot start turn workers: "
                  << workers.GetError().message);
        return 1;
    }
    if (sync_turns)
    {
        LOG_WARN("daemon: KLINA_DAEMON_SYNC_TURNS=1; turns run inline");
    }

    ipc::IpcServer server(
        [&handler](const protocol::IpcEnvelope& request) {
            // Authenticated graceful shutdown for the console setup wizard.
            // The token handshake already happened in the transport.
            if (request.kind == protocol::IpcKind::Shutdown)
            {
                g_StopRequested = 1;
                return common::Result<std::string>::Ok("{}");
            }
            return handler.Handle(request);
        });
    ipc::IpcServerOptions options;
    options.socket_path = paths.socket_path;
    options.access_token = token.Value();
    // Turns execute on daemon workers, but SubmitTurn's admission transaction
    // and PollEvents still share the dispatcher. Serve polls concurrently so
    // the web console and the hologram keep receiving events while another
    // client submits; PollEvents only touches the locked event queue.
    options.concurrent_kinds = {protocol::IpcKind::PollEvents};
    const common::Result<void> started = server.Start(options);
    if (!started.ok())
    {
        LOG_ERROR("daemon: cannot start the ipc server: "
                  << started.GetError().message);
        return 1;
    }

    // A full agent turn can hold the main server for minutes. Device reads and
    // writes therefore also exist on a second socket with the same token; it
    // refuses everything except the four device kinds. This is what lets the
    // agent's MCP tools (and the console) observe and control devices while a
    // turn is running, without a second execution path.
    daemonsvc::DaemonIpcHandler device_handler(
        service, device_service.get(), true, &memory_manager, principal,
        reindex_visual, visual_lifecycle);
    ipc::IpcServer device_server(
        [&device_handler](const protocol::IpcEnvelope& request) {
            return device_handler.Handle(request);
        });
    ipc::IpcServerOptions device_options;
    device_options.socket_path = paths.device_socket_path;
    device_options.access_token = token.Value();
    device_options.max_connections = 4;
    const common::Result<void> device_started =
        device_server.Start(device_options);
    if (!device_started.ok())
    {
        LOG_ERROR("daemon: cannot start the agent device server: "
                  << device_started.GetError().message);
        server.Stop();
        return 1;
    }

    // ---- Claude Code bridge (daemon-managed) ------------------------------
    // The console's Claude Code executor points at http://127.0.0.1:8788.
    // The bridge used to be a manual python process, so selecting the executor
    // without starting it produced "transport failed". The daemon now owns its
    // lifecycle: it starts when an assistant profile selects the executor
    // (KLINA_CLAUDE_BRIDGE=auto), restarts it with backoff and stops it on
    // shutdown. KLINA_CLAUDE_BRIDGE=on/off overrides the config check.
    const std::string path_env = Environment("PATH");
    daemonsvc::BridgeSupervisorOptions bridge_options;
    bridge_options.mode = daemonsvc::BridgeManageModeFromEnvironment();
    bridge_options.runtime_dir = paths.directory;
    const std::string bridge_script_override =
        Environment("KLINA_CLAUDE_BRIDGE_SCRIPT");
#if defined(KLINA_BRIDGE_SCRIPT_PATH)
    bridge_options.bridge_script = bridge_script_override.empty()
        ? std::string(KLINA_BRIDGE_SCRIPT_PATH)
        : bridge_script_override;
#else
    bridge_options.bridge_script = bridge_script_override;
#endif
    const std::string python_override =
        Environment("KLINA_CLAUDE_BRIDGE_PYTHON");
    bridge_options.python_path = python_override.empty()
        ? daemonsvc::FindExecutableInPath("python3", path_env)
        : python_override;
    if (bridge_options.python_path.empty())
    {
        // Keep the conventional name so the supervisor reports a concrete
        // spawn error and backs off instead of failing silently.
        bridge_options.python_path = "python3";
        LOG_WARN("daemon: python3 was not found on PATH; the claude bridge "
                 "cannot start (set KLINA_CLAUDE_BRIDGE_PYTHON)");
    }
    const std::string claude_override = Environment("KLINA_CLAUDE_BIN");
    bridge_options.claude_bin =
        daemonsvc::ResolveClaudeBinary(claude_override, path_env);
    if (!claude_override.empty()
        && daemonsvc::FindExecutableInPath(claude_override, path_env).empty())
    {
        LOG_WARN("daemon: KLINA_CLAUDE_BIN="
                 << claude_override
                 << " is not executable; Claude Code turns will fail");
    }
    std::string bridge_port_error;
    bridge_options.port =
        daemonsvc::ResolveBridgePortFromEnvironment(&bridge_port_error);
    if (!bridge_port_error.empty())
    {
        LOG_WARN("daemon: " << bridge_port_error);
    }
    const int bridge_port = bridge_options.port;
    daemonsvc::BridgeSupervisor bridge_supervisor(std::move(bridge_options));
    const common::Result<void> bridge_started = bridge_supervisor.Start();
    if (!bridge_started.ok())
    {
        LOG_WARN("daemon: cannot start the claude bridge supervisor: "
                 << bridge_started.GetError().message);
    }

    // ---- Runtime health snapshot -----------------------------------------
    // A local file channel, not a monitoring daemon. Each tick gathers cheap
    // in-process facts; nothing here calls the network and a write failure
    // never affects a turn.
    bool health_write_warned = false;
    const auto write_health = [&]() {
        const common::Timestamp now = common::Now();
        common::HealthSnapshot snapshot;
        snapshot.process = "daemon";
        snapshot.pid = static_cast<int>(::getpid());
        snapshot.started_at = daemon_started;
        snapshot.checked_at = now;
        snapshot.last_success_at = now;
        snapshot.source = "daemon process";
        snapshot.ttl_seconds = 15;

        snapshot.components.push_back(MakeComponent(
            "daemon", common::HealthStatus::Healthy, now,
            "Klina core services stop"));

        snapshot.components.push_back(MakeComponent(
            "ipc", common::HealthStatus::Healthy, now,
            "Desktop and console cannot reach the daemon"));

        {
            const bool durable = store->Database()->IsDurable();
            common::HealthComponent storage = MakeComponent(
                "storage", common::HealthStatus::Healthy, now,
                durable ? ""
                        : "Data will not survive a daemon restart");
            storage.last_success_at = reconciliation.Clean()
                ? now
                : common::Timestamp{};
            if (!durable)
            {
                storage.status = common::HealthStatus::Degraded;
                storage.error_code = "ephemeral_database";
                storage.error_summary =
                    "the daemon is using an in-memory database";
                storage.last_error_at = now;
            }
            else if (!reconciliation.Clean())
            {
                storage.status = common::HealthStatus::Degraded;
                storage.error_code = "startup_reconciliation";
                storage.error_summary =
                    std::to_string(reconciliation.inconsistent.size())
                    + " inconsistent recovery entries; real device writes "
                      "stay disabled";
                storage.last_error_at = now;
            }
            snapshot.components.push_back(std::move(storage));
        }

        {
            common::HealthComponent tasks = MakeComponent(
                "tasks", common::HealthStatus::Healthy, now,
                "Assistant turns cannot run");
            if (!recovered.empty())
            {
                tasks.status = common::HealthStatus::Degraded;
                tasks.error_code = "recovered_tasks";
                tasks.error_summary =
                    std::to_string(recovered.size())
                    + " unfinished task(s) were recovered as failed";
                tasks.last_error_at = now;
                tasks.last_success_at = common::Timestamp{};
            }
            snapshot.components.push_back(std::move(tasks));
        }

        {
            common::HealthComponent brain = MakeComponent(
                "brain", common::HealthStatus::Unknown, now,
                "Assistant turns cannot plan or answer");
            const common::Result<intelligence::AssistantConfig> loaded =
                intelligence::LoadAssistantConfig(paths.directory);
            if (!loaded.ok())
            {
                if (loaded.GetError().code == common::ErrorCode::NotFound)
                {
                    brain.status = common::HealthStatus::NotConfigured;
                    brain.error_summary = "no assistant profile is saved";
                    brain.impact =
                        "Turns use environment fallbacks or fail";
                }
                else
                {
                    brain.status = common::HealthStatus::Unavailable;
                    brain.error_code = "config_unreadable";
                    brain.error_summary = loaded.GetError().message;
                    brain.last_error_at = now;
                }
            }
            else if (loaded.Value().executor
                     == intelligence::AssistantConfig::Executor::ClaudeCode)
            {
                brain.status = common::HealthStatus::NotApplicable;
                brain.error_summary =
                    "executor=claude_code; see the bridge component";
            }
            else if (loaded.Value().base_url.empty()
                     || loaded.Value().model.empty())
            {
                brain.status = common::HealthStatus::NotConfigured;
                brain.error_summary = "model or base URL is not configured";
            }
            else
            {
                brain.error_summary = loaded.Value().model + " @ "
                    + loaded.Value().base_url;
                std::lock_guard<std::mutex> guard(turn_evidence_mutex);
                if (last_turn_at.time_since_epoch().count() == 0)
                {
                    brain.status = common::HealthStatus::Unknown;
                    brain.error_summary +=
                        "; no model turn has completed yet";
                }
                else if (last_turn_ok)
                {
                    brain.status = common::HealthStatus::Healthy;
                    brain.last_success_at = last_turn_at;
                }
                else
                {
                    brain.status = common::HealthStatus::Degraded;
                    brain.error_code = "last_turn_failed";
                    brain.error_summary += "; last turn failed: "
                        + last_turn_error;
                    brain.last_error_at = last_turn_at;
                    brain.last_success_at = common::Timestamp{};
                }
            }
            snapshot.components.push_back(std::move(brain));
        }

        {
            common::HealthComponent bridge = MakeComponent(
                "bridge", common::HealthStatus::NotConfigured, now,
                "Claude Code turns cannot run");
            if (bridge_supervisor.Desired())
            {
                const std::uint64_t restarts =
                    bridge_supervisor.RestartCount();
                if (bridge_supervisor.Running())
                {
                    bridge.status = common::HealthStatus::Healthy;
                    bridge.error_summary =
                        "pid=" + std::to_string(bridge_supervisor.ChildPid())
                        + ", restarts=" + std::to_string(restarts);
                }
                else
                {
                    bridge.status = common::HealthStatus::Unavailable;
                    bridge.error_code = "bridge_not_running";
                    bridge.error_summary =
                        bridge_supervisor.LastError().empty()
                        ? "the bridge is selected but not running"
                        : bridge_supervisor.LastError();
                    bridge.last_error_at = now;
                    bridge.last_success_at = common::Timestamp{};
                }
            }
            else
            {
                bridge.error_summary =
                    "the Claude Code executor is not selected";
            }
            snapshot.components.push_back(std::move(bridge));
        }

        {
            common::HealthComponent ha = MakeComponent(
                "home_assistant", common::HealthStatus::NotConfigured, now,
                "Device queries and writes use the simulator");
            if (ha_adapter != nullptr)
            {
                if (ha_discovery_ok)
                {
                    ha.status = common::HealthStatus::Healthy;
                    ha.last_success_at = ha_discovery_at;
                    ha.error_summary = ha_discovery_summary;
                }
                else
                {
                    ha.status = common::HealthStatus::Degraded;
                    ha.error_code = "discovery_failed";
                    ha.error_summary = ha_discovery_summary.empty()
                        ? "startup discovery failed"
                        : ha_discovery_summary;
                    ha.last_error_at = ha_discovery_at;
                    ha.last_success_at = common::Timestamp{};
                }
            }
            snapshot.components.push_back(std::move(ha));
        }

        {
            common::HealthComponent resources = MakeComponent(
                "system_resources", common::HealthStatus::Unknown, now,
                "Logs, the database or scene artifacts may fail to write");
            struct statvfs stats {};
            if (::statvfs(paths.directory.c_str(), &stats) == 0)
            {
                const std::uint64_t free_bytes =
                    static_cast<std::uint64_t>(stats.f_bavail)
                    * static_cast<std::uint64_t>(stats.f_frsize);
                const std::uint64_t free_mb = free_bytes / (1024ULL * 1024ULL);
                resources.error_summary =
                    std::to_string(free_mb) + " MB free on the runtime disk";
                if (free_mb < 512)
                {
                    resources.status = common::HealthStatus::Degraded;
                    resources.error_code = "low_disk";
                    resources.last_error_at = now;
                    resources.last_success_at = common::Timestamp{};
                }
                else
                {
                    resources.status = common::HealthStatus::Healthy;
                }
            }
            else
            {
                resources.error_code = "statvfs_failed";
                resources.error_summary =
                    "free disk space could not be measured";
            }
            snapshot.components.push_back(std::move(resources));
        }

        snapshot.components.push_back(MakeComponent(
            "gpu", common::HealthStatus::NotApplicable, now,
            "No independent GPU telemetry provider on this platform"));

        snapshot.status = common::HealthStatus::Healthy;
        for (const common::HealthComponent& component : snapshot.components)
        {
            if (common::HealthStatusSeverity(component.status)
                >= common::HealthStatusSeverity(common::HealthStatus::Degraded))
            {
                snapshot.status =
                    WorstStatus(snapshot.status, component.status);
            }
        }

        const common::Result<void> written =
            common::WriteHealthSnapshot(paths.directory, snapshot);
        if (!written.ok())
        {
            if (!health_write_warned)
            {
                health_write_warned = true;
                LOG_WARN("daemon: cannot write the health snapshot: "
                         << written.GetError().message);
            }
        }
        else
        {
            health_write_warned = false;
        }
    };

    LOG_INFO("daemon: listening on " << paths.socket_path
                                     << " (planner=assistant)");
    LOG_INFO("daemon: device-only socket " << paths.device_socket_path);
    LOG_INFO("daemon: claude bridge health http://127.0.0.1:"
             << bridge_port << "/health");
    write_health();
    InstallSignalHandlers();
    std::chrono::steady_clock::time_point next_health =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (g_StopRequested == 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (std::chrono::steady_clock::now() >= next_health)
        {
            write_health();
            next_health =
                std::chrono::steady_clock::now() + std::chrono::seconds(5);
        }
    }
    LOG_INFO("daemon: stopping");
    // Stop accepting requests first; no handler can admit work after this.
    device_server.Stop();
    server.Stop();

    // Connection handlers call into the service; no thread may still be
    // inside one when the service and its stores are destroyed. Stop() already
    // waited a bounded time, so a failure here means a handler is stuck.
    if (!server.WaitForIdle(std::chrono::seconds(1)))
    {
        LOG_ERROR("daemon: connection threads did not quiesce; hard exit");
        bridge_supervisor.KillNow();
        std::_Exit(0);
    }

    // A stuck tool or model call must not hang SIGTERM forever. The watchdog
    // hard-exits without destroying objects a worker may still reference;
    // the next startup reconciles the unfinished task. The bridge is killed
    // first so it cannot outlive the daemon and hold port 8788.
    const std::chrono::milliseconds grace{5000};
    std::thread watchdog([grace, &bridge_supervisor] {
        std::this_thread::sleep_for(grace + std::chrono::seconds(2));
        LOG_ERROR("daemon: workers did not stop within the grace period; "
                  "hard exit");
        bridge_supervisor.KillNow();
        std::_Exit(0);
    });
    watchdog.detach();

    if (!service.Stop(grace))
    {
        LOG_ERROR("daemon: workers are still running; hard exit");
        bridge_supervisor.KillNow();
        std::_Exit(0);
    }
    // Workers are done, so no turn is using the bridge. Reap it now instead of
    // leaving an orphan that would block the next daemon's startup.
    bridge_supervisor.Stop();
    stop.Detach(&dispatch);
    return 0;
}

} // namespace

int main()
{
    try
    {
        return Run();
    }
    catch (const std::exception& error)
    {
        LOG_ERROR("daemon: fatal error: " << error.what());
        return 1;
    }
    catch (...)
    {
        LOG_ERROR("daemon: fatal unknown error");
        return 1;
    }
}
