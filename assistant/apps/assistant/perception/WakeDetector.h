#pragma once

#include <memory>
#include <string>
#include <vector>

namespace klina::app
{

// Wake detection is deliberately a narrower interface than command
// recognition. Today it matches ASR partial/final transcripts
// (wake_mode=asr_fallback) because the Speech framework does not expose a
// keyword spotter; a future on-device acoustic model can implement this
// interface without changing the command path or ExtractCommand().
class WakeDetector
{
public:
    virtual ~WakeDetector() = default;

    // True when the normalized transcript contains the wake phrase anywhere.
    virtual bool Contains(const std::string& normalized) const = 0;

    // True when the normalized transcript is exactly the wake phrase and
    // therefore not a command.
    virtual bool IsWakeOnly(const std::string& normalized) const = 0;
};

// Transcript-based detector for the only accepted spelling: 克琳娜, with an
// optional spoken prefix (嘿/嗨/黑/海/你好). Input is already normalized by
// the caller: punctuation and whitespace removed.
class AsrFallbackWakeDetector final : public WakeDetector
{
public:
    bool Contains(const std::string& normalized) const override;
    bool IsWakeOnly(const std::string& normalized) const override;

    // The normalized spellings accepted as the wake phrase.
    static const std::vector<std::string>& Vocabulary();
};

std::unique_ptr<WakeDetector> MakeAsrFallbackWakeDetector();

} // namespace klina::app
