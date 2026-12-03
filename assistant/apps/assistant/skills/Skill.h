#pragma once

#include <map>
#include <string>
#include <vector>

namespace klina::skills
{

// A skill proposes tool calls; it never executes them. TurnService validates
// the proposal and sends it through IToolInvoker, which is the only write path.
struct ToolIntent
{
    std::string tool_id;
    std::map<std::string, std::string> arguments;
};

struct SkillResult
{
    std::string intent;
    std::string speech;
    std::vector<ToolIntent> tool_calls;
};

// A skill turns an utterance into a spoken reply. Skills must not touch
// rendering or audio; the assistant owns presentation.
class ISkill
{
public:
    virtual ~ISkill() = default;

    virtual bool CanHandle(const std::string& utterance) const = 0;
    virtual SkillResult Handle(const std::string& utterance) = 0;
};

} // namespace klina::skills
