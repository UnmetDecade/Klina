#pragma once

#include <glm/glm.hpp>

namespace klina::hologram
{

// There is one hologram look. The palette is a plain set of sRGB byte colors
// the geometry reads through OrbPalette(); it is not a theme, has no name and
// cannot be switched at runtime.
struct Palette
{
    glm::vec3 star{120.0f, 190.0f, 255.0f};
    glm::vec3 ray{70.0f, 150.0f, 255.0f};
    glm::vec3 ambientDeep{34.0f, 94.0f, 214.0f};
    glm::vec3 ambientInner{94.0f, 178.0f, 255.0f};
    glm::vec3 arc{96.0f, 190.0f, 255.0f};
    glm::vec3 arcShadow{60.0f, 150.0f, 255.0f};
    glm::vec3 gridLat{110.0f, 196.0f, 255.0f};
    glm::vec3 gridLon{132.0f, 208.0f, 255.0f};
    glm::vec3 circuit{86.0f, 182.0f, 255.0f};
    glm::vec3 circuitShadow{58.0f, 148.0f, 255.0f};
    glm::vec3 packet{255.0f, 190.0f, 96.0f};
    glm::vec3 packetTrail{255.0f, 178.0f, 72.0f};
    glm::vec3 fragment{104.0f, 188.0f, 255.0f};
    glm::vec3 particleWarm{255.0f, 174.0f, 74.0f};
    glm::vec3 particleCool{88.0f, 178.0f, 255.0f};
    glm::vec3 sparkleGlow{255.0f, 176.0f, 80.0f};
    glm::vec3 sparkleCore{220.0f, 242.0f, 255.0f};
    glm::vec3 arcElectric{160.0f, 220.0f, 255.0f};
    glm::vec3 arcElectricCore{214.0f, 240.0f, 255.0f};
    glm::vec3 shockwave{136.0f, 212.0f, 255.0f};
    glm::vec3 shockwaveHalo{96.0f, 178.0f, 255.0f};

    // Thinking synapse. The fiber runs from synapseNear at the soma to
    // synapseFar along the branch; warmSpan limits how far the near color
    // reaches.
    glm::vec3 synapseNear{255.0f, 170.0f, 88.0f};
    glm::vec3 synapseFar{100.0f, 184.0f, 255.0f};
    float synapseWarmSpan = 0.38f;
    float synapseWarmStrength = 0.90f;
    glm::vec3 synapseBulb{140.0f, 205.0f, 255.0f};
    glm::vec3 synapseBulbGlow{104.0f, 184.0f, 255.0f};

    // Idle kernel halo (toggle: 核心光晕): a deep blue envelope with a light
    // blue inner glow. The amber accents orbiting around it stay amber.
    glm::vec3 kernelOuter{28.0f, 92.0f, 225.0f};
    glm::vec3 kernelInner{96.0f, 176.0f, 255.0f};

    // Answering orb: the crest color sweeps from orbCrestLow to orbCrestHigh
    // as a waveform lobe rises.
    glm::vec3 orbCrestLow{104.0f, 186.0f, 255.0f};
    glm::vec3 orbCrestHigh{255.0f, 176.0f, 88.0f};
    glm::vec3 orbGuide{130.0f, 190.0f, 255.0f};

    // Idle / listening beacon in the bottom-right corner.
    glm::vec3 beaconCool{130.0f, 196.0f, 255.0f};
    glm::vec3 beaconWarm{255.0f, 192.0f, 104.0f};

    // Presentation signals: device/task activity and errors. They are
    // additive accents and stay invisible while their mix is zero.
    glm::vec3 signalActivity{255.0f, 190.0f, 104.0f};
    glm::vec3 signalError{255.0f, 104.0f, 86.0f};
};

// The background pass applies the cold blue haze and the output pass the
// split-tone grade, so light reads as light rather than as lighter blue.
inline constexpr const char* kBackgroundShader = "jarvis_dual_background.frag";
inline constexpr const char* kOutputShader = "jarvis_dual_output.frag";

// The one palette instance. Renderers take a reference instead of branching on
// a theme; there is nothing to select or reload.
const Palette& OrbPalette();

// Ink-on-paper palette for the light desktop shell. Every slot keeps its
// meaning: cool structure becomes a deep glacier teal, the warm accents stay
// amber but dark enough to read on paper, and the wide ambient washes turn
// into pale tints instead of light sources. Selected by the renderer only;
// the dark palette above remains the default.
} // namespace klina::hologram
