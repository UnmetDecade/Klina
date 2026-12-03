// Fixed scene: home device state.
//
// A device turn always renders the same subject: a hub with one lit body per
// device the tool audit reported, linked back to the hub. Nothing about the
// scene is invented — the audit supplies the names, the on/off state and
// whether the action was confirmed, and a turn without an audit gets the
// abstract hub with one "未确认设备" label instead of guessed bodies.
//
// The document is an ordinary KHSE scene: same validator, same compiler, same
// renderer. Only primitives are used, so the scene needs no geometry builders
// and is deterministic for a given audit.

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "frontend/khse/KhseSerialize.h"
#include "frontend/khse/KhseTemplateInternal.h"
#include "frontend/khse/KhseTemplateSupport.h"

namespace klina::khse
{

namespace
{

constexpr float kHomeDuration = 14.0f;
constexpr std::size_t kMaxDevices = 8u;
constexpr float kRingRadius = 1.55f;
constexpr float kDeviceY = 0.52f;

// Palette. Confirmed-on devices are amber, confirmed-off cool blue, anything
// the audit did not confirm red: state is readable before the label is read.
constexpr unsigned int kColorHub = 0x7FE8FF;
constexpr unsigned int kColorOn = 0xFFC069;
constexpr unsigned int kColorOff = 0x6FB6FF;
constexpr unsigned int kColorRejected = 0xFF6A5A;
constexpr unsigned int kColorPedestal = 0x3C5A78;
constexpr unsigned int kColorPlatform = 0x24445E;

std::string ClipUtf8(const std::string& text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes)
    {
        return text;
    }
    std::size_t cut = maxBytes;
    while (cut > 0
           && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
    {
        --cut;
    }
    return text.substr(0, cut) + "…";
}

Object& AddObject(Document& document, std::string id, ObjectType type,
                  std::string parent, std::string role)
{
    Object object;
    object.id = std::move(id);
    object.type = type;
    object.parent = std::move(parent);
    object.semanticRole = std::move(role);
    document.objects.push_back(std::move(object));
    return document.objects.back();
}

Object& AddPrimitive(Document& document, const std::string& id,
                     const std::string& parent, PrimitiveKind kind,
                     std::vector<std::pair<std::string, double>> params,
                     Transform transform, const std::string& role)
{
    Object& object =
        AddObject(document, id, ObjectType::Primitive, parent, role);
    object.geometry.primitive = kind;
    object.geometry.params = std::move(params);
    object.transform = transform;
    return object;
}

// A cylinder primitive spans +Y in its local space. Euler (a, yaw, 0) with
// the document's Rz*Ry*Rx order maps +Y onto the direction, so a link between
// two arbitrary points is two angles plus the midpoint.
void AddLinkBetween(Document& document, const std::string& id,
                    const std::string& parent, Vec3 from, Vec3 to,
                    double radius, unsigned int color)
{
    const Vec3 delta{to.x - from.x, to.y - from.y, to.z - from.z};
    const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y
                                   + delta.z * delta.z);
    if (!(length > 1.0e-4f))
    {
        return;
    }
    const float cosine = std::max(-1.0f, std::min(1.0f, delta.y / length));
    const float a = std::acos(cosine);
    const float yaw = std::atan2(delta.x, delta.z);
    Transform transform;
    transform.translation = Vec3{(from.x + to.x) * 0.5f,
                                 (from.y + to.y) * 0.5f,
                                 (from.z + to.z) * 0.5f};
    transform.rotationEulerDeg = Vec3{a * kRadToDeg, yaw * kRadToDeg, 0.0f};
    Object& link = AddPrimitive(document, id, parent, PrimitiveKind::Cylinder,
                                {{"radius", radius}, {"height", double(length)},
                                 {"segments", 10.0}},
                                transform, "link");
    link.color = color;
}

void AddAnnotation(Document& document, const std::string& id,
                   const std::string& text, const std::string& anchor,
                   Vec3 offset, std::string type, std::string placement,
                   float maxWidth, int priority)
{
    Annotation annotation;
    annotation.id = id;
    annotation.text = text;
    annotation.anchor.object = anchor;
    annotation.anchor.offset = offset;
    annotation.size = 15.0f;
    annotation.maxWidth = maxWidth;
    annotation.priority = priority;
    annotation.start = 0.25f;
    annotation.end = kHomeDuration - 0.25f;
    annotation.type = std::move(type);
    annotation.placement = std::move(placement);
    annotation.leader = "straight";
    document.annotations.push_back(std::move(annotation));
}

void AddSpin(Document& document, const std::string& id,
             const std::string& target, float degrees)
{
    Animation animation;
    animation.id = id;
    animation.target = target;
    animation.property = Property::RotationEulerDeg;
    animation.start = 0.0f;
    animation.end = kHomeDuration;
    animation.interpolation = Interpolation::Linear;
    constexpr int kSamples = 29;
    for (int i = 0; i < kSamples; ++i)
    {
        const float t = kHomeDuration * static_cast<float>(i)
            / static_cast<float>(kSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Vec3;
        value.vec = Vec3{0.0f, degrees * static_cast<float>(i)
                                   / static_cast<float>(kSamples - 1),
                         0.0f};
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

CameraShot MakeShot(const std::string& id, Vec3 position, Vec3 target)
{
    CameraShot shot;
    shot.id = id;
    shot.preset = ShotPreset::ThreeQuarter;
    shot.position = position;
    shot.target = target;
    shot.up = Vec3{0.0f, 1.0f, 0.0f};
    shot.start = 0.0f;
    shot.end = kHomeDuration;
    shot.transitionSeconds = 0.6f;
    shot.transitionEasing = Easing::EaseInOut;
    return shot;
}

std::string DeviceStateText(const FixedSceneDevice& device)
{
    if (!device.confirmed)
    {
        return "未确认";
    }
    if (device.hasState)
    {
        return device.on ? "已开启" : "已关闭";
    }
    return ClipUtf8(device.status, 24u);
}

unsigned int DeviceColor(const FixedSceneDevice& device)
{
    if (!device.confirmed)
    {
        return kColorRejected;
    }
    if (device.hasState)
    {
        return device.on ? kColorOn : kColorOff;
    }
    return kColorOff;
}

Document BuildHomeDocument(const FixedSceneInput& input)
{
    const std::size_t count =
        std::min(input.devices.size(), kMaxDevices);

    Document document;
    document.scene.id = "home_devices";
    document.scene.title = "家居设备";
    document.scene.domain = "home.devices";
    document.scene.duration = kHomeDuration;
    document.scene.loop = false;

    document.environment.background = "black";
    document.style.lineWidth = 1.35f;
    document.style.glowIntensity = 0.26f;
    document.camera.fovDegrees = 45.0f;
    document.camera.nearPlane = 0.02f;
    document.camera.farPlane = 60.0f;

    AddObject(document, "home", ObjectType::Group, "", "home");

    // The floor disc and the hub. The disc is a flat cylinder so it reads as
    // a stage surface from every angle the slow spin visits.
    Transform platform;
    platform.translation = Vec3{0.0f, -0.04f, 0.0f};
    AddPrimitive(document, "platform", "home", PrimitiveKind::Cylinder,
                 {{"radius", 2.45}, {"height", 0.05}, {"segments", 48.0}},
                 platform, "platform")
        .color = kColorPlatform;

    Transform hubTransform;
    hubTransform.translation = Vec3{0.0f, 0.62f, 0.0f};
    AddPrimitive(document, "hub", "home", PrimitiveKind::Sphere,
                 {{"radius", 0.30}, {"segments", 24.0}, {"rings", 12.0}},
                 hubTransform, "hub")
        .color = kColorHub;

    for (int ring = 0; ring < 2; ++ring)
    {
        Transform transform;
        transform.translation = Vec3{0.0f, 0.62f, 0.0f};
        transform.rotationEulerDeg =
            Vec3{ring == 0 ? 0.0f : 62.0f, 0.0f, 0.0f};
        const double major = ring == 0 ? 0.46 : 0.60;
        AddPrimitive(document, "hub_ring_" + std::to_string(ring), "home",
                     PrimitiveKind::Torus,
                     {{"major_radius", major},
                      {"minor_radius", 0.010},
                      {"major_segments", 48.0},
                      {"minor_segments", 6.0}},
                     transform, "hub_ring")
            .color = kColorHub;
    }

    for (std::size_t i = 0; i < count; ++i)
    {
        const FixedSceneDevice& device = input.devices[i];
        const float angle = kPi * 0.25f
            + 2.0f * kPi * static_cast<float>(i)
                / static_cast<float>(std::max<std::size_t>(count, 1u));
        const float x = kRingRadius * std::cos(angle);
        const float z = kRingRadius * std::sin(angle);
        const std::string suffix = std::to_string(i);
        const unsigned int color = DeviceColor(device);

        Transform pedestal;
        pedestal.translation = Vec3{x, kDeviceY * 0.5f - 0.06f, z};
        AddPrimitive(document, "pedestal_" + suffix, "home",
                     PrimitiveKind::Cylinder,
                     {{"radius", 0.035},
                      {"height", double(kDeviceY - 0.06f)},
                      {"segments", 12.0}},
                     pedestal, "pedestal")
            .color = kColorPedestal;

        Transform node;
        node.translation = Vec3{x, kDeviceY, z};
        AddPrimitive(document, "device_" + suffix, "home",
                     PrimitiveKind::Sphere,
                     {{"radius", 0.20}, {"segments", 20.0}, {"rings", 10.0}},
                     node, "device")
            .color = color;

        Transform statusRing;
        statusRing.translation = Vec3{x, kDeviceY, z};
        AddPrimitive(document, "device_ring_" + suffix, "home",
                     PrimitiveKind::Torus,
                     {{"major_radius", 0.30},
                      {"minor_radius", 0.011},
                      {"major_segments", 40.0},
                      {"minor_segments", 6.0}},
                     statusRing, "status_ring")
            .color = color;

        AddLinkBetween(document, "link_" + suffix, "home",
                       Vec3{0.0f, 0.62f, 0.0f}, Vec3{x, kDeviceY, z}, 0.016,
                       color);

        AddAnnotation(document, "label_" + suffix,
                      ClipUtf8(device.name, 48u) + " · " + DeviceStateText(device),
                      "device_" + suffix, Vec3{0.0f, 0.42f, 0.0f},
                      "data_label", "world_anchored", 210.0f,
                      device.confirmed ? 4 : 5);
    }

    AddAnnotation(document, "title", "家居设备", "home", Vec3{0.0f, 1.55f, 0.0f},
                  "scene_title", "fixed_screen", 220.0f, 6);
    document.annotations.back().screenX = 0.5f;
    document.annotations.back().screenY = 0.08f;
    document.annotations.back().hasScreenPosition = true;

    if (count == 0u)
    {
        // No audit: the hub exists, the state does not. One label says so.
        AddAnnotation(document, "label_unconfirmed", "未确认设备",
                      "hub", Vec3{0.0f, 0.62f, 0.0f}, "annotation_note",
                      "world_anchored", 200.0f, 5);
        AddAnnotation(document, "note_audit", "无设备执行审计 · 不推断状态",
                      "hub", Vec3{0.0f, -0.55f, 0.0f}, "annotation_note",
                      "world_anchored", 240.0f, 3);
    }

    AddSpin(document, "home_spin", "home", 108.0f);

    document.camera.shots.push_back(
        MakeShot("home_overview", Vec3{4.6f, 3.0f, 5.2f},
                 Vec3{0.0f, 0.75f, 0.0f}));
    TimelineEvent cut;
    cut.time = 0.0f;
    cut.kind = TimelineEventKind::CameraShot;
    cut.target = "home_overview";
    document.timeline.push_back(cut);

    document.style.primaryColor = kColorHub;
    document.style.secondaryColor = 0x1E4158;
    document.style.accentColor = kColorOn;
    document.style.glowIntensity = 0.30f;

    Backdrop& backdrop = document.environment.backdrop;
    backdrop.enabled = true;
    backdrop.mode = "gradient";
    backdrop.topColor = 0x03121E;
    backdrop.bottomColor = 0x010509;
    backdrop.glowColor = 0x2FA8D8;
    backdrop.glowX = 0.50f;
    backdrop.glowY = 0.56f;
    backdrop.glowSize = 0.42f;
    backdrop.glowStrength = 0.018f;
    backdrop.stars = 0.10f;
    backdrop.nebula = 0.02f;
    backdrop.vignette = 0.52f;
    backdrop.grid = 0.12f;

    Effect aura;
    aura.id = "hub_aura";
    aura.type = EffectType::Particles;
    aura.parent = "hub";
    aura.start = 0.0f;
    aura.end = kHomeDuration;
    aura.particles.shape = EmitterShape::Sphere;
    aura.particles.radius = 0.48f;
    aura.particles.count = 56;
    aura.particles.lifetime = 1.5f;
    aura.particles.speed = 0.08f;
    aura.particles.spread = 0.9f;
    aura.particles.sizeStart = 6.0f;
    aura.particles.sizeEnd = 1.5f;
    aura.particles.colorStart = 0x9CF0FF;
    aura.particles.colorEnd = 0x2A7CB8;
    aura.particles.alpha = 0.36f;
    aura.particles.cell = 2;
    aura.particles.seed = 11;
    document.effects.push_back(aura);

    return document;
}

bool Contains(const std::string& text, const std::string& needle)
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

namespace internal
{

std::string BuildHomeDevicesJson(const FixedSceneInput& input)
{
    return SerializeDocument(BuildHomeDocument(input));
}

bool MatchesDeviceCommand(const std::string& commandLower)
{
    // Same vocabulary the reply honesty gate uses: an action verb plus a
    // device noun. A bare device name ("客厅的灯") is also a device turn.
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
    return action && device;
}

} // namespace internal

} // namespace klina::khse
