#pragma once

#include "apps/assistant/skills/Skill.h"

namespace klina::skills
{

// Offline weather demo. A real implementation would replace this with a
// network-backed provider behind the same interface.
class WeatherSkill final : public ISkill
{
public:
    bool CanHandle(const std::string& utterance) const override;
    SkillResult Handle(const std::string& utterance) override;
};

} // namespace klina::skills
