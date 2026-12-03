#pragma once

namespace klina::app
{

enum class AssistantState
{
    Idle,      // receiving: faint beacon in the bottom-right corner
    Listening, // wake word heard, waiting for a command
    Thinking,  // skill/TTS running: synapse fires
    Speaking,  // reply audio playing: orb follows the voice
};

const char* StateName(AssistantState state);

// Presentation weights handed to the renderer. They are smoothed by the app,
// so a state change never switches the HUD in one frame.
struct AssistantVisual
{
    float idleMix = 1.0f;
    float listenMix = 0.0f;
    float thinkMix = 0.0f;
    float speakMix = 0.0f;
    float audioLevel = 0.0f;
};

} // namespace klina::app
