#include "apps/assistant/perception/WakeDetector.h"

namespace klina::app
{

const std::vector<std::string>& AsrFallbackWakeDetector::Vocabulary()
{
    // Normalized forms: the caller has already stripped punctuation, so
    // "嘿，克琳娜" arrives as "嘿克琳娜".
    static const std::vector<std::string> vocabulary = {
        "嘿克琳娜", "嗨克琳娜", "黑克琳娜", "海克琳娜",
        "你好克琳娜", "克琳娜",
    };
    return vocabulary;
}

bool AsrFallbackWakeDetector::Contains(const std::string& normalized) const
{
    for (const std::string& variant : Vocabulary())
    {
        if (normalized.find(variant) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

bool AsrFallbackWakeDetector::IsWakeOnly(const std::string& normalized) const
{
    for (const std::string& variant : Vocabulary())
    {
        if (normalized == variant)
        {
            return true;
        }
    }
    return false;
}

std::unique_ptr<WakeDetector> MakeAsrFallbackWakeDetector()
{
    return std::make_unique<AsrFallbackWakeDetector>();
}

} // namespace klina::app
