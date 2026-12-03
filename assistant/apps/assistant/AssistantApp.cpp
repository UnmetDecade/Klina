#include "apps/assistant/AssistantApp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

#include "klina/common/Log.h"

namespace klina::app
{

namespace
{

constexpr float kListenTimeout = 8.0f;
constexpr float kMinThinkTime = 0.90f;
constexpr float kVisualSmoothing = 5.0f;
constexpr float kLevelSmoothing = 14.0f;

float Approach(float value, float target, float rate, float dt)
{
    const float k = 1.0f - std::exp(-rate * dt);
    return value + (target - value) * k;
}

} // namespace

AssistantApp::AssistantApp(
    std::unique_ptr<voice::ISpeechSynthesizer> synthesizer,
    std::unique_ptr<voice::IAudioPlayer> player,
    skills::SkillRouter router)
    : m_Synthesizer(std::move(synthesizer))
    , m_Player(std::move(player))
    , m_TurnService(std::move(router))
{
}

AssistantApp::~AssistantApp()
{
    if (m_Player)
    {
        m_Player->Stop();
    }
    // The worker may still be running; let it finish so its future does not
    // block during member destruction.
    if (m_Synthesis.valid())
    {
        m_Synthesis.wait();
    }
}

void AssistantApp::SetState(AssistantState state)
{
    if (m_State == state)
    {
        return;
    }
    m_State = state;
    m_StateTime = 0.0f;
    LOG_INFO("Assistant: " << StateName(state));
}

void AssistantApp::Wake()
{
    if (m_State == AssistantState::Thinking
        || m_State == AssistantState::Speaking)
    {
        return;
    }
    if (m_State == AssistantState::Listening)
    {
        m_StateTime = 0.0f;
        return;
    }

    SetState(AssistantState::Listening);
    LOG_INFO("Wake word: 嘿，克琳娜");
}

void AssistantApp::Submit(const std::string& utterance)
{
    if (m_State == AssistantState::Idle)
    {
        Wake();
    }
    if (m_State != AssistantState::Listening)
    {
        return;
    }

    LOG_INFO("Command: " << utterance);
    BeginThinking(utterance);
}

void AssistantApp::BeginThinking(const std::string& utterance)
{
    if (m_Player)
    {
        m_Player->Stop();
    }
    m_PlayingAudio = false;
    m_RawLevel = 0.0f;

    const skills::SkillResult result = m_TurnService.RunTurn(utterance);
    m_Speech = result.speech.empty() ? "抱歉，我没有听懂。" : result.speech;
    m_WavPath = "/tmp/klina_reply.wav";
    m_AudioReady = false;

    SetState(AssistantState::Thinking);

    m_Synthesis = std::async(
        std::launch::async,
        [synthesizer = m_Synthesizer.get(),
         speech = m_Speech,
         path = m_WavPath]
        {
            return synthesizer->Synthesize(speech, path);
        });
    m_SynthesisPending = true;
    LOG_INFO("Skill: " << result.intent << " -> " << m_Speech);
}

void AssistantApp::BeginSpeaking()
{
    SetState(AssistantState::Speaking);

    m_PlayingAudio = m_AudioReady && m_Player
                  && m_Player->Play(m_WavPath);
    if (!m_PlayingAudio)
    {
        LOG_WARN("Assistant: TTS audio unavailable, using timed speech");
    }

    // Used when no audio device is available (or synthesis failed): keep the
    // visual reply up roughly as long as the sentence would take to say.
    m_FallbackDuration = std::clamp(
        1.5f + 0.22f * static_cast<float>(m_Speech.size()), 2.5f, 10.0f);
}

void AssistantApp::ReturnToIdle()
{
    if (m_Player)
    {
        m_Player->Stop();
    }
    m_PlayingAudio = false;
    m_RawLevel = 0.0f;
    SetState(AssistantState::Idle);
}

void AssistantApp::Cancel()
{
    ReturnToIdle();
    m_AudioReady = false;
}

void AssistantApp::Update(float dt)
{
    m_StateTime += dt;

    // Poll the TTS worker even if the state was cancelled, so the future is
    // always consumed.
    if (m_SynthesisPending && m_Synthesis.valid()
        && m_Synthesis.wait_for(std::chrono::seconds(0))
               == std::future_status::ready)
    {
        m_AudioReady = m_Synthesis.get();
        m_SynthesisPending = false;
        LOG_INFO("Assistant: TTS " << (m_AudioReady ? "ready" : "failed"));
    }

    switch (m_State)
    {
    case AssistantState::Idle:
        break;

    case AssistantState::Listening:
        if (m_StateTime > kListenTimeout)
        {
            ReturnToIdle();
        }
        break;

    case AssistantState::Thinking:
        if (!m_SynthesisPending && m_StateTime >= kMinThinkTime)
        {
            BeginSpeaking();
        }
        break;

    case AssistantState::Speaking:
        if (m_PlayingAudio)
        {
            m_RawLevel = m_Player->Level();
            if (!m_Player->IsPlaying() && m_StateTime > 0.25f)
            {
                ReturnToIdle();
            }
        }
        else
        {
            // Synthetic envelope keeps the orb alive when audio is missing.
            const float syllable =
                0.5f + 0.5f * std::sin(m_StateTime * 8.5f)
                     * (0.65f + 0.35f * std::sin(m_StateTime * 2.3f));
            m_RawLevel = std::clamp(0.20f + 0.55f * syllable, 0.0f, 1.0f);
            if (m_StateTime >= m_FallbackDuration)
            {
                ReturnToIdle();
            }
        }
        break;
    }

    // Presentation weights. One shared rate keeps every transition silky.
    const float targetIdle =
        m_State == AssistantState::Idle ? 1.0f : 0.0f;
    const float targetListen =
        m_State == AssistantState::Listening ? 1.0f : 0.0f;
    const float targetThink =
        m_State == AssistantState::Thinking ? 1.0f : 0.0f;
    const float targetSpeak =
        m_State == AssistantState::Speaking ? 1.0f : 0.0f;

    m_Visual.idleMix = Approach(m_Visual.idleMix, targetIdle,
                                kVisualSmoothing, dt);
    m_Visual.listenMix = Approach(m_Visual.listenMix, targetListen,
                                  kVisualSmoothing, dt);
    m_Visual.thinkMix = Approach(m_Visual.thinkMix, targetThink,
                                 kVisualSmoothing, dt);
    m_Visual.speakMix = Approach(m_Visual.speakMix, targetSpeak,
                                 kVisualSmoothing, dt);

    const float targetLevel =
        m_State == AssistantState::Speaking ? m_RawLevel : 0.0f;
    m_Visual.audioLevel = Approach(m_Visual.audioLevel, targetLevel,
                                   kLevelSmoothing, dt);
}

} // namespace klina::app
