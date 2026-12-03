#include "doctest.h"

#include <string>

#include "klina/common/Uuid.h"
#include "klina/domain/ToolCall.h"
#include "klina/domain/ToolDefinition.h"
#include "klina/tools/PolicyEngine.h"

using klina::common::Uuid;
using klina::domain::Principal;
using klina::domain::PrincipalId;
using klina::domain::RiskLevel;
using klina::domain::ToolCall;
using klina::domain::ToolDefinition;
using klina::tools::PolicyEngine;
using klina::tools::PolicyProfile;

namespace
{

Principal MakePrincipal()
{
    Principal principal;
    principal.id = PrincipalId(Uuid::Generate());
    principal.display_name = "test";
    return principal;
}

ToolDefinition MakeDefinition(RiskLevel risk)
{
    ToolDefinition definition;
    definition.tool_id = "test_tool";
    definition.risk = risk;
    return definition;
}

ToolCall MakeCall()
{
    ToolCall call;
    call.tool_id = "test_tool";
    return call;
}

} // namespace

TEST_CASE("Policy denies unauthenticated principals")
{
    PolicyEngine policy(PolicyProfile::Demo);
    Principal principal;
    const auto decision =
        policy.Decide(principal, MakeDefinition(RiskLevel::L0), MakeCall());
    CHECK_FALSE(decision.allowed);
}

TEST_CASE("Policy denies calls that do not match the definition")
{
    PolicyEngine policy(PolicyProfile::Demo);
    ToolCall call = MakeCall();
    call.tool_id = "other_tool";
    const auto decision =
        policy.Decide(MakePrincipal(), MakeDefinition(RiskLevel::L0), call);
    CHECK_FALSE(decision.allowed);
}

TEST_CASE("Policy denies an empty device id")
{
    PolicyEngine policy(PolicyProfile::Demo);
    ToolCall call = MakeCall();
    call.arguments["device_id"] = "";
    const auto decision =
        policy.Decide(MakePrincipal(), MakeDefinition(RiskLevel::L1), call);
    CHECK_FALSE(decision.allowed);
}

TEST_CASE("Policy profiles keep the documented risk boundaries")
{
    const Principal principal = MakePrincipal();
    const ToolCall call = MakeCall();

    PolicyEngine demo(PolicyProfile::Demo);
    CHECK(demo.Decide(principal, MakeDefinition(RiskLevel::L0), call).allowed);
    CHECK(demo.Decide(principal, MakeDefinition(RiskLevel::L1), call).allowed);
    CHECK(demo.Decide(principal, MakeDefinition(RiskLevel::L2), call).allowed);
    CHECK_FALSE(
        demo.Decide(principal, MakeDefinition(RiskLevel::L3), call).allowed);

    PolicyEngine home(PolicyProfile::Home);
    CHECK(home.Decide(principal, MakeDefinition(RiskLevel::L2), call).allowed);
    CHECK_FALSE(
        home.Decide(principal, MakeDefinition(RiskLevel::L3), call).allowed);

    PolicyEngine strict(PolicyProfile::Strict);
    CHECK(strict.Decide(principal, MakeDefinition(RiskLevel::L1), call).allowed);
    CHECK_FALSE(
        strict.Decide(principal, MakeDefinition(RiskLevel::L2), call).allowed);
    CHECK_FALSE(
        strict.Decide(principal, MakeDefinition(RiskLevel::L3), call).allowed);
}
