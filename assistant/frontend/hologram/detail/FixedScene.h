#pragma once

// The fixed scene.
//
// A home-device command always renders the same subject instead of a
// brain-authored scene: an audited device constellation. It is the pre-KHSE
// 2D stage (badge constellation) restored as its own drawing module, because
// its look is authored geometry, not a document a model can reproduce.
//
// Weather is not a fixed scene: the brain authors that visual like any other
// answer and nothing here draws or routes it.
//
// The module draws into a FrameGeometry; the caller supplies only facts. No
// text from the reply is rendered, and a value the audit did not report is
// never shown: `hasValue` / `hasTemperature` gate every number.

#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "frontend/hologram/Palette.h"

namespace klina::hologram::detail
{

struct FrameGeometry;
struct Frame3D;
class TextAtlas;

// One audited device. `kind` selects the glyph, `hasState`/`on` the lit state,
// and `hasValue`/`value`/`unit` the one number the audit carried (a brightness
// percentage, a set temperature). A device without a value is labelled with
// its name alone.
struct FixedSceneDevice
{
    std::string name;
    std::string kind;
    std::string area;
    std::string status;
    bool hasState = false;
    bool on = false;
    bool confirmed = false;
    bool hasValue = false;
    double value = 0.0;
    std::string unit;
};

// Everything one fixed-scene frame needs. The caller owns the struct and
// updates `mix`, `sceneTime`, `time` and `dock` per frame.
struct FixedSceneSpec
{
    enum class Kind
    {
        None,
        HomeDevices,
    };

    Kind kind = Kind::None;
    float mix = 0.0f;       // 0..1 presence
    float sceneTime = 0.0f; // seconds since this scene reached the stage
    float time = 0.0f;      // ambient clock (drift)
    float dock = 0.0f;      // orb dock progress, 0..1
    std::vector<FixedSceneDevice> devices;
    std::string room; // optional area name shown at the hub
};

// True when the command names a home-device action. Weather questions do not
// match: they are ordinary answers whose visual the brain authors. A device
// action that names humidity still matches, because the action+device match
// runs before any weather vocabulary.
bool MatchesFixedSceneCommand(const std::string& commandLower,
                              FixedSceneSpec::Kind& out);

// Draws the scene into `out` (2D) and `scene3d` (badges and their depth).
// `scene3d` may be null for headless callers; the home scene then falls back
// to the flat constellation. Labels are placed without leaders: a label that
// would overlap another label or a badge is hidden this frame and reappears
// once the overlap clears.
void PushFixedScene(FrameGeometry& out,
                    Frame3D* scene3d,
                    const FixedSceneSpec& spec,
                    const Palette& palette,
                    const TextAtlas& atlas,
                    int width,
                    int height,
                    float dpr);

} // namespace klina::hologram::detail
