#pragma once

#include <cstdint>
#include <string>

#include "klina/domain/Principal.h"
#include "klina/domain/ToolCall.h"
#include "klina/domain/ToolDefinition.h"

namespace klina::tools
{

// Demo is used by the simulator/in-process desktop composition. Home is the
// authorized real-home composition: it allows L1/L2 (bounded actuation) and
// still denies L3. Strict denies L2 and L3. L3 approval is not implemented;
// no profile opens it.
enum class PolicyProfile
{
    Demo = 0,
    Home,
    Strict,
};

const char* PolicyProfileName(PolicyProfile profile);

struct PolicyDecision
{
    bool allowed = false;
    std::string reason;
};

// Deterministic policy over tool risk. Risk comes from ToolDefinition, never
// from model output. There is intentionally no runtime "allow all" switch.
class PolicyEngine
{
public:
    explicit PolicyEngine(PolicyProfile profile = PolicyProfile::Demo);

    PolicyProfile Profile() const { return m_Profile; }

    // Policy revisions bump this value. A retry that claims an older version
    // is rejected as stale rather than being re-evaluated silently.
    domain::RetryPolicyVersion Version() const { return 1; }

    PolicyDecision Decide(const domain::Principal& principal,
                          const domain::ToolDefinition& definition,
                          const domain::ToolCall& call) const;

private:
    PolicyProfile m_Profile;
};

} // namespace klina::tools
