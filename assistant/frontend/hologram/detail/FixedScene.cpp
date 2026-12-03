// Fixed-scene dispatch and command matching.
//
// One command always presents the same subject: a home-device action. Its
// facts come from the caller (the turn's tool audit and the reply). Weather
// is not a fixed scene: the brain authors that visual like any other answer.

#include "frontend/hologram/detail/FixedScene.h"

#include <cctype>
#include <initializer_list>
#include <string>

#include "frontend/hologram/detail/FixedSceneLabels.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/hologram/detail/Scene3D.h"
#include "frontend/hologram/detail/TextAtlas.h"

namespace klina::hologram::detail
{

// Implemented by FixedSceneHome.cpp.
void PushDeviceConstellationScene(FrameGeometry& out,
                                  const FixedSceneSpec& spec,
                                  float mix,
                                  float time,
                                  float sceneTime,
                                  int width,
                                  int height,
                                  float dpr,
                                  const Palette& palette,
                                  const glm::vec3& accent,
                                  const TextAtlas& atlas);

namespace
{

bool Contains(const std::string& text, const char* needle)
{
    return text.find(needle) != std::string::npos;
}

bool ContainsAny(const std::string& text,
                 std::initializer_list<const char*> needles)
{
    for (const char* needle : needles)
    {
        if (Contains(text, needle))
        {
            return true;
        }
    }
    return false;
}

} // namespace

bool MatchesFixedSceneCommand(const std::string& commandLower,
                              FixedSceneSpec::Kind& out)
{
    // Same vocabulary the reply honesty gate uses: an action verb plus a
    // device noun.
    const bool action = ContainsAny(
        commandLower,
        {"打开", "关闭", "开启", "关掉", "调整", "调高", "调低", "调暗",
         "调亮", "调大", "调小", "调到", "开到", "关到", "升温", "降温",
         "设置", "拉上", "拉开", "亮度", "色温", "音量", "风速",
         "turn on", "turn off", "switch", "set ", "dim"});
    const bool device = ContainsAny(
        commandLower,
        {"灯", "空调", "加湿器", "窗帘", "风扇", "电视", "音箱", "插座",
         "开关", "设备", "净化器", "扫地机", "热水器", "light", "lamp",
         "ac", "air conditioner", "curtain", "fan", "tv", "speaker",
         "socket", "purifier", "vacuum"});
    if (action && device)
    {
        out = FixedSceneSpec::Kind::HomeDevices;
        return true;
    }
    // Weather is deliberately not routed here: it is an ordinary answer whose
    // visual the brain authors. A device action that happens to name humidity
    // still wins because the action+device match runs first.
    return false;
}

void PushFixedScene(FrameGeometry& out,
                    Frame3D* scene3d,
                    const FixedSceneSpec& spec,
                    const Palette& palette,
                    const TextAtlas& atlas,
                    int width,
                    int height,
                    float dpr)
{
    if (spec.kind == FixedSceneSpec::Kind::None || spec.mix <= 0.001f)
    {
        return;
    }
    // The constellation writes badges into the true-3D sink when there is one;
    // without it (headless geometry) it draws the flat fallback.
    out.scene3d = scene3d;

    // The same cool accent every schematic layer used: the product's blue
    // bias, warmed a third of the way.
    const glm::vec3 accent =
        glm::mix(palette.particleCool, palette.particleWarm, 0.35f);

    switch (spec.kind)
    {
    case FixedSceneSpec::Kind::HomeDevices:
        PushDeviceConstellationScene(out, spec, spec.mix, spec.time,
                                     spec.sceneTime, width, height, dpr,
                                     palette, accent, atlas);
        break;
    case FixedSceneSpec::Kind::None:
        break;
    }
}

} // namespace klina::hologram::detail
