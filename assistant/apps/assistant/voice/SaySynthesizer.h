#pragma once

#include <mutex>
#include <string>

#include "apps/assistant/voice/SpeechSynthesizer.h"

namespace klina::voice
{

// macOS system voice (default: Tingting, zh_CN female). It renders to AIFF with
// `say` and converts to the 24 kHz mono PCM16 WAV the player expects. Fully
// offline, no Python environment or model download.
class SaySynthesizer final : public ISpeechSynthesizer
{
public:
    struct Config
    {
        std::string sayPath = "/usr/bin/say";
        std::string convertPath = "/usr/bin/afconvert";
        std::string voice = "Tingting";
    };

    explicit SaySynthesizer(Config config = DefaultConfig());

    static Config DefaultConfig();

    bool Synthesize(const std::string& text,
                    const std::string& wavPath) override;

    // `say` takes a macOS voice name ("Tingting"), not a Kokoro id. Kokoro
    // ids (zf_*/zm_*) are ignored so choosing one in the console never breaks
    // the fallback backend.
    void SetVoice(const std::string& voice) override;

private:
    Config m_Config;
    std::mutex m_Mutex;
};

} // namespace klina::voice
