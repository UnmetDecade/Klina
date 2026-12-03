#include "apps/assistant/skills/LightSkill.h"

namespace klina::skills
{

namespace
{

bool Contains(const std::string& text, const char* token)
{
    return text.find(token) != std::string::npos;
}

} // namespace

LightSkill::LightSkill(std::shared_ptr<control::IHomeController> controller)
    : m_Controller(std::move(controller))
{
}

bool LightSkill::CanHandle(const std::string& utterance) const
{
    return Contains(utterance, "灯") || Contains(utterance, "light");
}

SkillResult LightSkill::Handle(const std::string& utterance)
{
    const bool bedroom = Contains(utterance, "卧室")
                      || Contains(utterance, "台灯");
    const std::string deviceId =
        bedroom ? "bedroom_lamp" : "living_room_light";
    const std::string deviceName = bedroom ? "卧室台灯" : "客厅灯";

    if (Contains(utterance, "调暗") || Contains(utterance, "暗一点"))
    {
        const bool ok = m_Controller->SetBrightness(deviceId, 30);
        return {"light.dim",
                ok ? deviceName + "已经调暗了。"
                   : "抱歉，灯光设备没有响应。", {}};
    }

    if (Contains(utterance, "调亮") || Contains(utterance, "亮一点"))
    {
        const bool ok = m_Controller->SetBrightness(deviceId, 90);
        return {"light.brighten",
                ok ? deviceName + "已经调亮了。"
                   : "抱歉，灯光设备没有响应。", {}};
    }

    const bool turnOff = Contains(utterance, "关")
                      || Contains(utterance, "off");
    const bool ok = m_Controller->SetPower(deviceId, !turnOff);
    return {turnOff ? "light.off" : "light.on",
            ok ? (turnOff ? deviceName + "已关闭。"
                          : deviceName + "已打开。")
               : "抱歉，灯光设备没有响应。", {}};
}

} // namespace klina::skills
