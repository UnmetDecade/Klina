#pragma once

#include <future>
#include <memory>
#include <string>

#include "apps/assistant/AssistantState.h"
#include "apps/assistant/TurnService.h"
#include "apps/assistant/skills/SkillRouter.h"
#include "apps/assistant/voice/AudioPlayer.h"
#include "apps/assistant/voice/SpeechSynthesizer.h"

namespace klina::app
{

// The assistant state machine. It is deliberately UI-free: the window layer
// feeds it time and input, and reads back a visual snapshot for the renderer.
//
//   Idle --wake--> Listening --command--> Thinking --reply ready--> Speaking
//     ^                                                              |
//     +------------------------ reply finished ----------------------+
class AssistantApp
{
public:
    AssistantApp(std::unique_ptr<voice::ISpeechSynthesizer> synthesizer,
                 std::unique_ptr<voice::IAudioPlayer> player,
                 skills::SkillRouter router);
    ~AssistantApp();

    AssistantApp(const AssistantApp&) = delete;
    AssistantApp& operator=(const AssistantApp&) = delete;

    // Wake word "嘿，克琳娜". Ignored while thinking or speaking.
    void Wake();

    // A command heard after the wake word. Starts the skill + TTS pipeline.
    void Submit(const std::string& utterance);

    // Drops any work and returns to idle.
    void Cancel();

    // Advances timers, polls the TTS worker and drives the state transitions.
    void Update(float dt);

    AssistantState State() const { return m_State; }
    const AssistantVisual& Visual() const { return m_Visual; }
    const std::string& LastSpeech() const { return m_Speech; }

private:
    void SetState(AssistantState state);
    void BeginThinking(const std::string& utterance);
    void BeginSpeaking();
    void ReturnToIdle();

    AssistantState m_State = AssistantState::Idle;
    AssistantVisual m_Visual;
    float m_StateTime = 0.0f;

    std::unique_ptr<voice::ISpeechSynthesizer> m_Synthesizer;
    std::unique_ptr<voice::IAudioPlayer> m_Player;
    TurnService m_TurnService;

    std::future<bool> m_Synthesis;
    bool m_SynthesisPending = false;
    bool m_AudioReady = false;
    bool m_PlayingAudio = false;
    std::string m_Speech;
    std::string m_WavPath;
    float m_FallbackDuration = 3.0f;
    float m_RawLevel = 0.0f;
};

} // namespace klina::app
