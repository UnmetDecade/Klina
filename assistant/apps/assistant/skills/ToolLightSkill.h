#pragma once

#include "apps/assistant/skills/Skill.h"

namespace klina::skills
{

// Home skill. It only proposes constrained tool intents; policy, risk and
// execution live in the tool plane. It never sees a controller or gateway.
class ToolLightSkill final : public ISkill
{
public:
    bool CanHandle(const std::string& utterance) const override;
    SkillResult Handle(const std::string& utterance) override;
};

} // namespace klina::skills
