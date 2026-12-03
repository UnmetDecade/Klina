#pragma once

#include <mutex>
#include <string>

#include <sys/types.h>

#include "apps/assistant/voice/SpeechSynthesizer.h"

namespace klina::voice
{

// Runs the local Kokoro environment (Python 3.12 venv) as a child process and
// writes a 24 kHz mono WAV. A long-lived worker (tts/server.py) keeps the
// pipeline loaded so a reply starts speaking immediately; when the worker is
// unavailable the synthesizer falls back to a one-shot tts/say.py process.
// Both paths use posix_spawn, so the spoken text never passes through a shell.
class KokoroSynthesizer final : public ISpeechSynthesizer
{
public:
    struct Config
    {
        std::string pythonPath;
        std::string scriptPath;
        std::string voiceId = "zf_001";
    };

    explicit KokoroSynthesizer(Config config);
    ~KokoroSynthesizer() override;

    KokoroSynthesizer(const KokoroSynthesizer&) = delete;
    KokoroSynthesizer& operator=(const KokoroSynthesizer&) = delete;

    // Defaults resolve to the in-tree tts/ directory (KLINA_TTS_DIR) and can be
    // overridden with KLINA_TTS_PYTHON / KLINA_TTS_SCRIPT / KLINA_TTS_VOICE.
    // KLINA_TTS_SERVER overrides the worker script path.
    static Config DefaultConfig();

    bool Synthesize(const std::string& text,
                    const std::string& wavPath) override;

    // The worker takes the voice per request, so a change needs no restart.
    // The mutex makes this safe against a synthesis already in flight.
    void SetVoice(const std::string& voice) override;

    // Starts the worker at application start-up. server.py loads the model
    // before accepting requests, so the first reply speaks without the
    // several-second model load in front of it.
    void WarmUp() override;

private:
    bool EnsureServer();
    void StopServer();
    bool SynthesizeOnServer(const std::string& text,
                            const std::string& wavPath);
    bool SynthesizeOneShot(const std::string& text,
                           const std::string& wavPath);
    // Reads the voice under its own lock, so the render thread never waits
    // behind a synthesis in flight.
    std::string CurrentVoice();

    Config m_Config;
    std::mutex m_Mutex;
    std::mutex m_VoiceMutex;
    pid_t m_ServerPid = -1;
    int m_ServerIn = -1;
    int m_ServerOut = -1;
};

} // namespace klina::voice
