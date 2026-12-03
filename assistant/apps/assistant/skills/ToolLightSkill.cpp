#include "apps/assistant/skills/ToolLightSkill.h"

namespace klina::skills
{

namespace
{

bool Contains(const std::string& text, const char* token)
{
    return text.find(token) != std::string::npos;
}

} // namespace

bool ToolLightSkill::CanHandle(const std::string& utterance) const
{
    return Contains(utterance, "灯") || Contains(utterance, "light");
}

SkillResult ToolLightSkill::Handle(const std::string& utterance)
{
    const bool bedroom = Contains(utterance, "卧室")
                      || Contains(utterance, "台灯");
    const std::string device_id =
        bedroom ? "sim.bedroom_lamp" : "sim.living_room_light";

    // The proposal contains no risk, no principal and no retry flag. Those
    // are supplied by the executor and journal, never by the skill.
    if (Contains(utterance, "调暗") || Contains(utterance, "暗一点"))
    {
        return {"light.dim", "",
                {{"home.set_brightness",
                  {{"device_id", device_id}, {"brightness", "30"}}}}};
    }

    if (Contains(utterance, "调亮") || Contains(utterance, "亮一点"))
    {
        return {"light.brighten", "",
                {{"home.set_brightness",
                  {{"device_id", device_id}, {"brightness", "90"}}}}};
    }

    const bool turn_off = Contains(utterance, "关")
                       || Contains(utterance, "off");
    return {turn_off ? "light.off" : "light.on", "",
            {{turn_off ? "home.turn_off" : "home.turn_on",
              {{"device_id", device_id}}}}};
}

} // namespace klina::skills
