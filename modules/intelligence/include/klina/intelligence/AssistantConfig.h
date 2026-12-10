#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "klina/common/Result.h"

namespace klina::intelligence
{

// Web-editable assistant settings, shared by the console (which writes the
// file) and the daemon (which reads it on every turn). The API key itself is
// never part of this document: `credential` is a reference to an owner-only
// credential file resolved through the credential store.
//
// The architecture is deliberately split into a brain and an executor:
//   brain (API)  - the model that decides. `mode` selects it.
//   executor     - the agent that acts. `executor` selects it.
//
// Brains:
//   LocalModel    - an OpenAI-compatible chat endpoint (Ollama/llama.cpp/Qwen)
//   RemoteModel   - an Anthropic-compatible Messages endpoint (DeepSeek/Claude)
//   ExternalAgent - an HTTP agent service (Claude Code/Codex-style)
//
// Executors:
//   Builtin       - Klina's audited ToolExecutor path. The brain may only
//                   propose calls; ToolExecutor + Policy + WriteGate execute.
//   ClaudeCode    - a local full-permission agent (the bridge). It has its own
//                   loop and may use the host and the device MCP tools. Every
//                   device write still returns through ToolExecutor.
//
// The framework is intentionally extensible: a future AGI adds a new brain or
// executor kind and implements the interfaces in AssistantEngine.h. Unknown
// kinds are rejected, never silently downgraded.
struct AssistantConfig
{
    enum class Mode
    {
        LocalModel = 0,  // offline OpenAI-compatible /chat/completions
        RemoteModel,     // remote Anthropic-compatible /v1/messages
        ExternalAgent,   // external agent HTTP API
    };

    enum class Executor
    {
        Builtin = 0,  // propose calls, execute through ToolExecutor
        ClaudeCode,   // full-permission local agent (bridge + MCP)
    };

    enum class Permission
    {
        Ask = 0,  // plan only, ask before edits
        Edits,    // accept file edits
        Auto,     // accept edits and shell
        Full,     // no approvals, no sandbox
    };

    // ---- brain (API) ----
    Mode mode = Mode::RemoteModel;
    std::string base_url;
    std::string model;
    // Absolute path of the credential file, empty when no key is saved.
    std::string credential;

    // ---- executor (agent) ----
    Executor executor = Executor::Builtin;
    Permission permission = Permission::Full;
    // Full-agent endpoint. Empty means the documented loopback default.
    std::string executor_endpoint;
    // Optional bearer token for the full-agent endpoint, stored as a reference.
    std::string executor_credential;
};

// A named, selectable assistant configuration. The console presents these as
// cards: create, edit, delete and select. Exactly one profile is active; the
// daemon reads it on every turn, which is why the active profile is also
// flattened into the top level of assistant.json for older readers.
struct AssistantProfile
{
    std::string id;
    std::string name;
    AssistantConfig config;
};

// Kernel accents the desktop can draw around the hologram core. The console
// exposes them as independent switches; the defaults are the restrained look
// (soft bloom only), so old configs render exactly as before.
struct AssistantEffects
{
    bool coreGlow = true;
    bool highlightCore = false;
    bool horizontalStreak = false;
    bool verticalPillar = false;
    bool energyRays = false;
    // Highlight-core tuning, 1.0 is the original look. Brightness is clamped
    // to 0.1-2.0 and size to 0.3-3.0 when writing.
    double highlightBrightness = 1.0;
    double highlightSize = 1.0;

    bool operator==(const AssistantEffects& other) const
    {
        return coreGlow == other.coreGlow
            && highlightCore == other.highlightCore
            && horizontalStreak == other.horizontalStreak
            && verticalPillar == other.verticalPillar
            && energyRays == other.energyRays
            && highlightBrightness == other.highlightBrightness
            && highlightSize == other.highlightSize;
    }
    bool operator!=(const AssistantEffects& other) const
    {
        return !(*this == other);
    }
};

// Local presentation settings. They describe this desktop, not a brain or an
// executor, so they are shared by every profile and edited separately.
//   voice   - Kokoro voice id, for example "zf_001" (Chinese female)
//   effects - optional kernel accents
struct AssistantAppearance
{
    std::string voice = "zf_001";
    AssistantEffects effects;
    // Bottom-of-window reply text. Off by default: the visual is the answer.
    bool subtitles = false;
};

// What the desktop does after a reply finishes speaking.
//   standard    - drop the scene and return to the idle orb (historical).
//   exploration - keep the scene on stage and hand the camera to the user.
struct AssistantExploration
{
    // Kept for forward compatibility: the mode above already selects whether
    // exploration runs, and a disabled block with mode=exploration is read as
    // standard.
    bool enabled = false;
    // 30-3600 s. The desktop counts from the last real input, not from the
    // wall clock, and never while a turn is active.
    double inactivityTimeoutSeconds = 300.0;
    // Degrees of rotation per pixel of pointer travel.
    double mouseSensitivity = 0.12;
    // Metres (scene units) per second at the base tier.
    double moveSpeed = 3.0;
    double sprintMultiplier = 2.5;
    bool invertY = false;
    bool collisionEnabled = true;
};

struct AssistantExperience
{
    // "standard" | "exploration".
    std::string postAnswerMode = "standard";
    AssistantExploration exploration;
    // Monotonic revision written by the console on every experience change.
    // The desktop echoes it in its applied-ack file so the console can show
    // "已生效" instead of guessing from the file mtime.
    std::int64_t revision = 0;
};

struct AssistantBook
{
    std::vector<AssistantProfile> profiles;
    std::string selected_id;
    AssistantAppearance appearance;
    AssistantExperience experience;

    const AssistantProfile* Selected() const;
    AssistantProfile* Selected();
};

constexpr std::size_t kMaxAssistantProfiles = 32;
constexpr const char* kPostAnswerStandard = "standard";
constexpr const char* kPostAnswerExploration = "exploration";

// Validates and clamps an experience block. Errors are user-facing.
bool ValidateAssistantExperience(const AssistantExperience& experience,
                                 std::string* error);

// The desktop echoes the experience revision it has applied here. The console
// reads it to tell "已生效" apart from "等待桌面连接"; the desktop refreshes
// `seen_at_ms` while it is polling so a disconnected window goes stale.
std::string AssistantExperienceAckPath(const std::string& runtime_dir);

struct AssistantExperienceAck
{
    std::int64_t revision = -1;
    std::int64_t applied_at_ms = 0;
    std::int64_t seen_at_ms = 0;
    // The mode the desktop is actually running, after clamping.
    std::string mode;
};

// Missing/corrupt ack returns NotFound or InvalidArgument; callers treat both
// as "the desktop has not applied anything yet".
common::Result<AssistantExperienceAck> LoadAssistantExperienceAck(
    const std::string& runtime_dir);
common::Result<void> WriteAssistantExperienceAck(
    const std::string& runtime_dir, const AssistantExperienceAck& ack);

// Validates a voice identifier (letters, digits, '_' and '-', 1-32 bytes).
bool ValidateAssistantVoice(const std::string& voice, std::string* error);

const char* AssistantModeName(AssistantConfig::Mode mode);
bool TryParseAssistantMode(std::string_view text, AssistantConfig::Mode& mode);

const char* AssistantExecutorName(AssistantConfig::Executor executor);
bool TryParseAssistantExecutor(std::string_view text,
                               AssistantConfig::Executor& executor);
const char* AssistantPermissionName(AssistantConfig::Permission permission);
bool TryParseAssistantPermission(std::string_view text,
                                 AssistantConfig::Permission& permission);

// Mode properties used by the console and daemon.
bool AssistantModeUsesModel(AssistantConfig::Mode mode);
bool AssistantModeRequiresKey(AssistantConfig::Mode mode);

// Suggested values shown when a mode is first selected.
const char* AssistantDefaultBaseUrl(AssistantConfig::Mode mode);
const char* AssistantDefaultModel(AssistantConfig::Mode mode);
const char* AssistantDefaultExecutorEndpoint();

// True when this brain/executor pair is meaningful. Claude Code speaks the
// Anthropic Messages protocol, so it needs a remote (or Anthropic-compatible)
// brain; the built-in executor works with every brain. The error text is
// user-facing.
bool ValidateAssistantCombination(const AssistantConfig& config,
                                  std::string* error);

// runtime_dir/assistant.json. The file contains no secret.
std::string AssistantConfigPath(const std::string& runtime_dir);

// A generated, URL-safe identifier for a new profile.
std::string NewAssistantProfileId();
// A user-facing name derived from the brain/executor choice.
std::string AssistantProfileDefaultName(const AssistantConfig& config);
// Profile names are display text only: 1-64 bytes, no control characters.
bool ValidateAssistantProfileName(const std::string& name, std::string* error);

// Loads the profile book. A file written by an older build (one flat config)
// is read as a single profile, so upgrades keep the saved assistant.
common::Result<AssistantBook> LoadAssistantBook(const std::string& runtime_dir);

// Writes every profile and flattens the selected one into the top level so
// `LoadAssistantConfig` and older daemons keep working.
common::Result<void> WriteAssistantBook(const std::string& runtime_dir,
                                        const AssistantBook& book);

// Returns NotFound when no web configuration has been saved yet.
common::Result<AssistantConfig> LoadAssistantConfig(const std::string& runtime_dir);

// Writes the file owner-only (0600) via a temporary file + rename.
common::Result<void> WriteAssistantConfig(const std::string& runtime_dir,
                                          const AssistantConfig& config);

// True when the saved configuration has everything the selected mode needs.
bool AssistantConfigured(const AssistantConfig& config);

// Validates an endpoint URL. Error text is user-facing.
bool ValidateAssistantBaseUrl(const std::string& url, std::string* error);

// Validates a model name (letters, digits, '-', '_', '.', ':', '/'). Error
// text is user-facing.
bool ValidateAssistantModel(const std::string& model, std::string* error);

} // namespace klina::intelligence
