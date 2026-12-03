#include "apps/assistant/skills/WeatherSkill.h"

namespace klina::skills
{

bool WeatherSkill::CanHandle(const std::string& utterance) const
{
    return utterance.find("天气") != std::string::npos
        || utterance.find("weather") != std::string::npos;
}

SkillResult WeatherSkill::Handle(const std::string&)
{
    return {"weather",
            "今天北京多云转晴，气温十二到二十一度，微风，适合出门。", {}};
}

} // namespace klina::skills
