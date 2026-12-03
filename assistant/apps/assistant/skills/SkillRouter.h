#pragma once

#include <memory>
#include <string>
#include <vector>

#include "apps/assistant/skills/Skill.h"

namespace klina::skills
{

// First match wins. The router is the only place that knows which skills are
// installed, so adding one does not touch the assistant state machine.
class SkillRouter
{
public:
    explicit SkillRouter(std::vector<std::unique_ptr<ISkill>> skills);

    SkillRouter(SkillRouter&&) noexcept = default;
    SkillRouter& operator=(SkillRouter&&) noexcept = default;
    SkillRouter(const SkillRouter&) = delete;
    SkillRouter& operator=(const SkillRouter&) = delete;

    SkillResult Route(const std::string& utterance);

private:
    std::vector<std::unique_ptr<ISkill>> m_Skills;
};

} // namespace klina::skills
