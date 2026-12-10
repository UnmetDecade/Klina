#include "klina/intelligence/AssistantConfig.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"

namespace klina::intelligence
{

namespace
{

using common::JsonValue;

constexpr const char* kConfigFile = "assistant.json";
constexpr std::size_t kMaxConfigBytes = 64 * 1024;

bool HasControlOrSpace(const std::string& text)
{
    for (const char character : text)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        if (value <= 0x20 || value == 0x7f)
        {
            return true;
        }
    }
    return false;
}

common::Result<void> WritePrivateFile(const std::string& path,
                                      const std::string& contents)
{
    const std::string temporary = path + ".tmp";
    ::unlink(temporary.c_str());
    const int fd = ::open(temporary.c_str(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "cannot create the assistant config: "
                + std::string(std::strerror(errno))));
    }
    std::size_t offset = 0;
    while (offset < contents.size())
    {
        const ssize_t written =
            ::write(fd, contents.data() + offset, contents.size() - offset);
        if (written <= 0)
        {
            ::close(fd);
            ::unlink(temporary.c_str());
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::Internal,
                "cannot write the assistant config"));
        }
        offset += static_cast<std::size_t>(written);
    }
    ::fsync(fd);
    ::close(fd);
    if (::rename(temporary.c_str(), path.c_str()) != 0)
    {
        ::unlink(temporary.c_str());
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "cannot replace the assistant config"));
    }
    return common::Result<void>::Ok();
}

common::Result<std::string> ReadConfigFile(const std::string& runtime_dir)
{
    if (runtime_dir.empty())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "runtime directory is empty"));
    }
    const std::string path = AssistantConfigPath(runtime_dir);
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::NotFound, "no saved assistant configuration"));
    }
    std::string contents;
    char buffer[4096];
    while (true)
    {
        const ssize_t received = ::read(fd, buffer, sizeof(buffer));
        if (received < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            ::close(fd);
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::Internal,
                "cannot read the assistant config"));
        }
        if (received == 0)
        {
            break;
        }
        contents.append(buffer, static_cast<std::size_t>(received));
        if (contents.size() > kMaxConfigBytes)
        {
            ::close(fd);
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "assistant config is too large"));
        }
    }
    ::close(fd);
    return common::Result<std::string>::Ok(std::move(contents));
}

common::Result<JsonValue> ParseConfigDocument(const std::string& contents)
{
    JsonValue document;
    if (!JsonValue::TryParse(contents, document) || !document.IsObject())
    {
        return common::Result<JsonValue>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant config is malformed"));
    }
    return common::Result<JsonValue>::Ok(std::move(document));
}

// Parses the flat config fields shared by the legacy document and every
// profile object in the current document.
common::Result<void> ParseConfigFields(const JsonValue& document,
                                       AssistantConfig& config)
{
    const std::string mode = document.StringOr("mode", "remote_model");
    if (!TryParseAssistantMode(mode, config.mode))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant mode is unknown"));
    }
    config.base_url = document.StringOr("base_url", std::string());
    config.model = document.StringOr("model", std::string());
    config.credential = document.StringOr("credential", std::string());
    const std::string executor =
        document.StringOr("executor", std::string("builtin"));
    if (!TryParseAssistantExecutor(executor, config.executor))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant executor is unknown"));
    }
    const std::string permission =
        document.StringOr("permission", std::string("full"));
    if (!TryParseAssistantPermission(permission, config.permission))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant permission is unknown"));
    }
    config.executor_endpoint =
        document.StringOr("executor_endpoint", std::string());
    config.executor_credential =
        document.StringOr("executor_credential", std::string());
    if (config.base_url.size() > 2048 || config.model.size() > 128
        || config.credential.size() > 4096
        || config.executor_endpoint.size() > 2048
        || config.executor_credential.size() > 4096)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant config field is too long"));
    }
    return common::Result<void>::Ok();
}

bool IsProfileId(std::string_view text)
{
    if (text.empty() || text.size() > 64)
    {
        return false;
    }
    for (const char character : text)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        const bool allowed = (value >= 'a' && value <= 'z')
            || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9') || value == '-' || value == '_';
        if (!allowed)
        {
            return false;
        }
    }
    return true;
}

common::Result<void> ValidateConfigFields(const AssistantConfig& config)
{
    std::string url_error;
    if (!config.base_url.empty()
        && !ValidateAssistantBaseUrl(config.base_url, &url_error))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument, url_error));
    }
    std::string model_error;
    if (!config.model.empty()
        && !ValidateAssistantModel(config.model, &model_error))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument, model_error));
    }
    std::string executor_error;
    if (!config.executor_endpoint.empty()
        && !ValidateAssistantBaseUrl(config.executor_endpoint, &executor_error))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, executor_error));
    }
    std::string combination_error;
    if (!ValidateAssistantCombination(config, &combination_error))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, combination_error));
    }
    return common::Result<void>::Ok();
}

JsonValue::Object ProfileFields(const AssistantProfile& profile)
{
    JsonValue::Object entry{
        {"id", JsonValue(profile.id)},
        {"name", JsonValue(profile.name)},
        {"mode", JsonValue(AssistantModeName(profile.config.mode))},
        {"base_url", JsonValue(profile.config.base_url)},
        {"model", JsonValue(profile.config.model)},
        {"credential", JsonValue(profile.config.credential)},
        {"executor",
         JsonValue(AssistantExecutorName(profile.config.executor))},
        {"permission",
         JsonValue(AssistantPermissionName(profile.config.permission))},
        {"executor_endpoint", JsonValue(profile.config.executor_endpoint)},
        {"executor_credential",
         JsonValue(profile.config.executor_credential)},
    };
    return entry;
}

} // namespace

const char* AssistantModeName(AssistantConfig::Mode mode)
{
    switch (mode)
    {
    case AssistantConfig::Mode::LocalModel:
        return "local_model";
    case AssistantConfig::Mode::ExternalAgent:
        return "external_agent";
    case AssistantConfig::Mode::RemoteModel:
    default:
        return "remote_model";
    }
}

bool TryParseAssistantMode(std::string_view text, AssistantConfig::Mode& mode)
{
    // The pre-refactor names stay readable: "auto" and "cloud" both meant the
    // remote model, and "local" meant the deterministic local agent that no
    // longer exists.
    if (text == "remote_model" || text == "remote" || text == "cloud"
        || text == "auto")
    {
        mode = AssistantConfig::Mode::RemoteModel;
        return true;
    }
    if (text == "local_model" || text == "local")
    {
        mode = AssistantConfig::Mode::LocalModel;
        return true;
    }
    if (text == "external_agent" || text == "external")
    {
        mode = AssistantConfig::Mode::ExternalAgent;
        return true;
    }
    return false;
}

const char* AssistantExecutorName(AssistantConfig::Executor executor)
{
    switch (executor)
    {
    case AssistantConfig::Executor::ClaudeCode:
        return "claude_code";
    case AssistantConfig::Executor::Builtin:
    default:
        return "builtin";
    }
}

bool TryParseAssistantExecutor(std::string_view text,
                               AssistantConfig::Executor& executor)
{
    if (text == "builtin" || text == "internal")
    {
        executor = AssistantConfig::Executor::Builtin;
        return true;
    }
    if (text == "claude_code" || text == "claude-code" || text == "claude")
    {
        executor = AssistantConfig::Executor::ClaudeCode;
        return true;
    }
    return false;
}

const char* AssistantPermissionName(AssistantConfig::Permission permission)
{
    switch (permission)
    {
    case AssistantConfig::Permission::Ask:
        return "ask";
    case AssistantConfig::Permission::Edits:
        return "edits";
    case AssistantConfig::Permission::Auto:
        return "auto";
    case AssistantConfig::Permission::Full:
    default:
        return "full";
    }
}

bool TryParseAssistantPermission(std::string_view text,
                                 AssistantConfig::Permission& permission)
{
    if (text == "ask" || text == "plan")
    {
        permission = AssistantConfig::Permission::Ask;
        return true;
    }
    if (text == "edits" || text == "accept_edits")
    {
        permission = AssistantConfig::Permission::Edits;
        return true;
    }
    if (text == "auto")
    {
        permission = AssistantConfig::Permission::Auto;
        return true;
    }
    if (text == "full" || text == "dangerous")
    {
        permission = AssistantConfig::Permission::Full;
        return true;
    }
    return false;
}

const char* AssistantDefaultExecutorEndpoint()
{
    return "http://127.0.0.1:8788/v1/agent";
}

bool ValidateAssistantCombination(const AssistantConfig& config,
                                  std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error != nullptr)
        {
            *error = message;
        }
        return false;
    };
    if (config.executor == AssistantConfig::Executor::ClaudeCode
        && config.mode != AssistantConfig::Mode::RemoteModel)
    {
        return fail("Claude Code 执行器需要 Anthropic 兼容的远程模型；"
                    "请把大脑切换为远程模型");
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

bool AssistantModeUsesModel(AssistantConfig::Mode mode)
{
    return mode != AssistantConfig::Mode::ExternalAgent;
}

bool AssistantModeRequiresKey(AssistantConfig::Mode mode)
{
    return mode == AssistantConfig::Mode::RemoteModel;
}

const char* AssistantDefaultBaseUrl(AssistantConfig::Mode mode)
{
    switch (mode)
    {
    case AssistantConfig::Mode::LocalModel:
        return "http://127.0.0.1:11434/v1";
    case AssistantConfig::Mode::ExternalAgent:
        return "http://127.0.0.1:8788/v1/agent";
    case AssistantConfig::Mode::RemoteModel:
    default:
        return "https://api.deepseek.com/anthropic";
    }
}

const char* AssistantDefaultModel(AssistantConfig::Mode mode)
{
    switch (mode)
    {
    case AssistantConfig::Mode::LocalModel:
        return "qwen2.5:7b";
    case AssistantConfig::Mode::ExternalAgent:
        return "";
    case AssistantConfig::Mode::RemoteModel:
    default:
        return "deepseek-chat";
    }
}

std::string AssistantConfigPath(const std::string& runtime_dir)
{
    return runtime_dir + "/" + kConfigFile;
}

std::string AssistantExperienceAckPath(const std::string& runtime_dir)
{
    return runtime_dir + "/experience_applied.json";
}

common::Result<AssistantExperienceAck> LoadAssistantExperienceAck(
    const std::string& runtime_dir)
{
    if (runtime_dir.empty())
    {
        return common::Result<AssistantExperienceAck>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "runtime directory is empty"));
    }
    std::ifstream in(AssistantExperienceAckPath(runtime_dir), std::ios::binary);
    if (!in)
    {
        return common::Result<AssistantExperienceAck>::Err(common::MakeError(
            common::ErrorCode::NotFound, "no desktop experience ack yet"));
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    if (text.size() > 8u * 1024u)
    {
        return common::Result<AssistantExperienceAck>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "experience ack is too large"));
    }
    JsonValue document;
    if (!JsonValue::TryParse(text, document) || !document.IsObject())
    {
        return common::Result<AssistantExperienceAck>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "experience ack is malformed"));
    }
    AssistantExperienceAck ack;
    ack.revision = document.IntOr("revision", -1);
    ack.applied_at_ms = document.IntOr("applied_at_ms", 0);
    ack.seen_at_ms = document.IntOr("seen_at_ms", 0);
    ack.mode = document.StringOr("mode", std::string());
    return common::Result<AssistantExperienceAck>::Ok(std::move(ack));
}

common::Result<void> WriteAssistantExperienceAck(
    const std::string& runtime_dir, const AssistantExperienceAck& ack)
{
    if (runtime_dir.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "runtime directory is empty"));
    }
    const JsonValue document(JsonValue::Object{
        {"version", JsonValue(1)},
        {"revision", JsonValue(ack.revision)},
        {"applied_at_ms", JsonValue(ack.applied_at_ms)},
        {"seen_at_ms", JsonValue(ack.seen_at_ms)},
        {"mode", JsonValue(ack.mode)},
    });
    return WritePrivateFile(AssistantExperienceAckPath(runtime_dir),
                            document.Dump());
}

common::Result<AssistantConfig> LoadAssistantConfig(
    const std::string& runtime_dir)
{
    const common::Result<std::string> contents = ReadConfigFile(runtime_dir);
    if (!contents.ok())
    {
        return common::Result<AssistantConfig>::Err(contents.GetError());
    }
    const common::Result<JsonValue> parsed =
        ParseConfigDocument(contents.Value());
    if (!parsed.ok())
    {
        return common::Result<AssistantConfig>::Err(parsed.GetError());
    }
    AssistantConfig config;
    const common::Result<void> fields =
        ParseConfigFields(parsed.Value(), config);
    if (!fields.ok())
    {
        return common::Result<AssistantConfig>::Err(fields.GetError());
    }
    return common::Result<AssistantConfig>::Ok(std::move(config));
}

const AssistantProfile* AssistantBook::Selected() const
{
    for (const AssistantProfile& profile : profiles)
    {
        if (profile.id == selected_id)
        {
            return &profile;
        }
    }
    return nullptr;
}

AssistantProfile* AssistantBook::Selected()
{
    for (AssistantProfile& profile : profiles)
    {
        if (profile.id == selected_id)
        {
            return &profile;
        }
    }
    return nullptr;
}

std::string NewAssistantProfileId()
{
    return common::Uuid::Generate().ToString();
}

std::string AssistantProfileDefaultName(const AssistantConfig& config)
{
    const char* brain = config.mode == AssistantConfig::Mode::LocalModel
        ? "本地模型"
        : (config.mode == AssistantConfig::Mode::ExternalAgent ? "外部 Agent"
                                                               : "远程模型");
    std::string name = config.executor == AssistantConfig::Executor::ClaudeCode
        ? "Claude Code"
        : brain;
    if (AssistantModeUsesModel(config.mode) && !config.model.empty())
    {
        name += " · " + config.model;
    }
    return name;
}

bool ValidateAssistantProfileName(const std::string& name, std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error != nullptr)
        {
            *error = message;
        }
        return false;
    };
    if (name.empty() || name.size() > 64)
    {
        return fail("助手名称长度无效");
    }
    bool visible = false;
    for (const char character : name)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        if (value < 0x20 || value == 0x7f)
        {
            return fail("助手名称不能包含控制字符");
        }
        if (value > 0x20)
        {
            visible = true;
        }
    }
    if (!visible)
    {
        return fail("助手名称不能为空");
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

bool ValidateAssistantVoice(const std::string& voice, std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error != nullptr)
        {
            *error = message;
        }
        return false;
    };
    if (voice.empty() || voice.size() > 32)
    {
        return fail("音色编号长度无效");
    }
    for (const char character : voice)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        const bool allowed = (value >= 'a' && value <= 'z')
            || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9') || value == '_' || value == '-';
        if (!allowed)
        {
            return fail("音色编号只能包含字母、数字、下划线和连字符");
        }
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

// Appearance is presentation only, so loading is lenient: an unknown or
// corrupt value falls back to the default instead of blocking the assistant.
AssistantAppearance ParseAppearance(const JsonValue& document)
{
    AssistantAppearance appearance;
    const JsonValue* object = document.Find("appearance");
    if (object == nullptr || !object->IsObject())
    {
        return appearance;
    }
    std::string error;
    const std::string voice = object->StringOr("voice", std::string());
    if (ValidateAssistantVoice(voice, &error))
    {
        appearance.voice = voice;
    }
    appearance.subtitles = object->BoolOr("subtitles", appearance.subtitles);
    // Kernel accents are optional; missing keys keep the restrained defaults.
    const JsonValue* effects = object->Find("effects");
    if (effects != nullptr && effects->IsObject())
    {
        appearance.effects.coreGlow =
            effects->BoolOr("core_glow", appearance.effects.coreGlow);
        appearance.effects.highlightCore =
            effects->BoolOr("highlight_core", appearance.effects.highlightCore);
        appearance.effects.horizontalStreak =
            effects->BoolOr("horizontal_streak",
                            appearance.effects.horizontalStreak);
        appearance.effects.verticalPillar =
            effects->BoolOr("vertical_pillar",
                            appearance.effects.verticalPillar);
        appearance.effects.energyRays =
            effects->BoolOr("energy_rays", appearance.effects.energyRays);
        const auto readRatio = [effects](const char* key, double fallback) {
            const JsonValue* value = effects->Find(key);
            if (value == nullptr || !value->IsNumber())
            {
                return fallback;
            }
            return value->AsDouble(fallback);
        };
        appearance.effects.highlightBrightness =
            std::clamp(readRatio("highlight_brightness", 1.0), 0.1, 2.0);
        appearance.effects.highlightSize =
            std::clamp(readRatio("highlight_size", 1.0), 0.3, 3.0);
    }
    return appearance;
}

// Experience is presentation policy, not a brain setting. Loading is lenient
// for the same reason appearance is: a bad optional block must never stop the
// assistant from starting. Out-of-range numbers are clamped to the documented
// limits; an unknown mode falls back to standard.
AssistantExperience ParseExperience(const JsonValue& document)
{
    AssistantExperience experience;
    const JsonValue* object = document.Find("experience");
    if (object == nullptr || !object->IsObject())
    {
        return experience;
    }
    const std::string mode =
        object->StringOr("post_answer_mode", experience.postAnswerMode);
    if (mode == kPostAnswerExploration || mode == kPostAnswerStandard)
    {
        experience.postAnswerMode = mode;
    }
    const JsonValue* revision = object->Find("revision");
    if (revision != nullptr && revision->IsNumber())
    {
        experience.revision = revision->AsInt(0);
    }
    const JsonValue* exploration = object->Find("exploration");
    if (exploration == nullptr || !exploration->IsObject())
    {
        return experience;
    }
    AssistantExploration& out = experience.exploration;
    out.enabled = exploration->BoolOr("enabled", out.enabled);
    const auto readNumber = [exploration](const char* key, double fallback)
    {
        const JsonValue* value = exploration->Find(key);
        if (value == nullptr || !value->IsNumber())
        {
            return fallback;
        }
        return value->AsDouble(fallback);
    };
    out.inactivityTimeoutSeconds =
        std::clamp(readNumber("inactivity_timeout_seconds",
                              out.inactivityTimeoutSeconds),
                   30.0, 3600.0);
    out.mouseSensitivity =
        std::clamp(readNumber("mouse_sensitivity", out.mouseSensitivity),
                   0.02, 1.0);
    out.moveSpeed = std::clamp(readNumber("move_speed", out.moveSpeed),
                               0.2, 20.0);
    out.sprintMultiplier =
        std::clamp(readNumber("sprint_multiplier", out.sprintMultiplier),
                   1.0, 6.0);
    out.invertY = exploration->BoolOr("invert_y", out.invertY);
    out.collisionEnabled =
        exploration->BoolOr("collision_enabled", out.collisionEnabled);
    return experience;
}

bool ValidateAssistantExperience(const AssistantExperience& experience,
                                 std::string* error)
{
    if (experience.postAnswerMode != kPostAnswerStandard
        && experience.postAnswerMode != kPostAnswerExploration)
    {
        if (error != nullptr)
        {
            *error = "post_answer_mode must be standard or exploration";
        }
        return false;
    }
    const AssistantExploration& exploration = experience.exploration;
    if (exploration.inactivityTimeoutSeconds < 30.0
        || exploration.inactivityTimeoutSeconds > 3600.0)
    {
        if (error != nullptr)
        {
            *error = "inactivity_timeout_seconds must be 30-3600";
        }
        return false;
    }
    if (exploration.mouseSensitivity < 0.02
        || exploration.mouseSensitivity > 1.0)
    {
        if (error != nullptr)
        {
            *error = "mouse_sensitivity must be 0.02-1";
        }
        return false;
    }
    if (exploration.moveSpeed < 0.2 || exploration.moveSpeed > 20.0)
    {
        if (error != nullptr)
        {
            *error = "move_speed must be 0.2-20";
        }
        return false;
    }
    if (exploration.sprintMultiplier < 1.0
        || exploration.sprintMultiplier > 6.0)
    {
        if (error != nullptr)
        {
            *error = "sprint_multiplier must be 1-6";
        }
        return false;
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

common::Result<AssistantBook> LoadAssistantBook(const std::string& runtime_dir)
{
    const common::Result<std::string> contents = ReadConfigFile(runtime_dir);
    if (!contents.ok())
    {
        return common::Result<AssistantBook>::Err(contents.GetError());
    }
    const common::Result<JsonValue> parsed =
        ParseConfigDocument(contents.Value());
    if (!parsed.ok())
    {
        return common::Result<AssistantBook>::Err(parsed.GetError());
    }
    const JsonValue& document = parsed.Value();
    const JsonValue* list = document.Find("profiles");
    if (list == nullptr)
    {
        // Legacy single-config document: read it as one profile so an upgrade
        // does not lose the configured assistant.
        AssistantProfile profile;
        profile.id = "default";
        const common::Result<void> fields =
            ParseConfigFields(document, profile.config);
        if (!fields.ok())
        {
            return common::Result<AssistantBook>::Err(fields.GetError());
        }
        profile.name = AssistantProfileDefaultName(profile.config);
        AssistantBook book;
        book.appearance = ParseAppearance(document);
        book.experience = ParseExperience(document);
        book.profiles.push_back(std::move(profile));
        book.selected_id = book.profiles.front().id;
        return common::Result<AssistantBook>::Ok(std::move(book));
    }
    if (!list->IsArray())
    {
        return common::Result<AssistantBook>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant profiles are malformed"));
    }
    if (list->Items().size() > kMaxAssistantProfiles)
    {
        return common::Result<AssistantBook>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant has too many profiles"));
    }
    AssistantBook book;
    for (const JsonValue& item : list->Items())
    {
        if (!item.IsObject())
        {
            return common::Result<AssistantBook>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "assistant profile is malformed"));
        }
        AssistantProfile profile;
        profile.id = item.StringOr("id", std::string());
        if (!IsProfileId(profile.id))
        {
            return common::Result<AssistantBook>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "assistant profile id is malformed"));
        }
        for (const AssistantProfile& existing : book.profiles)
        {
            if (existing.id == profile.id)
            {
                return common::Result<AssistantBook>::Err(common::MakeError(
                    common::ErrorCode::InvalidArgument,
                    "assistant profile ids are duplicated"));
            }
        }
        profile.name = item.StringOr("name", std::string());
        const common::Result<void> fields =
            ParseConfigFields(item, profile.config);
        if (!fields.ok())
        {
            return common::Result<AssistantBook>::Err(fields.GetError());
        }
        if (profile.name.empty())
        {
            profile.name = AssistantProfileDefaultName(profile.config);
        }
        book.profiles.push_back(std::move(profile));
    }
    book.selected_id = document.StringOr("selected", std::string());
    if (!book.profiles.empty() && book.Selected() == nullptr)
    {
        book.selected_id = book.profiles.front().id;
    }
    book.appearance = ParseAppearance(document);
    book.experience = ParseExperience(document);
    return common::Result<AssistantBook>::Ok(std::move(book));
}

common::Result<void> WriteAssistantBook(const std::string& runtime_dir,
                                        const AssistantBook& input)
{
    if (runtime_dir.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "runtime directory is empty"));
    }
    if (input.profiles.size() > kMaxAssistantProfiles)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "assistant has too many profiles"));
    }
    AssistantBook book = input;
    for (std::size_t index = 0; index < book.profiles.size(); ++index)
    {
        AssistantProfile& profile = book.profiles[index];
        if (!IsProfileId(profile.id))
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "assistant profile id is malformed"));
        }
        for (std::size_t other = 0; other < index; ++other)
        {
            if (book.profiles[other].id == profile.id)
            {
                return common::Result<void>::Err(common::MakeError(
                    common::ErrorCode::InvalidArgument,
                    "assistant profile ids are duplicated"));
            }
        }
        std::string name_error;
        if (!ValidateAssistantProfileName(profile.name, &name_error))
        {
            return common::Result<void>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument, name_error));
        }
        const common::Result<void> fields =
            ValidateConfigFields(profile.config);
        if (!fields.ok())
        {
            return common::Result<void>::Err(fields.GetError());
        }
    }
    if (book.profiles.empty())
    {
        book.selected_id.clear();
    }
    else if (book.Selected() == nullptr)
    {
        book.selected_id = book.profiles.front().id;
    }
    std::string appearance_error;
    if (!ValidateAssistantVoice(book.appearance.voice, &appearance_error))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, appearance_error));
    }
    std::string experience_error;
    if (!ValidateAssistantExperience(book.experience, &experience_error))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, experience_error));
    }
    JsonValue::Object root{
        {"version", JsonValue(2)},
        {"selected", JsonValue(book.selected_id)},
        {"updated_at_ms", JsonValue(common::UnixMillis(common::Now()))},
        {"appearance",
         JsonValue(JsonValue::Object{
             {"voice", JsonValue(book.appearance.voice)},
             {"subtitles", JsonValue(book.appearance.subtitles)},
             {"effects",
              JsonValue(JsonValue::Object{
                  {"core_glow", JsonValue(book.appearance.effects.coreGlow)},
                  {"highlight_core",
                   JsonValue(book.appearance.effects.highlightCore)},
                  {"highlight_brightness",
                   JsonValue(book.appearance.effects.highlightBrightness)},
                  {"highlight_size",
                   JsonValue(book.appearance.effects.highlightSize)},
                  {"horizontal_streak",
                   JsonValue(book.appearance.effects.horizontalStreak)},
                  {"vertical_pillar",
                   JsonValue(book.appearance.effects.verticalPillar)},
                  {"energy_rays",
                   JsonValue(book.appearance.effects.energyRays)},
              })},
         })},
        {"experience",
         JsonValue(JsonValue::Object{
             {"post_answer_mode", JsonValue(book.experience.postAnswerMode)},
             {"revision", JsonValue(book.experience.revision)},
             {"exploration",
              JsonValue(JsonValue::Object{
                  {"enabled",
                   JsonValue(book.experience.exploration.enabled)},
                  {"inactivity_timeout_seconds",
                   JsonValue(book.experience.exploration
                                 .inactivityTimeoutSeconds)},
                  {"mouse_sensitivity",
                   JsonValue(book.experience.exploration.mouseSensitivity)},
                  {"move_speed",
                   JsonValue(book.experience.exploration.moveSpeed)},
                  {"sprint_multiplier",
                   JsonValue(book.experience.exploration
                                 .sprintMultiplier)},
                  {"invert_y",
                   JsonValue(book.experience.exploration.invertY)},
                  {"collision_enabled",
                   JsonValue(book.experience.exploration.collisionEnabled)},
              })},
         })},
    };
    JsonValue::Array profiles;
    profiles.reserve(book.profiles.size());
    for (const AssistantProfile& profile : book.profiles)
    {
        profiles.emplace_back(ProfileFields(profile));
    }
    root["profiles"] = JsonValue(std::move(profiles));
    // Flattened copy for older readers (including the daemon's
    // LoadAssistantConfig). The two representations are always written
    // together, so they cannot drift.
    const AssistantProfile* selected = book.Selected();
    if (selected != nullptr)
    {
        root["mode"] =
            JsonValue(AssistantModeName(selected->config.mode));
        root["base_url"] = JsonValue(selected->config.base_url);
        root["model"] = JsonValue(selected->config.model);
        root["credential"] = JsonValue(selected->config.credential);
        root["executor"] =
            JsonValue(AssistantExecutorName(selected->config.executor));
        root["permission"] =
            JsonValue(AssistantPermissionName(selected->config.permission));
        root["executor_endpoint"] =
            JsonValue(selected->config.executor_endpoint);
        root["executor_credential"] =
            JsonValue(selected->config.executor_credential);
    }
    return WritePrivateFile(AssistantConfigPath(runtime_dir),
                            JsonValue(std::move(root)).Dump());
}

common::Result<void> WriteAssistantConfig(const std::string& runtime_dir,
                                          const AssistantConfig& config)
{
    if (runtime_dir.empty())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "runtime directory is empty"));
    }
    std::string url_error;
    if (!config.base_url.empty()
        && !ValidateAssistantBaseUrl(config.base_url, &url_error))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument, url_error));
    }
    std::string model_error;
    if (!config.model.empty()
        && !ValidateAssistantModel(config.model, &model_error))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument, model_error));
    }
    std::string executor_error;
    if (!config.executor_endpoint.empty()
        && !ValidateAssistantBaseUrl(config.executor_endpoint, &executor_error))
    {
        return common::Result<void>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              executor_error));
    }
    std::string combination_error;
    if (!ValidateAssistantCombination(config, &combination_error))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, combination_error));
    }
    JsonValue::Object object{
        {"mode", JsonValue(AssistantModeName(config.mode))},
        {"base_url", JsonValue(config.base_url)},
        {"model", JsonValue(config.model)},
        {"credential", JsonValue(config.credential)},
        {"executor", JsonValue(AssistantExecutorName(config.executor))},
        {"permission", JsonValue(AssistantPermissionName(config.permission))},
        {"executor_endpoint", JsonValue(config.executor_endpoint)},
        {"executor_credential", JsonValue(config.executor_credential)},
        {"updated_at_ms", JsonValue(common::UnixMillis(common::Now()))},
    };
    return WritePrivateFile(AssistantConfigPath(runtime_dir),
                            JsonValue(std::move(object)).Dump());
}

bool AssistantConfigured(const AssistantConfig& config)
{
    std::string combination_error;
    if (!ValidateAssistantCombination(config, &combination_error))
    {
        return false;
    }
    if (config.base_url.empty())
    {
        return false;
    }
    if (AssistantModeUsesModel(config.mode) && config.model.empty())
    {
        return false;
    }
    if (AssistantModeRequiresKey(config.mode) && config.credential.empty())
    {
        return false;
    }
    // A full agent executes with the configured API as its brain. It needs
    // that brain to be complete even though the built-in executor would only
    // need the endpoint.
    if (config.executor == AssistantConfig::Executor::ClaudeCode)
    {
        return config.mode == AssistantConfig::Mode::RemoteModel
            && !config.model.empty() && !config.credential.empty();
    }
    return true;
}

bool ValidateAssistantBaseUrl(const std::string& url, std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error != nullptr)
        {
            *error = message;
        }
        return false;
    };
    if (url.size() < 8 || url.size() > 2048)
    {
        return fail("API 地址长度无效");
    }
    if (HasControlOrSpace(url))
    {
        return fail("API 地址不能包含空格或控制字符");
    }
    std::size_t scheme_length = 0;
    if (url.rfind("https://", 0) == 0)
    {
        scheme_length = 8;
    }
    else if (url.rfind("http://", 0) == 0)
    {
        scheme_length = 7;
    }
    else
    {
        return fail("API 地址必须以 https:// 或 http:// 开头");
    }
    if (url.find('#') != std::string::npos)
    {
        return fail("API 地址不能包含片段");
    }
    const std::string remainder = url.substr(scheme_length);
    const std::size_t host_end = remainder.find_first_of("/:?");
    if (remainder.substr(0, host_end).empty())
    {
        return fail("API 地址必须包含主机名");
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

bool ValidateAssistantModel(const std::string& model, std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error != nullptr)
        {
            *error = message;
        }
        return false;
    };
    if (model.empty() || model.size() > 128)
    {
        return fail("模型名称长度无效");
    }
    for (const char character : model)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        const bool allowed = (value >= 'a' && value <= 'z')
            || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9') || value == '-' || value == '_'
            || value == '.' || value == ':' || value == '/';
        if (!allowed)
        {
            return fail("模型名称只能包含字母、数字、- _ . : /");
        }
    }
    if (error != nullptr)
    {
        error->clear();
    }
    return true;
}

} // namespace klina::intelligence
