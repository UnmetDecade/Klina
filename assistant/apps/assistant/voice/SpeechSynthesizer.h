#pragma once

#include <string>

namespace klina::voice
{

// Text-to-speech adapter. Implementations must be safe to call from a worker
// thread; the app runs synthesis off the render thread.
class ISpeechSynthesizer
{
public:
    virtual ~ISpeechSynthesizer() = default;

    virtual bool Synthesize(const std::string& text,
                            const std::string& wavPath) = 0;

    // Selects the voice for later synthesis. Backends that have no choice of
    // voice ignore it; the call must be safe while a synthesis is running.
    virtual void SetVoice(const std::string& voice) { (void)voice; }

    // Optional preparation (for example loading a TTS model) so the first
    // spoken reply does not pay the startup cost. Runs off the render thread
    // and must be cheap; backends without warm-up ignore it.
    virtual void WarmUp() {}
};

} // namespace klina::voice
