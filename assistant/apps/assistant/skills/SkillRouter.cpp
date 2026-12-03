#include "apps/assistant/skills/SkillRouter.h"

namespace klina::skills
{

SkillRouter::SkillRouter(std::vector<std::unique_ptr<ISkill>> skills)
    : m_Skills(std::move(skills))
{
}

SkillResult SkillRouter::Route(const std::string& utterance)
{
    for (const std::unique_ptr<ISkill>& skill : m_Skills)
    {
        if (skill->CanHandle(utterance))
        {
            return skill->Handle(utterance);
        }
    }
    return {"unknown", "我听见了，不过这个指令我还没有学会。", {}};
}

} // namespace klina::skills
