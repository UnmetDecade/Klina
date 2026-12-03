// Solar system template.
//
// A real three-dimensional model: the Sun at the origin, eight planets on
// their own circular orbits, Saturn's ring, and the Moon around the Earth.
// Every planet rides a revolute joint at the Sun, so the orbit positions come
// from the runtime's joint evaluation, never from a baked per-frame track.
//
// Sizes and orbital radii are compressed for legibility (the outer planets
// would otherwise be dots tens of metres away), but the *ordering* and the
// direction of motion are real, and each planet makes a whole number of
// revolutions per 24 s loop so the cycle closes without a jump:
//
//   Mercury..Neptune revolutions per 24 s: 12, 8, 6, 5, 4, 3, 2, 1
//
// The top-down shot at 8 s is the orbit diagram the whole template is for.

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

constexpr float kSolarDuration = 24.0f;
constexpr int kOrbitSamples = 61;

struct PlanetSpec
{
    const char* id;
    const char* label;
    float orbitRadius;
    float bodyRadius;
    int revolutions;
    float labelHeight;
};

// labelHeight clears the label's own keep-out box (the projected body plus
// the layout pad): with a small offset the preferred spot would sit inside the
// planet it labels and every planet would report as overlapping.
const PlanetSpec kPlanets[] = {
    {"mercury", "水星", 1.35f, 0.10f, 12, 0.66f},
    {"venus", "金星", 1.85f, 0.14f, 8, 0.70f},
    {"earth", "地球", 2.45f, 0.15f, 6, 0.70f},
    {"mars", "火星", 3.05f, 0.11f, 5, 0.67f},
    {"jupiter", "木星", 4.35f, 0.32f, 4, 0.88f},
    {"saturn", "土星", 5.55f, 0.27f, 3, 0.83f},
    {"uranus", "天王星", 6.75f, 0.19f, 2, 0.75f},
    {"neptune", "海王星", 7.85f, 0.18f, 1, 0.74f},
};

// The role, not the id, is what the renderer maps to a procedural material:
// gas and ice giants need their banded/limb look, Venus a cloud deck, and the
// rocky bodies the relief-shaded default. Keeping the mapping here means the
// adapter never has to know planet names.
const char* PlanetRole(const char* id)
{
    const std::string name(id);
    if (name == "jupiter" || name == "saturn")
    {
        return "planet_gas";
    }
    if (name == "uranus" || name == "neptune")
    {
        return "planet_ice";
    }
    if (name == "venus")
    {
        return "planet_cloud";
    }
    if (name == "mercury" || name == "mars")
    {
        return "planet_rock";
    }
    return "planet";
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

Object& AddProcedural(Document& document, const std::string& id,
                      const std::string& parent, const std::string& builder,
                      std::vector<std::pair<std::string, double>> params,
                      Transform transform, const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Mesh, parent, role);
    object.geometry.procedural = builder;
    object.geometry.params = std::move(params);
    object.transform = transform;
    return object;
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

Object& AddJoint(Document& document, const std::string& id,
                 const std::string& parent, Transform transform,
                 const std::string& role)
{
    Object& object = AddObject(document, id, ObjectType::Joint, parent, role);
    object.joint.type = JointType::Revolute;
    object.joint.axis = Vec3{0.0f, 1.0f, 0.0f};
    object.transform = transform;
    return object;
}

Vec3 MakeVec3(float x, float y, float z)
{
    return Vec3{x, y, z};
}

bool BuildSun(const std::vector<std::pair<std::string, double>>& params,
              MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"radius", 0.85}}, values, error)
        || !Positive(values, error))
    {
        return false;
    }
    const float radius = static_cast<float>(values[0]);
    // A globe, not a tangle: seven latitude rings and eight meridians on a
    // smooth 32 x 16 sphere. Three rings and four meridians read as a knot of
    // tilted loops once the far side is drawn.
    AddUvSphere(out, Vec3{0.0f, 0.0f, 0.0f}, radius, 32, 16, 2, 4);
    // Corona traces: two edge-only rings just above the photosphere.
    const uint32_t inner = AppendRing(
        out, [&]
        {
            std::vector<Vec3> points;
            for (uint32_t i = 0; i < 32; ++i)
            {
                const float a = 2.0f * kPi * static_cast<float>(i) / 32.0f;
                points.push_back(MakeVec3(radius * 1.18f * std::cos(a),
                                          radius * 0.35f,
                                          radius * 1.18f * std::sin(a)));
            }
            return points;
        }());
    AddRingEdges(out, inner, 32);
    NormalizeEdges(out);
    return true;
}

bool BuildOrbit(const std::vector<std::pair<std::string, double>>& params,
                MeshData& out, std::string& error)
{
    std::vector<double> values;
    if (!ReadParams(params, {{"radius", 1.0}}, values, error)
        || !Positive(values, error))
    {
        return false;
    }
    AddCircleEdgesXZ(out, Vec3{0.0f, 0.0f, 0.0f},
                     static_cast<float>(values[0]), 128);
    NormalizeEdges(out);
    return true;
}

void AddOrbitTrack(Document& document, const std::string& id,
                   const std::string& target, int revolutions)
{
    Animation animation;
    animation.id = id;
    animation.target = target;
    animation.property = Property::JointAngleDeg;
    animation.start = 0.0f;
    animation.end = kSolarDuration;
    animation.interpolation = Interpolation::Linear;
    for (int i = 0; i < kOrbitSamples; ++i)
    {
        const float t = kSolarDuration * static_cast<float>(i)
            / static_cast<float>(kOrbitSamples - 1);
        KeyValue value;
        value.type = KeyValue::Type::Number;
        value.number =
            static_cast<double>(360.0f * static_cast<float>(revolutions) * t
                                / kSolarDuration);
        animation.keyframes.push_back(Keyframe{t, value});
    }
    document.animations.push_back(std::move(animation));
}

// A fixed-screen note: no anchor drift, no leader. Used for the honesty note
// that says the sizes and orbits are compressed.
void AddScreenNote(Document& document, const std::string& id,
                   const std::string& text, float x, float y, float start,
                   float end, int priority)
{
    Annotation annotation;
    annotation.id = id;
    annotation.text = text;
    annotation.anchor.object = "solar_system";
    annotation.size = 13.0f;
    annotation.maxWidth = 260.0f;
    annotation.priority = priority;
    annotation.start = start;
    annotation.end = end;
    annotation.type = "annotation_note";
    annotation.placement = "fixed_screen";
    annotation.leader = "none";
    annotation.hasScreenPosition = true;
    annotation.screenX = x;
    annotation.screenY = y;
    document.annotations.push_back(std::move(annotation));
}

void AddAnnotation(Document& document, const std::string& id,
                   const std::string& text, const std::string& anchor,
                   Vec3 offset, float start, float end, int priority)
{
    Annotation annotation;
    annotation.id = id;
    annotation.text = text;
    annotation.anchor.object = anchor;
    annotation.anchor.offset = offset;
    annotation.size = 15.0f;
    annotation.maxWidth = 150.0f;
    annotation.priority = priority;
    annotation.start = start;
    annotation.end = end;
    document.annotations.push_back(std::move(annotation));
}

CameraShot MakeShot(const std::string& id, ShotPreset preset, Vec3 position,
                    Vec3 target, Vec3 up, float start, float end)
{
    CameraShot shot;
    shot.id = id;
    shot.preset = preset;
    shot.position = position;
    shot.target = target;
    shot.up = up;
    shot.start = start;
    shot.end = end;
    shot.transitionSeconds = 0.8f;
    shot.transitionEasing = Easing::EaseInOut;
    return shot;
}

Document BuildSolarSystemDocument()
{
    Document document;
    document.scene.id = "solar_system";
    document.scene.title = "太阳系";
    document.scene.domain = "astronomy.solar_system";
    document.scene.duration = kSolarDuration;
    document.scene.loop = true;

    document.environment.background = "black";
    document.style.lineWidth = 1.2f;
    document.style.glowIntensity = 0.24f;
    document.camera.fovDegrees = 45.0f;
    document.camera.nearPlane = 0.05f;
    document.camera.farPlane = 120.0f;

    AddObject(document, "solar_system", ObjectType::Group, "", "solar_system");

    Transform sunTransform;
    AddProcedural(document, "sun", "solar_system", "solar.sun",
                  {{"radius", 0.85}}, sunTransform, "sun");

    for (const PlanetSpec& planet : kPlanets)
    {
        const std::string orbitId = std::string(planet.id) + "_orbit";
        Transform orbitTransform;
        AddProcedural(document, orbitId, "solar_system", "solar.orbit",
                      {{"radius", static_cast<double>(planet.orbitRadius)}},
                      orbitTransform, "orbit");

        const std::string jointId = std::string(planet.id) + "_orbit_joint";
        Transform jointTransform;
        AddJoint(document, jointId, "solar_system", jointTransform,
                 "orbit_joint");

        Transform planetTransform;
        planetTransform.translation =
            MakeVec3(planet.orbitRadius, 0.0f, 0.0f);
        AddPrimitive(document, planet.id, jointId, PrimitiveKind::Sphere,
                     {{"radius", static_cast<double>(planet.bodyRadius)},
                      {"segments", 18.0},
                      {"rings", 9.0}},
                     planetTransform, PlanetRole(planet.id));

        if (std::string(planet.id) == "saturn")
        {
            Transform ringTransform;
            ringTransform.rotationEulerDeg = MakeVec3(20.0f, 0.0f, 0.0f);
            AddPrimitive(document, "saturn_ring", "saturn",
                         PrimitiveKind::Torus,
                         {{"major_radius", 0.44},
                          {"minor_radius", 0.015},
                          {"major_segments", 48.0},
                          {"minor_segments", 4.0}},
                         ringTransform, "planet_ring");
        }
        if (std::string(planet.id) == "earth")
        {
            Transform moonJointTransform;
            AddJoint(document, "moon_orbit_joint", "earth", moonJointTransform,
                     "moon_orbit_joint");
            Transform moonTransform;
            moonTransform.translation = MakeVec3(0.34f, 0.03f, 0.0f);
            AddPrimitive(document, "moon", "moon_orbit_joint",
                         PrimitiveKind::Sphere,
                         {{"radius", 0.045}, {"segments", 10.0},
                          {"rings", 5.0}},
                         moonTransform, "moon");
        }

        AddOrbitTrack(document, std::string(planet.id) + "_orbit_path",
                      jointId, planet.revolutions);
    }
    // Twelve lunar months per loop, all integer: the cycle closes.
    AddOrbitTrack(document, "moon_orbit_path", "moon_orbit_joint", 12);

    // The Sun does not spin in this template: a rotating point-symmetric ball
    // carries no visible information, and the label would drift with it. The
    // procedural globe carries an identity transform, so this offset is the
    // leader's landing point; 0.95 sits just above the 0.85 photosphere, where
    // a detached anchor would leave the line hanging in space in the close-up.
    AddAnnotation(document, "label_sun", "太阳", "sun", MakeVec3(0.0f, 0.95f, 0.0f),
                  0.2f, 23.6f, 3);
    for (const PlanetSpec& planet : kPlanets)
    {
        const std::string id = planet.id;
        // The overview frames the outer orbits only partially, and the inner
        // close-up does not contain them at all: outer labels live in the
        // overview and the top-down diagram, never off-frame.
        const bool outer = id == "jupiter" || id == "saturn"
            || id == "uranus" || id == "neptune";
        const bool farOuter = id == "uranus" || id == "neptune";
        AddAnnotation(document, std::string("label_") + planet.id, planet.label,
                      planet.id,
                      MakeVec3(0.0f, planet.labelHeight, 0.0f),
                      farOuter ? 8.2f : 0.2f, outer ? 15.8f : 23.6f, 4);
    }

    // The diagram is the point, but the proportions are compressed: say so
    // instead of letting a viewer read the spacing as real.
    AddScreenNote(document, "note_scale", "示意比例 · 天体大小与轨道半径经压缩",
                  0.5f, 0.90f, 0.2f, 23.6f, 2);

    CameraShot shots[] = {
        MakeShot("overview", ShotPreset::ThreeQuarter, MakeVec3(6.9f, 8.1f, 11.7f),
                 MakeVec3(0.0f, 0.0f, 0.0f), MakeVec3(0.0f, 1.0f, 0.0f), 0.0f,
                 8.0f),
        // High enough that the whole 7.85 m orbit fits the vertical half of
        // the frame, so the top-down shot really is the complete diagram.
        MakeShot("orbit_diagram", ShotPreset::TopDown, MakeVec3(0.0f, 20.0f, 0.01f),
                 MakeVec3(0.0f, 0.0f, 0.0f), MakeVec3(0.0f, 0.0f, -1.0f), 8.0f,
                 16.0f),
        MakeShot("inner_worlds", ShotPreset::CloseUp, MakeVec3(3.1f, 2.3f, 4.3f),
                 MakeVec3(0.0f, 0.0f, 0.0f), MakeVec3(0.0f, 1.0f, 0.0f), 16.0f,
                 kSolarDuration),
    };
    for (CameraShot& shot : shots)
    {
        if (shot.id == "orbit_diagram")
        {
            shot.transitionSeconds = 0.9f;
        }
    }
    for (const CameraShot& shot : shots)
    {
        document.camera.shots.push_back(shot);
        TimelineEvent cut;
        cut.time = shot.start;
        cut.kind = TimelineEventKind::CameraShot;
        cut.target = shot.id;
        document.timeline.push_back(cut);
    }

    // Palette: a warm star, cool orbits, recognisable planet tints. The
    // structural orbits stay subdued so the bodies and their labels lead.
    document.style.primaryColor = 0x6FB8E8;
    document.style.secondaryColor = 0x1D4E73;
    document.style.accentColor = 0xFFE0A8;
    document.style.glowIntensity = 0.30f;
    const auto paint = [&document](const char* id, unsigned int color)
    {
        for (Object& object : document.objects)
        {
            if (object.id == id)
            {
                object.color = color;
                return;
            }
        }
    };
    paint("sun", 0xFFB13C);
    paint("mercury", 0xC9B8A8);
    paint("venus", 0xFFD79A);
    paint("earth", 0x63B8FF);
    paint("mars", 0xFF7A4D);
    paint("jupiter", 0xE8B36A);
    paint("saturn", 0xF0D49A);
    paint("saturn_ring", 0xD9C08A);
    paint("uranus", 0x8FE3E8);
    paint("neptune", 0x5A7BFF);
    paint("moon", 0xD8D8D8);
    for (const PlanetSpec& planet : kPlanets)
    {
        const std::string orbit = std::string(planet.id) + "_orbit";
        // The orbits are the diagram: bright enough to read at 1280 against a
        // non-black field, cool enough to stay behind the tinted planets.
        paint(orbit.c_str(), 0x4FA2DC);
    }
    paint("moon_orbit", 0x4A6E92);

    // Bodies are lit surfaces with the procedural planet material; the orbit
    // paths stay line-only so the diagram never turns into a solid disc. The
    // Sun is a source, so it carries its own light.
    const auto appearance = [&document](const char* id, AppearanceMode mode,
                                        float opacity, float emissive)
    {
        for (Object& object : document.objects)
        {
            if (object.id == id)
            {
                object.appearance.mode = mode;
                object.appearance.opacity = opacity;
                object.appearance.emissive = emissive;
                return;
            }
        }
    };
    appearance("sun", AppearanceMode::Solid, 1.0f, 1.30f);
    for (const PlanetSpec& planet : kPlanets)
    {
        // Mercury away from the star is dark; keep a little self-light so the
        // night side is readable without pretending it is lit.
        appearance(planet.id, AppearanceMode::Solid, 1.0f, 0.05f);
    }
    appearance("saturn_ring", AppearanceMode::Hybrid, 0.45f, 0.0f);
    appearance("moon", AppearanceMode::Solid, 1.0f, 0.05f);

    Backdrop& backdrop = document.environment.backdrop;
    backdrop.enabled = true;
    backdrop.mode = "nebula";
    backdrop.topColor = 0x01030A;
    backdrop.bottomColor = 0x0A0714;
    backdrop.glowColor = 0xFF9A3C;
    backdrop.glowX = 0.50f;
    backdrop.glowY = 0.56f;
    backdrop.glowSize = 0.26f;
    // The Sun's own warm halo, kept low so the cyan orbit curves stay the
    // brightest thing in the frame: the backdrop must never out-read the data.
    backdrop.glowStrength = 0.016f;
    backdrop.stars = 0.26f;
    backdrop.nebula = 0.030f;
    backdrop.vignette = 0.55f;

    Effect corona;
    corona.id = "sun_corona";
    corona.type = EffectType::Particles;
    corona.parent = "sun";
    corona.start = 0.0f;
    corona.end = kSolarDuration;
    corona.particles.shape = EmitterShape::Sphere;
    corona.particles.radius = 0.92f;
    corona.particles.count = 140;
    corona.particles.lifetime = 2.8f;
    corona.particles.speed = 0.10f;
    corona.particles.spread = 0.85f;
    corona.particles.direction = MakeVec3(0.0f, 1.0f, 0.0f);
    corona.particles.sizeStart = 9.0f;
    corona.particles.sizeEnd = 2.0f;
    corona.particles.colorStart = 0xFFD27A;
    corona.particles.colorEnd = 0xFF5A1F;
    corona.particles.alpha = 0.55f;
    corona.particles.cell = 2;
    corona.particles.seed = 17;
    document.effects.push_back(corona);

    Effect aura;
    aura.id = "earth_aura";
    aura.type = EffectType::Particles;
    aura.parent = "earth";
    aura.start = 0.0f;
    aura.end = kSolarDuration;
    aura.particles.shape = EmitterShape::Sphere;
    aura.particles.radius = 0.22f;
    aura.particles.count = 18;
    aura.particles.lifetime = 2.0f;
    aura.particles.speed = 0.05f;
    aura.particles.spread = 0.9f;
    aura.particles.sizeStart = 4.0f;
    aura.particles.sizeEnd = 1.0f;
    aura.particles.colorStart = 0x9BD8FF;
    aura.particles.colorEnd = 0x2A7AC0;
    aura.particles.alpha = 0.35f;
    aura.particles.cell = 2;
    aura.particles.seed = 29;
    document.effects.push_back(aura);

    return document;
}

bool Contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

} // namespace

namespace internal
{

void RegisterSolarBuilders(GeometryRegistry& registry)
{
    registry.RegisterProcedural("solar.sun", BuildSun);
    registry.RegisterProcedural("solar.orbit", BuildOrbit);
}

std::string BuildSolarSystemJson()
{
    return SerializeDocument(BuildSolarSystemDocument());
}

bool MatchesSolarIntent(const std::string& commandLower)
{
    return Contains(commandLower, "太阳系") || Contains(commandLower, "八大行星")
        || Contains(commandLower, "行星") || Contains(commandLower, "solar")
        || Contains(commandLower, "planet") || Contains(commandLower, "orbit")
        || Contains(commandLower, "轨道");
}

} // namespace internal

} // namespace klina::khse
