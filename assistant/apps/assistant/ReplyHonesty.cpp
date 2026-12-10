#include "apps/assistant/ReplyHonesty.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "frontend/scene/SceneJson.h"

namespace klina::app
{

namespace json = klina::scene::json;

namespace
{

// The Completed payload may reach 64 KB; the audit block is read from it
// without trusting anything else.
inline constexpr std::size_t kMaxHonestyPayloadBytes = 64u * 1024u;

bool IsAsciiSpace(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

std::string Trim(std::string text)
{
    std::size_t begin = 0;
    while (begin < text.size() && IsAsciiSpace(text[begin]))
    {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && IsAsciiSpace(text[end - 1]))
    {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string LowerAscii(std::string text)
{
    for (char& ch : text)
    {
        if (ch >= 'A' && ch <= 'Z')
        {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return text;
}

bool Contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

bool ContainsAny(const std::string& text,
                 const std::vector<std::string>& needles)
{
    for (const std::string& needle : needles)
    {
        if (Contains(text, needle))
        {
            return true;
        }
    }
    return false;
}

bool Fail(std::string& error, const std::string& message)
{
    error = message;
    return false;
}

bool ReadText(const json::Value& object,
              const char* key,
              std::size_t maxBytes,
              bool required,
              std::string& out,
              const std::string& where,
              std::string& error)
{
    const json::Value* value = json::Find(object, key);
    if (value == nullptr)
    {
        if (required)
        {
            return Fail(error, where + " needs a string '" + key + "'");
        }
        out.clear();
        return true;
    }
    if (value->type != json::Value::Type::String)
    {
        return Fail(error, where + " field '" + key + "' must be a string");
    }
    std::string clean = json::SanitizeText(value->text);
    for (char& ch : clean)
    {
        if (ch == '\n' || ch == '\t' || ch == '\r')
        {
            ch = ' ';
        }
    }
    clean = json::ClampUtf8(std::move(clean), maxBytes);
    clean = Trim(std::move(clean));
    if (required && clean.empty())
    {
        return Fail(error, where + " field '" + key + "' is empty");
    }
    out = std::move(clean);
    return true;
}

bool ReadNumber(const json::Value& object,
                const char* key,
                double minValue,
                double maxValue,
                bool required,
                bool& present,
                double& out,
                const std::string& where,
                std::string& error)
{
    present = false;
    const json::Value* value = json::Find(object, key);
    if (value == nullptr)
    {
        if (required)
        {
            return Fail(error, where + " needs a number '" + key + "'");
        }
        return true;
    }
    if (value->type != json::Value::Type::Number
        || !std::isfinite(value->number))
    {
        return Fail(error, where + " field '" + key + "' must be finite");
    }
    if (value->number < minValue || value->number > maxValue)
    {
        char message[160];
        std::snprintf(message, sizeof(message),
                      "%s field '%s' is outside %g..%g", where.c_str(), key,
                      minValue, maxValue);
        return Fail(error, message);
    }
    present = true;
    out = value->number;
    return true;
}

struct AuditDevice
{
    std::string name;
    std::string status;
    bool hasState = false;
    bool on = false;
    // The one measured value the audit carries (brightness %, target °C).
    // Optional: a device without one is drawn with its name alone.
    bool hasValue = false;
    double value = 0.0;
    std::string unit;
};

bool IsConfirmedStatus(const std::string& status)
{
    const std::string normalized = LowerAscii(status);
    return normalized == "confirmed" || normalized == "ok"
        || normalized == "success" || normalized == "succeeded"
        || normalized == "executed" || normalized == "done"
        || normalized == "verified";
}

bool ParseAuditDevice(const json::Value& raw, AuditDevice& out)
{
    if (raw.type != json::Value::Type::Object)
    {
        return false;
    }
    static const char* kAllowed[] = {"name", "kind", "area", "status",
                                     "state", "value", "unit", "tool"};
    for (const auto& member : raw.members)
    {
        bool known = false;
        for (const char* key : kAllowed)
        {
            if (member.first == key)
            {
                known = true;
                break;
            }
        }
        if (!known)
        {
            return false;
        }
    }
    std::string error;
    if (!ReadText(raw, "name", 64, true, out.name, "audit.device", error)
        || !ReadText(raw, "status", 24, true, out.status, "audit.device",
                     error))
    {
        return false;
    }
    const json::Value* state = json::Find(raw, "state");
    if (state != nullptr)
    {
        if (state->type == json::Value::Type::Bool)
        {
            out.hasState = true;
            out.on = state->boolean;
        }
        else if (state->type == json::Value::Type::String)
        {
            const std::string text = LowerAscii(state->text);
            if (text == "on" || text == "true" || text == "open"
                || text == "开" || text == "打开")
            {
                out.hasState = true;
                out.on = true;
            }
            else if (text == "off" || text == "false" || text == "closed"
                     || text == "关" || text == "关闭")
            {
                out.hasState = true;
                out.on = false;
            }
        }
    }
    if (!ReadNumber(raw, "value", -1000.0, 1000.0, false, out.hasValue,
                    out.value, "audit.device", error)
        || !ReadText(raw, "unit", 12, false, out.unit, "audit.device", error))
    {
        return false;
    }
    return true;
}

struct AuditLive
{
    std::string kind;
    std::string source;
    std::string retrievedAt;
    // Optional weather reading. Weather no longer installs a fixed scene, but
    // the honesty gate still parses these fields so a malformed live_data
    // entry is rejected rather than half-accepted.
    std::string condition;
    bool hasTemperature = false;
    double temperatureC = 0.0;
};

bool ParseAuditLive(const json::Value& raw, AuditLive& out)
{
    if (raw.type != json::Value::Type::Object)
    {
        return false;
    }
    std::string error;
    if (!ReadText(raw, "kind", 24, true, out.kind, "audit.live_data", error)
        || !ReadText(raw, "source", 64, true, out.source, "audit.live_data",
                     error)
        || !ReadText(raw, "retrieved_at", 48, true, out.retrievedAt,
                     "audit.live_data", error)
        || !ReadText(raw, "condition", 24, false, out.condition,
                     "audit.live_data", error)
        || !ReadNumber(raw, "temperature_c", -90.0, 60.0, false,
                       out.hasTemperature, out.temperatureC,
                       "audit.live_data", error))
    {
        return false;
    }
    out.kind = LowerAscii(out.kind);
    out.condition = LowerAscii(out.condition);
    return true;
}

struct AuditClaims
{
    int confirmed = 0;
    int rejected = 0;
    std::vector<std::string> rejectedNames;
};

// The bridge reports per-turn tool evidence as a top-level `audit` member of
// the Completed payload (published display artifacts reject unknown members,
// so it cannot live inside `presentation` when the model also sends a scene).
// Older payloads and the offline fixtures still carry `presentation.audit`;
// read the top-level block first and fall back to the nested one so both
// shapes resolve to the same evidence.
const json::Value* FindAuditObject(const json::Value& payload)
{
    const json::Value* audit = json::Find(payload, "audit");
    if (audit != nullptr && audit->type == json::Value::Type::Object)
    {
        return audit;
    }
    const json::Value* presentation = json::Find(payload, "presentation");
    if (presentation == nullptr
        || presentation->type != json::Value::Type::Object)
    {
        return nullptr;
    }
    audit = json::Find(*presentation, "audit");
    if (audit == nullptr || audit->type != json::Value::Type::Object)
    {
        return nullptr;
    }
    return audit;
}

bool ReadAuditClaims(const json::Value& payload, AuditClaims& out)
{
    const json::Value* audit = FindAuditObject(payload);
    if (audit == nullptr)
    {
        return false;
    }
    const json::Value* devices = json::Find(*audit, "devices");
    if (devices == nullptr || devices->type != json::Value::Type::Array
        || devices->elements.empty())
    {
        return false;
    }
    for (const json::Value& raw : devices->elements)
    {
        AuditDevice device;
        if (!ParseAuditDevice(raw, device))
        {
            ++out.rejected;
            out.rejectedNames.push_back("未命名设备");
            continue;
        }
        if (IsConfirmedStatus(device.status))
        {
            ++out.confirmed;
        }
        else
        {
            ++out.rejected;
            out.rejectedNames.push_back(device.name);
        }
    }
    return true;
}

std::string JoinNames(const std::vector<std::string>& names)
{
    std::string joined;
    for (const std::string& name : names)
    {
        if (!joined.empty())
        {
            joined += "、";
        }
        joined += name;
    }
    return joined;
}

bool ReadAuditClaimsText(const std::string& payloadJson, AuditClaims& out)
{
    if (payloadJson.empty() || payloadJson == "{}"
        || payloadJson.size() > kMaxHonestyPayloadBytes)
    {
        return false;
    }
    json::ParseLimits limits;
    limits.maxBytes = kMaxHonestyPayloadBytes;
    limits.maxDepth = 24;
    limits.maxArrayElements = 256;
    limits.maxObjectMembers = 64;
    json::Value payload;
    std::string parseError;
    if (!json::Parse(payloadJson, limits, payload, parseError)
        || payload.type != json::Value::Type::Object)
    {
        return false;
    }
    return ReadAuditClaims(payload, out);
}

bool HasLiveWeatherInPayload(const json::Value& payload,
                             std::string& source,
                             std::string& retrievedAt)
{
    const json::Value* audit = FindAuditObject(payload);
    if (audit == nullptr)
    {
        return false;
    }
    const json::Value* live = json::Find(*audit, "live_data");
    if (live == nullptr || live->type != json::Value::Type::Array)
    {
        return false;
    }
    for (const json::Value& raw : live->elements)
    {
        if (raw.type != json::Value::Type::Object)
        {
            continue;
        }
        AuditLive entry;
        if (!ParseAuditLive(raw, entry))
        {
            continue;
        }
        if (entry.kind != "weather")
        {
            continue;
        }
        source = entry.source;
        retrievedAt = entry.retrievedAt;
        return true;
    }
    return false;
}

bool IsHedged(const std::string& reply)
{
    static const std::vector<std::string> kHedges = {
        "无法获取", "无法提供", "不能获取", "不能提供", "没有实时",
        "未获取", "无实时", "非预报", "气候常值", "仅作参考", "仅供参考",
        "常年", "历史平均", "通常", "无法确认", "no live data",
        "not a forecast",
    };
    return ContainsAny(reply, kHedges);
}

bool IsDeviceCommand(const std::string& text)
{
    static const std::vector<std::string> kActions = {
        "打开", "关闭", "开启", "关掉", "调整", "调高", "调低", "调暗",
        "调亮", "调大", "调小", "调到", "开到", "关到", "升温", "降温",
        "设置", "拉上", "拉开", "亮度", "色温", "温度", "音量", "风速",
    };
    static const std::vector<std::string> kDevices = {
        "灯", "空调", "加湿器", "窗帘", "风扇", "电视", "音箱", "插座",
        "开关", "设备", "净化器", "扫地机",
    };
    return ContainsAny(text, kActions) && ContainsAny(text, kDevices);
}

bool ClaimsDeviceSuccess(const std::string& reply)
{
    static const std::vector<std::string> kSuccess = {
        "已打开", "已关闭", "已开启", "已关掉", "已调整", "已设置",
        "已调", "已拉", "已成功", "操作完成", "已完成", "打开了",
        "关闭了", "调好了", "已经打开", "已经关闭", "已经调整",
    };
    return ContainsAny(reply, kSuccess);
}

bool IsWeatherTopic(const std::string& text)
{
    static const std::vector<std::string> kWeatherWords = {
        "天气", "气温", "下雨", "降雨", "预报", "空气质量", "台风",
        "雾霾", "紫外线", "湿度", "weather", "forecast", "rain",
    };
    return ContainsAny(text, kWeatherWords);
}

std::string AppendHonestyNote(const std::string& reply,
                              const std::string& note)
{
    if (!reply.empty() && reply.back() != '\n')
    {
        return reply + "\n（" + note + "）";
    }
    return reply + "（" + note + "）";
}

} // namespace

ReplyHonesty AssessReplyHonesty(const std::string& command,
                                const std::string& reply,
                                const std::string& payloadJson)
{
    ReplyHonesty honesty;
    honesty.weatherTopic = IsWeatherTopic(command);
    honesty.deviceCommand = IsDeviceCommand(command);
    honesty.replyHasHedge = IsHedged(reply);
    honesty.replyClaimsDeviceSuccess = ClaimsDeviceSuccess(reply);
    if (!honesty.weatherTopic && !honesty.deviceCommand)
    {
        return honesty;
    }
    if (payloadJson.empty() || payloadJson == "{}"
        || payloadJson.size() > kMaxHonestyPayloadBytes)
    {
        return honesty;
    }
    json::ParseLimits limits;
    limits.maxBytes = kMaxHonestyPayloadBytes;
    limits.maxDepth = 24;
    limits.maxArrayElements = 256;
    limits.maxObjectMembers = 64;
    json::Value payload;
    std::string parseError;
    if (!json::Parse(payloadJson, limits, payload, parseError)
        || payload.type != json::Value::Type::Object)
    {
        return honesty;
    }
    AuditClaims claims;
    honesty.hasDeviceAudit = ReadAuditClaims(payload, claims);
    honesty.confirmedDevices = claims.confirmed;
    honesty.rejectedDevices = claims.rejected;
    std::string source;
    std::string retrievedAt;
    if (!HasLiveWeatherInPayload(payload, source, retrievedAt))
    {
        return honesty;
    }
    honesty.hasLiveData = true;
    if (!source.empty() && Contains(reply, source))
    {
        honesty.replyNamesSource = true;
    }
    return honesty;
}

void ReadFixedSceneInput(const std::string& command,
                         const std::string& reply,
                         const std::string& payloadJson,
                         klina::hologram::detail::FixedSceneSpec& out)
{
    using SceneSpec = klina::hologram::detail::FixedSceneSpec;
    // The reply no longer infers any fixed scene (weather used to read it);
    // it stays in the signature for callers that still have it on hand.
    (void)reply;
    out = SceneSpec{};
    SceneSpec::Kind kind = SceneSpec::Kind::None;
    // A turn submitted by another front end (the console) reaches the desktop
    // without its command text. The turn's audit is still evidence of what it
    // did: a confirmed device record means the home constellation. Weather is
    // not a fixed scene any more, so a live weather reading alone installs
    // nothing here. The command, when present, decides first.
    const bool adopted = command.empty();
    if (!adopted)
    {
        if (!klina::hologram::detail::MatchesFixedSceneCommand(
                LowerAscii(command), kind))
        {
            return;
        }
        out.kind = kind;
    }
    if (payloadJson.empty() || payloadJson == "{}"
        || payloadJson.size() > kMaxHonestyPayloadBytes)
    {
        return;
    }
    json::ParseLimits limits;
    limits.maxBytes = kMaxHonestyPayloadBytes;
    limits.maxDepth = 24;
    limits.maxArrayElements = 256;
    limits.maxObjectMembers = 64;
    json::Value payload;
    std::string parseError;
    if (!json::Parse(payloadJson, limits, payload, parseError)
        || payload.type != json::Value::Type::Object)
    {
        return;
    }
    const json::Value* audit = FindAuditObject(payload);
    if (adopted)
    {
        // No command text to match: the audit must carry the turn's evidence
        // or the turn gets no fixed scene (never an invented one).
        if (audit == nullptr)
        {
            return;
        }
        const json::Value* devices = json::Find(*audit, "devices");
        if (devices == nullptr || devices->type != json::Value::Type::Array
            || devices->elements.empty())
        {
            // Weather readings used to install the fixed weather diorama.
            // They no longer do: without a device audit the turn gets no
            // fixed scene and the brain's own visual is used.
            return;
        }
        kind = SceneSpec::Kind::HomeDevices;
        out.kind = kind;
    }
    if (audit != nullptr)
    {
        const json::Value* devices = json::Find(*audit, "devices");
        if (devices != nullptr
            && devices->type == json::Value::Type::Array)
        {
            // Eight badges is the constellation's capacity; anything
            // beyond would only crowd the ring.
            for (const json::Value& raw : devices->elements)
            {
                if (out.devices.size() >= 8)
                {
                    break;
                }
                AuditDevice device;
                if (!ParseAuditDevice(raw, device))
                {
                    continue;
                }
                klina::hologram::detail::FixedSceneDevice view;
                view.name = device.name;
                view.status = device.status;
                view.confirmed = IsConfirmedStatus(device.status);
                // Only a confirmed state may light a badge; an
                // unconfirmed device keeps its ember (not-lit) look.
                view.hasState = device.hasState;
                view.on = device.hasState && device.on && view.confirmed;
                view.hasValue = device.hasValue && view.confirmed;
                view.value = device.value;
                view.unit = device.unit;
                std::string ignored;
                ReadText(raw, "kind", 24u, false, view.kind,
                         "audit.device", ignored);
                ReadText(raw, "area", 32u, false, view.area,
                         "audit.device", ignored);
                out.devices.push_back(std::move(view));
            }
        }

        // The hub names the room only when every confirmed device shares
        // one area; a multi-room turn says "家中" instead of implying the
        // wrong room.
        if (kind == SceneSpec::Kind::HomeDevices)
        {
            std::vector<std::string> areas;
            for (const auto& device : out.devices)
            {
                if (!device.confirmed || device.area.empty())
                {
                    continue;
                }
                if (std::find(areas.begin(), areas.end(), device.area)
                    == areas.end())
                {
                    areas.push_back(device.area);
                }
            }
            if (areas.size() == 1)
            {
                out.room = areas.front();
            }
            else if (!areas.empty())
            {
                out.room = "家中";
            }
        }

    }
}

std::string GuardReplyHonesty(const std::string& command,
                              const std::string& reply,
                              const std::string& payloadJson)
{
    const ReplyHonesty honesty =
        AssessReplyHonesty(command, reply, payloadJson);
    std::string guarded = reply;
    // Device turns: a success claim is only allowed for tool-audit confirmed
    // actions. The model text is never rewritten; one limitation note is
    // appended when the claim cannot be backed by the audit.
    if (honesty.deviceCommand && honesty.replyClaimsDeviceSuccess
        && !ContainsAny(guarded, {"未确认成功", "无法确认操作",
                                  "未取得设备执行审计"}))
    {
        if (!honesty.hasDeviceAudit)
        {
            guarded = AppendHonestyNote(
                guarded, "未取得设备执行审计结果，无法确认操作已生效。");
        }
        else if (honesty.rejectedDevices > 0)
        {
            AuditClaims claims;
            ReadAuditClaimsText(payloadJson, claims);
            const std::string names =
                claims.rejectedNames.empty()
                    ? std::string("部分设备")
                    : JoinNames(claims.rejectedNames);
            guarded = AppendHonestyNote(
                guarded, "设备审计未确认成功：" + names
                    + "；请以设备实际状态为准。");
        }
    }
    if (!honesty.weatherTopic)
    {
        return guarded;
    }
    if (!honesty.hasLiveData)
    {
        if (IsHedged(guarded))
        {
            return guarded;
        }
        return AppendHonestyNote(
            guarded, "当前无法获取实时天气数据，以上仅为气候常识，非天气预报。");
    }
    if (!honesty.replyNamesSource)
    {
        std::string source;
        std::string retrievedAt;
        // AssessReplyHonesty already proved the entry exists; re-read only the
        // display fields. Parse failures leave the reply untouched.
        if (payloadJson.size() <= kMaxHonestyPayloadBytes)
        {
            json::ParseLimits limits;
            limits.maxBytes = kMaxHonestyPayloadBytes;
            limits.maxDepth = 24;
            limits.maxArrayElements = 256;
            limits.maxObjectMembers = 64;
            json::Value payload;
            std::string parseError;
            if (json::Parse(payloadJson, limits, payload, parseError)
                && payload.type == json::Value::Type::Object)
            {
                HasLiveWeatherInPayload(payload, source, retrievedAt);
            }
        }
        if (!source.empty())
        {
            guarded = AppendHonestyNote(
                guarded, "数据来源：" + source + "，" + retrievedAt
                    + "；请以实时发布为准。");
        }
    }
    return guarded;
}

} // namespace klina::app
