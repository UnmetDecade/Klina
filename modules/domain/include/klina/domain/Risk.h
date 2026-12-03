#pragma once

namespace klina::domain
{

// Risk is a property of the tool definition, never of the model's utterance.
// L0 reads, L1 low-impact actuation, L2 bounded actuation, L3 security-critical.
enum class RiskLevel
{
    L0 = 0,
    L1,
    L2,
    L3,
};

inline const char* RiskLevelName(RiskLevel risk)
{
    switch (risk)
    {
    case RiskLevel::L0:
        return "L0";
    case RiskLevel::L1:
        return "L1";
    case RiskLevel::L2:
        return "L2";
    case RiskLevel::L3:
        return "L3";
    }
    return "unknown";
}

inline bool IsWriteRisk(RiskLevel risk)
{
    return risk != RiskLevel::L0;
}

} // namespace klina::domain
