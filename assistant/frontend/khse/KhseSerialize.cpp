#include "frontend/khse/KhseSerialize.h"

#include <cmath>
#include <cstdio>

namespace klina::khse
{

namespace
{

const char* ObjectTypeName(ObjectType type)
{
    switch (type)
    {
    case ObjectType::Group: return "group";
    case ObjectType::Mesh: return "mesh";
    case ObjectType::Primitive: return "primitive";
    case ObjectType::Joint: return "joint";
    case ObjectType::AnnotationAnchor: return "annotation_anchor";
    }
    return "group";
}

const char* PrimitiveName(PrimitiveKind kind)
{
    switch (kind)
    {
    case PrimitiveKind::Box: return "box";
    case PrimitiveKind::Sphere: return "sphere";
    case PrimitiveKind::Cylinder: return "cylinder";
    case PrimitiveKind::Cone: return "cone";
    case PrimitiveKind::Torus: return "torus";
    case PrimitiveKind::Capsule: return "capsule";
    case PrimitiveKind::None: break;
    }
    return "";
}

const char* JointTypeName(JointType type)
{
    switch (type)
    {
    case JointType::Revolute: return "revolute";
    case JointType::Prismatic: return "prismatic";
    case JointType::Fixed: return "fixed";
    case JointType::None: break;
    }
    return "fixed";
}

const char* WireStyleName(WireStyle style)
{
    switch (style)
    {
    case WireStyle::Structural: return "structural";
    case WireStyle::Silhouette: return "silhouette";
    case WireStyle::Mesh: return "mesh";
    }
    return "structural";
}

const char* ShotPresetName(ShotPreset preset)
{
    switch (preset)
    {
    case ShotPreset::Establishing: return "establishing";
    case ShotPreset::ThreeQuarter: return "three_quarter";
    case ShotPreset::SideFollow: return "side_follow";
    case ShotPreset::CloseUp: return "close_up";
    case ShotPreset::OrbitDetail: return "orbit_detail";
    case ShotPreset::Cutaway: return "cutaway";
    case ShotPreset::TopDown: return "top_down";
    case ShotPreset::Custom: return "custom";
    }
    return "establishing";
}

const char* EasingName(Easing easing)
{
    switch (easing)
    {
    case Easing::Linear: return "linear";
    case Easing::EaseIn: return "ease_in";
    case Easing::EaseOut: return "ease_out";
    case Easing::EaseInOut: return "ease_in_out";
    case Easing::Step: return "step";
    }
    return "ease_in_out";
}

const char* PropertyName(Property property)
{
    switch (property)
    {
    case Property::Translation: return "translation";
    case Property::RotationEulerDeg: return "rotation_euler_deg";
    case Property::Scale: return "scale";
    case Property::JointAngleDeg: return "joint_angle_deg";
    case Property::JointOffset: return "joint_offset";
    case Property::Visibility: return "visibility";
    }
    return "translation";
}

const char* InterpolationName(Interpolation interpolation)
{
    switch (interpolation)
    {
    case Interpolation::Step: return "step";
    case Interpolation::Linear: return "linear";
    case Interpolation::EaseInOut: return "ease_in_out";
    case Interpolation::Cubic: return "cubic";
    }
    return "linear";
}

const char* TimelineEventName(TimelineEventKind kind)
{
    switch (kind)
    {
    case TimelineEventKind::CameraShot: return "camera_shot";
    case TimelineEventKind::AnnotationVisible: return "annotation_visible";
    case TimelineEventKind::Pause: return "pause";
    case TimelineEventKind::Speed: return "speed";
    }
    return "camera_shot";
}

std::string Number(double value)
{
    if (!std::isfinite(value))
    {
        value = 0.0;
    }
    if (value == 0.0)
    {
        return "0";
    }
    char buffer[64] = {};
    std::snprintf(buffer, sizeof(buffer), "%.7g", value);
    std::string text(buffer);
    if (text == "-0")
    {
        text = "0";
    }
    return text;
}

void AppendString(std::string& out, const std::string& text)
{
    out.push_back('"');
    for (const unsigned char byte : text)
    {
        switch (byte)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (byte < 0x20)
            {
                char escape[8] = {};
                std::snprintf(escape, sizeof(escape), "\\u%04X", byte);
                out += escape;
            }
            else
            {
                out.push_back(static_cast<char>(byte));
            }
            break;
        }
    }
    out.push_back('"');
}

void AppendVec3(std::string& out, const Vec3& value)
{
    out.push_back('[');
    out += Number(value.x);
    out += ", ";
    out += Number(value.y);
    out += ", ";
    out += Number(value.z);
    out.push_back(']');
}

void AppendColor(std::string& out, unsigned int rgb)
{
    char text[16] = {};
    std::snprintf(text, sizeof(text), "\"#%06X\"", rgb & 0xFFFFFFu);
    out += text;
}

bool IsIdentity(const Transform& transform)
{
    return transform.translation.x == 0.0f
        && transform.translation.y == 0.0f
        && transform.translation.z == 0.0f
        && transform.rotationEulerDeg.x == 0.0f
        && transform.rotationEulerDeg.y == 0.0f
        && transform.rotationEulerDeg.z == 0.0f
        && transform.scale.x == 1.0f && transform.scale.y == 1.0f
        && transform.scale.z == 1.0f;
}

void AppendTransform(std::string& out, const Transform& transform)
{
    out += "{\"translation\": ";
    AppendVec3(out, transform.translation);
    out += ", \"rotation_euler_deg\": ";
    AppendVec3(out, transform.rotationEulerDeg);
    out += ", \"scale\": ";
    AppendVec3(out, transform.scale);
    out.push_back('}');
}

void AppendGeometry(std::string& out, const GeometryRef& geometry)
{
    out.push_back('{');
    bool first = true;
    if (geometry.primitive != PrimitiveKind::None)
    {
        out += "\"primitive\": ";
        AppendString(out, PrimitiveName(geometry.primitive));
        first = false;
    }
    else if (!geometry.procedural.empty())
    {
        out += "\"procedural\": ";
        AppendString(out, geometry.procedural);
        first = false;
    }
    else if (!geometry.asset.empty())
    {
        out += "\"asset\": ";
        AppendString(out, geometry.asset);
        first = false;
    }
    else if (!geometry.meshPositions.empty())
    {
        out += "\"mesh\": {\"positions\": [";
        for (std::size_t i = 0; i < geometry.meshPositions.size(); ++i)
        {
            if (i != 0)
            {
                out += ", ";
            }
            const Vec3& vertex = geometry.meshPositions[i];
            out += Number(vertex.x);
            out += ", ";
            out += Number(vertex.y);
            out += ", ";
            out += Number(vertex.z);
        }
        out.push_back(']');
        if (!geometry.meshIndices.empty())
        {
            out += ", \"indices\": [";
            for (std::size_t i = 0; i < geometry.meshIndices.size(); ++i)
            {
                if (i != 0)
                {
                    out += ", ";
                }
                out += std::to_string(geometry.meshIndices[i]);
            }
            out.push_back(']');
        }
        if (!geometry.meshEdges.empty())
        {
            out += ", \"edges\": [";
            for (std::size_t i = 0; i < geometry.meshEdges.size(); ++i)
            {
                if (i != 0)
                {
                    out += ", ";
                }
                out += std::to_string(geometry.meshEdges[i].first);
                out += ", ";
                out += std::to_string(geometry.meshEdges[i].second);
            }
            out.push_back(']');
        }
        out.push_back('}');
        first = false;
    }
    if (!geometry.params.empty())
    {
        if (!first)
        {
            out += ", ";
        }
        out += "\"params\": {";
        for (std::size_t i = 0; i < geometry.params.size(); ++i)
        {
            if (i != 0)
            {
                out += ", ";
            }
            AppendString(out, geometry.params[i].first);
            out += ": ";
            out += Number(geometry.params[i].second);
        }
        out.push_back('}');
    }
    out.push_back('}');
}

void AppendKeyValue(std::string& out, const KeyValue& value)
{
    switch (value.type)
    {
    case KeyValue::Type::Number:
        out += Number(value.number);
        break;
    case KeyValue::Type::Vec3:
        AppendVec3(out, value.vec);
        break;
    case KeyValue::Type::Bool:
        out += value.boolean ? "true" : "false";
        break;
    }
}

void AppendObject(std::string& out, const Object& object)
{
    out += "{\"id\": ";
    AppendString(out, object.id);
    out += ", \"type\": ";
    AppendString(out, ObjectTypeName(object.type));
    if (!object.parent.empty())
    {
        out += ", \"parent\": ";
        AppendString(out, object.parent);
    }
    if (object.geometry.primitive != PrimitiveKind::None
        || !object.geometry.procedural.empty()
        || !object.geometry.asset.empty()
        || !object.geometry.meshPositions.empty()
        || !object.geometry.params.empty())
    {
        out += ", \"geometry\": ";
        AppendGeometry(out, object.geometry);
    }
    if (!IsIdentity(object.transform))
    {
        out += ", \"transform\": ";
        AppendTransform(out, object.transform);
    }
    if (!object.visible)
    {
        out += ", \"visible\": false";
    }
    if (object.wire.style != WireStyle::Structural
        || object.wire.density != 1.0f || object.wire.hiddenEdges)
    {
        out += ", \"wireframe\": {\"style\": ";
        AppendString(out, WireStyleName(object.wire.style));
        out += ", \"density\": ";
        out += Number(object.wire.density);
        out += object.wire.hiddenEdges ? ", \"hidden_edges\": true}"
                                       : ", \"hidden_edges\": false}";
    }
    if (object.joint.type != JointType::None)
    {
        out += ", \"joint\": {\"type\": ";
        AppendString(out, JointTypeName(object.joint.type));
        out += ", \"axis\": ";
        AppendVec3(out, object.joint.axis);
        out += ", \"limits\": [";
        out += Number(object.joint.minValue);
        out += ", ";
        out += Number(object.joint.maxValue);
        out += "]}";
    }
    if (!object.semanticRole.empty())
    {
        out += ", \"semantic_role\": ";
        AppendString(out, object.semanticRole);
    }
    if (!object.name.empty())
    {
        out += ", \"name\": ";
        AppendString(out, object.name);
    }
    if (!object.fidelity.empty())
    {
        out += ", \"fidelity\": ";
        AppendString(out, object.fidelity);
    }
    if (object.hasBounds)
    {
        out += ", \"bounds\": [";
        out += Number(object.boundsMin.x);
        out += ", ";
        out += Number(object.boundsMin.y);
        out += ", ";
        out += Number(object.boundsMin.z);
        out += ", ";
        out += Number(object.boundsMax.x);
        out += ", ";
        out += Number(object.boundsMax.y);
        out += ", ";
        out += Number(object.boundsMax.z);
        out.push_back(']');
    }
    if (!object.metadataJson.empty())
    {
        out += ", \"metadata\": " + object.metadataJson;
    }
    if (!object.provenanceJson.empty())
    {
        out += ", \"provenance\": " + object.provenanceJson;
    }
    if (object.color != 0u)
    {
        out += ", \"color\": ";
        AppendColor(out, object.color);
    }
    const Appearance& appearance = object.appearance;
    if (appearance.mode != AppearanceMode::Wireframe
        || appearance.opacity != 0.0f || appearance.emissive != 0.0f
        || appearance.glow != 0.0f)
    {
        out += ", \"appearance\": {\"mode\": ";
        switch (appearance.mode)
        {
        case AppearanceMode::Wireframe:
            AppendString(out, "wireframe");
            break;
        case AppearanceMode::WireframeGlow:
            AppendString(out, "wireframe_with_glow");
            break;
        case AppearanceMode::TransparentSurface:
            AppendString(out, "transparent_surface");
            break;
        case AppearanceMode::SurfaceWithEdges:
            AppendString(out, "surface_with_edges");
            break;
        case AppearanceMode::Solid:
            AppendString(out, "solid_visualization");
            break;
        case AppearanceMode::ParticleRepresentation:
            AppendString(out, "particle_representation");
            break;
        case AppearanceMode::Hybrid:
            AppendString(out, "hybrid");
            break;
        }
        if (appearance.opacity != 0.0f)
        {
            out += ", \"opacity\": ";
            out += Number(appearance.opacity);
        }
        if (appearance.emissive != 0.0f)
        {
            out += ", \"emissive\": ";
            out += Number(appearance.emissive);
        }
        if (appearance.glow != 0.0f)
        {
            out += ", \"glow\": ";
            out += Number(appearance.glow);
        }
        out.push_back('}');
    }
    out.push_back('}');
}

void AppendAnimation(std::string& out, const Animation& animation)
{
    out += "{\"id\": ";
    AppendString(out, animation.id);
    out += ", \"target\": ";
    AppendString(out, animation.target);
    out += ", \"property\": ";
    AppendString(out, PropertyName(animation.property));
    out += ", \"start\": ";
    out += Number(animation.start);
    out += ", \"end\": ";
    out += Number(animation.end);
    if (animation.loop)
    {
        out += ", \"loop\": true";
    }
    out += ", \"interpolation\": ";
    AppendString(out, InterpolationName(animation.interpolation));
    out += ", \"keyframes\": [";
    for (std::size_t i = 0; i < animation.keyframes.size(); ++i)
    {
        if (i != 0)
        {
            out += ", ";
        }
        out += "{\"t\": ";
        out += Number(animation.keyframes[i].t);
        out += ", \"value\": ";
        AppendKeyValue(out, animation.keyframes[i].value);
        out.push_back('}');
    }
    out += "]}";
}

void AppendAnnotation(std::string& out, const Annotation& annotation)
{
    out += "{\"id\": ";
    AppendString(out, annotation.id);
    out += ", \"text\": ";
    AppendString(out, annotation.text);
    out += ", \"anchor\": {";
    if (!annotation.anchor.object.empty())
    {
        out += "\"object\": ";
        AppendString(out, annotation.anchor.object);
    }
    if (annotation.anchor.hasPoint)
    {
        if (!annotation.anchor.object.empty())
        {
            out += ", ";
        }
        out += "\"point\": ";
        AppendVec3(out, annotation.anchor.point);
    }
    out += ", \"offset\": ";
    AppendVec3(out, annotation.anchor.offset);
    out.push_back('}');
    out += ", \"size\": ";
    out += Number(annotation.size);
    out += ", \"max_width\": ";
    out += Number(annotation.maxWidth);
    if (annotation.color != 0)
    {
        out += ", \"color\": ";
        AppendColor(out, annotation.color);
    }
    out += ", \"start\": ";
    out += Number(annotation.start);
    out += ", \"end\": ";
    out += Number(annotation.end);
    out += ", \"priority\": ";
    out += Number(annotation.priority);
    if (!annotation.avoid)
    {
        out += ", \"avoid\": false";
    }
    if (annotation.type != "object_label")
    {
        out += ", \"type\": ";
        AppendString(out, annotation.type);
    }
    if (annotation.placement != "world_anchored")
    {
        out += ", \"placement\": ";
        AppendString(out, annotation.placement);
    }
    if (annotation.hasScreenPosition)
    {
        out += ", \"screen_position\": [";
        out += Number(annotation.screenX);
        out += ", ";
        out += Number(annotation.screenY);
        out += "]";
    }
    if (annotation.leader != "straight")
    {
        out += ", \"leader\": ";
        AppendString(out, annotation.leader);
    }
    out.push_back('}');
}

void AppendTimelineEvent(std::string& out, const TimelineEvent& event)
{
    out += "{\"time\": ";
    out += Number(event.time);
    out += ", \"event\": ";
    AppendString(out, TimelineEventName(event.kind));
    if (!event.target.empty())
    {
        out += ", \"target\": ";
        AppendString(out, event.target);
    }
    if (event.kind != TimelineEventKind::CameraShot)
    {
        out += ", \"value\": ";
        out += Number(event.value);
    }
    out.push_back('}');
}

void AppendShot(std::string& out, const CameraShot& shot)
{
    out += "{\"id\": ";
    AppendString(out, shot.id);
    out += ", \"preset\": ";
    AppendString(out, ShotPresetName(shot.preset));
    out += ", \"position\": ";
    AppendVec3(out, shot.position);
    out += ", \"target\": ";
    AppendVec3(out, shot.target);
    out += ", \"up\": ";
    AppendVec3(out, shot.up);
    out += ", \"start\": ";
    out += Number(shot.start);
    out += ", \"end\": ";
    out += Number(shot.end);
    out += ", \"transition_seconds\": ";
    out += Number(shot.transitionSeconds);
    out += ", \"transition_easing\": ";
    AppendString(out, EasingName(shot.transitionEasing));
    out.push_back('}');
}

void AppendBackdrop(std::string& out, const Backdrop& back)
{
    out += "{\"mode\": ";
    AppendString(out, back.mode);
    out += ", \"top_color\": ";
    AppendColor(out, back.topColor);
    out += ", \"bottom_color\": ";
    AppendColor(out, back.bottomColor);
    out += ", \"glow_color\": ";
    AppendColor(out, back.glowColor);
    out += ", \"glow_x\": ";
    out += Number(back.glowX);
    out += ", \"glow_y\": ";
    out += Number(back.glowY);
    out += ", \"glow_size\": ";
    out += Number(back.glowSize);
    out += ", \"glow_strength\": ";
    out += Number(back.glowStrength);
    out += ", \"stars\": ";
    out += Number(back.stars);
    out += ", \"nebula\": ";
    out += Number(back.nebula);
    out += ", \"vignette\": ";
    out += Number(back.vignette);
    if (back.parallax != 0.0f)
    {
        out += ", \"parallax\": ";
        out += Number(back.parallax);
    }
    if (back.grid != 0.0f)
    {
        out += ", \"grid\": ";
        out += Number(back.grid);
    }
    if (back.haze != 0.0f)
    {
        out += ", \"haze\": ";
        out += Number(back.haze);
    }
    out.push_back('}');
}

void AppendEffect(std::string& out, const Effect& effect)
{
    out += "{\"id\": ";
    AppendString(out, effect.id);
    out += ", \"type\": ";
    AppendString(out, effect.type == EffectType::Particles ? "particles"
                                                           : "lines");
    if (!effect.parent.empty())
    {
        out += ", \"parent\": ";
        AppendString(out, effect.parent);
    }
    out += ", \"start\": ";
    out += Number(effect.start);
    out += ", \"end\": ";
    out += Number(effect.end);
    if (effect.type == EffectType::Particles)
    {
        const ParticleEffect& particles = effect.particles;
        out += ", \"kind\": ";
        AppendString(out, particles.kind);
        out += ", \"emitter\": ";
        switch (particles.shape)
        {
        case EmitterShape::Point:
            AppendString(out, "point");
            break;
        case EmitterShape::Box:
            AppendString(out, "box");
            break;
        case EmitterShape::Sphere:
            AppendString(out, "sphere");
            break;
        }
        out += ", \"center\": ";
        AppendVec3(out, particles.center);
        out += ", \"size\": ";
        AppendVec3(out, particles.size);
        out += ", \"radius\": ";
        out += Number(particles.radius);
        out += ", \"count\": ";
        out += std::to_string(particles.count);
        out += ", \"lifetime\": ";
        out += Number(particles.lifetime);
        out += ", \"speed\": ";
        out += Number(particles.speed);
        out += ", \"spread\": ";
        out += Number(particles.spread);
        out += ", \"direction\": ";
        AppendVec3(out, particles.direction);
        out += ", \"gravity\": ";
        AppendVec3(out, particles.gravity);
        out += ", \"drag\": ";
        out += Number(particles.drag);
        // Always emitted: the parser derives kind defaults for missing keys,
        // so an omitted value would grow on the next round-trip.
        out += ", \"turbulence\": ";
        out += Number(particles.turbulence);
        out += ", \"size_start\": ";
        out += Number(particles.sizeStart);
        out += ", \"size_end\": ";
        out += Number(particles.sizeEnd);
        out += ", \"color\": ";
        AppendColor(out, particles.colorStart);
        out += ", \"color_end\": ";
        AppendColor(out, particles.colorEnd);
        out += ", \"alpha\": ";
        out += Number(particles.alpha);
        out += ", \"cell\": ";
        out += std::to_string(particles.cell);
        out += ", \"seed\": ";
        out += std::to_string(particles.seed);
    }
    else
    {
        const LineEffect& lines = effect.lines;
        out += ", \"style\": ";
        AppendString(out, lines.style);
        out += ", \"points\": [";
        for (std::size_t i = 0; i < lines.points.size(); ++i)
        {
            if (i != 0)
            {
                out += ", ";
            }
            AppendVec3(out, lines.points[i]);
        }
        out += "], \"color\": ";
        AppendColor(out, lines.color);
        out += ", \"width\": ";
        out += Number(lines.width);
        out += ", \"glow\": ";
        out += Number(lines.glow);
        // Always emitted for the same round-trip reason: style supplies the
        // default only when the key is absent.
        out += ", \"alpha\": ";
        out += Number(lines.alpha);
        out += ", \"dash\": ";
        out += Number(lines.dash);
        out += lines.arrow ? ", \"arrow\": true" : ", \"arrow\": false";
        out += lines.closed ? ", \"closed\": true" : ", \"closed\": false";
        out += ", \"flow_speed\": ";
        out += Number(lines.flowSpeed);
        out += ", \"flow_period\": ";
        out += Number(lines.flowPeriod);
    }
    out.push_back('}');
}

} // namespace

std::string SerializeDocument(const Document& document)
{
    std::string out;
    out.reserve(8192);
    out += "{\n  \"schema\": \"";
    out += kSchemaName;
    out += "\",\n  \"version\": \"";
    out += kSchemaVersion;
    out += "\",\n";

    out += "  \"scene\": {\"id\": ";
    AppendString(out, document.scene.id);
    out += ", \"title\": ";
    AppendString(out, document.scene.title);
    out += ", \"domain\": ";
    AppendString(out, document.scene.domain);
    out += ", \"duration\": ";
    out += Number(document.scene.duration);
    if (document.scene.loop)
    {
        out += ", \"loop\": true";
    }
    out += "},\n";

    out += "  \"environment\": {\"background\": ";
    if (document.environment.backdrop.enabled)
    {
        AppendBackdrop(out, document.environment.backdrop);
    }
    else
    {
        AppendString(out, document.environment.background);
    }
    out += ", \"world_scale\": ";
    AppendString(out, document.environment.worldScale);
    out += ", \"up_axis\": ";
    AppendString(out, document.environment.upAxis);
    out += ", \"forward_axis\": ";
    AppendString(out, document.environment.forwardAxis);
    out += ", \"gravity\": ";
    AppendVec3(out, document.environment.gravity);
    out += "},\n";

    out += "  \"visual_style\": {\"mode\": ";
    AppendString(out, document.style.mode);
    out += ", \"preset\": ";
    AppendString(out, document.style.preset);
    out += ", \"primary_color\": ";
    AppendColor(out, document.style.primaryColor);
    out += ", \"secondary_color\": ";
    AppendColor(out, document.style.secondaryColor);
    out += ", \"accent_color\": ";
    AppendColor(out, document.style.accentColor);
    out += ", \"line_width\": ";
    out += Number(document.style.lineWidth);
    out += ", \"glow_intensity\": ";
    out += Number(document.style.glowIntensity);
    out += ", \"surface_opacity\": ";
    out += Number(document.style.surfaceOpacity);
    out += ", \"bloom\": ";
    out += Number(document.style.bloomStrength);
    out += ", \"exposure\": ";
    out += Number(document.style.exposure);
    out += ", \"dof\": ";
    out += Number(document.style.dofStrength);
    out += ", \"show_surface_fill\": ";
    out += document.style.showSurfaceFill ? "true" : "false";
    out += ", \"show_textures\": ";
    out += document.style.showTextures ? "true" : "false";
    out += ", \"show_material_shading\": ";
    out += document.style.showMaterialShading ? "true" : "false";
    out += "},\n";

    if (document.lighting.enabled)
    {
        out += "  \"lighting\": {\"key_direction\": ";
        AppendVec3(out, document.lighting.keyDirection);
        out += ", \"key_color\": ";
        AppendColor(out, document.lighting.keyColor);
        out += ", \"intensity\": ";
        out += Number(document.lighting.intensity);
        out += ", \"ambient\": ";
        out += Number(document.lighting.ambient);
        out += ", \"fill\": ";
        out += Number(document.lighting.fill);
        out += "},\n";
    }

    out += "  \"camera\": {\"projection\": ";
    AppendString(out, document.camera.projection);
    out += ", \"fov_degrees\": ";
    out += Number(document.camera.fovDegrees);
    out += ", \"ortho_height\": ";
    out += Number(document.camera.orthoHeight);
    out += ", \"near\": ";
    out += Number(document.camera.nearPlane);
    out += ", \"far\": ";
    out += Number(document.camera.farPlane);
    out += ", \"auto_frame\": ";
    out += document.camera.autoFrame ? "true" : "false";
    out += ", \"frame_margin\": ";
    out += Number(document.camera.frameMargin);
    out += ", \"shots\": [";
    for (std::size_t i = 0; i < document.camera.shots.size(); ++i)
    {
        if (i != 0)
        {
            out += ", ";
        }
        AppendShot(out, document.camera.shots[i]);
    }
    out += "]},\n";

    out += "  \"objects\": [";
    for (std::size_t i = 0; i < document.objects.size(); ++i)
    {
        if (i != 0)
        {
            out += ", ";
        }
        AppendObject(out, document.objects[i]);
    }
    out += "],\n";

    out += "  \"animations\": [";
    for (std::size_t i = 0; i < document.animations.size(); ++i)
    {
        if (i != 0)
        {
            out += ", ";
        }
        AppendAnimation(out, document.animations[i]);
    }
    out += "],\n";

    out += "  \"annotations\": [";
    for (std::size_t i = 0; i < document.annotations.size(); ++i)
    {
        if (i != 0)
        {
            out += ", ";
        }
        AppendAnnotation(out, document.annotations[i]);
    }
    out += "],\n";

    out += "  \"effects\": [";
    for (std::size_t i = 0; i < document.effects.size(); ++i)
    {
        if (i != 0)
        {
            out += ", ";
        }
        AppendEffect(out, document.effects[i]);
    }
    out += "],\n";

    out += "  \"timeline\": [";
    for (std::size_t i = 0; i < document.timeline.size(); ++i)
    {
        if (i != 0)
        {
            out += ", ";
        }
        AppendTimelineEvent(out, document.timeline[i]);
    }
    out += "]\n}\n";

    return out;
}

} // namespace klina::khse
