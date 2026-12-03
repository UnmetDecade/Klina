#pragma once

#include <memory>

#include "apps/assistant/control/HomeController.h"
#include "apps/assistant/skills/Skill.h"

namespace klina::skills
{

// Demo home-control skill. It only knows the device API, so it keeps working
// when the loopback transport is replaced by a real protocol adapter.
class LightSkill final : public ISkill
{
public:
    explicit LightSkill(std::shared_ptr<control::IHomeController> controller);

    bool CanHandle(const std::string& utterance) const override;
    SkillResult Handle(const std::string& utterance) override;

private:
    std::shared_ptr<control::IHomeController> m_Controller;
};

} // namespace klina::skills
