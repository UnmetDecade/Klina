#include "frontend/khse/KhseDocument.h"

#include "frontend/scene/SceneJson.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace klina::khse
{

const char* CodeName(Code code)
{
    switch (code)
    {
    case Code::Ok:
        return "ok";
    case Code::MalformedJson:
        return "malformed_json";
    case Code::MissingField:
        return "missing_field";
    case Code::WrongType:
        return "wrong_type";
    case Code::UnknownField:
        return "unknown_field";
    case Code::UnsupportedSchema:
        return "unsupported_schema";
    case Code::UnsupportedVersion:
        return "unsupported_version";
    case Code::InvalidValue:
        return "invalid_value";
    case Code::DuplicateId:
        return "duplicate_id";
    case Code::UnknownReference:
        return "unknown_reference";
    case Code::HierarchyCycle:
        return "hierarchy_cycle";
    case Code::BudgetExceeded:
        return "budget_exceeded";
    case Code::InvalidColor:
        return "invalid_color";
    case Code::InvalidTimeRange:
        return "invalid_time_range";
    case Code::EmptyScene:
        return "empty_scene";
    case Code::UnsupportedStyle:
        return "unsupported_style";
    case Code::UnsupportedAxis:
        return "unsupported_axis";
    case Code::LowContrast:
        return "low_contrast";
    case Code::StaticScene:
        return "static_scene";
    case Code::ShortMotion:
        return "short_motion";
    case Code::FloatingAnchor:
        return "floating_anchor";
    case Code::UnlinkedLabel:
        return "unlinked_label";
    }
    return "unknown";
}

bool ValidationResult::Has(Code code) const
{
    for (const Diagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.code == code)
        {
            return true;
        }
    }
    return false;
}

namespace
{

namespace json = ::klina::scene::json;
using json::Value;

constexpr std::size_t kMaxDiagnostics = 32;
constexpr int kMaxHierarchyDepth = 256;

bool IsFinite(double value)
{
    return std::isfinite(value);
}

bool Has(const Value& object, const char* key)
{
    return json::Find(object, key) != nullptr;
}

bool IsIdentifierText(const std::string& text)
{
    if (text.empty() || text.size() > kMaxIdBytes)
    {
        return false;
    }
    for (char c : text)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'
            || c == '/';
        if (!ok)
        {
            return false;
        }
    }
    return true;
}

// Domain ids are dot-separated lower snake: "aerodynamics.aircraft_takeoff".
bool IsDomainText(const std::string& text)
{
    if (text.empty() || text.size() > kMaxIdBytes)
    {
        return false;
    }
    for (char c : text)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '_' || c == '.';
        if (!ok)
        {
            return false;
        }
    }
    return true;
}

bool IsUtf8(const std::string& text)
{
    return json::DecodeUtf8(text).invalidSequences == 0;
}

bool ParseColor(const std::string& text, unsigned int& out)
{
    if (text.size() != 7u || text[0] != '#')
    {
        return false;
    }
    unsigned int value = 0;
    for (std::size_t i = 1; i < text.size(); ++i)
    {
        const char c = text[i];
        unsigned int digit = 0;
        if (c >= '0' && c <= '9')
        {
            digit = static_cast<unsigned int>(c - '0');
        }
        else if (c >= 'a' && c <= 'f')
        {
            digit = static_cast<unsigned int>(c - 'a' + 10);
        }
        else if (c >= 'A' && c <= 'F')
        {
            digit = static_cast<unsigned int>(c - 'A' + 10);
        }
        else
        {
            return false;
        }
        value = (value << 4u) | digit;
    }
    out = value;
    return true;
}

bool IsBackdropMode(const std::string& mode)
{
    return mode == "solid" || mode == "gradient" || mode == "starfield"
        || mode == "nebula" || mode == "atmosphere" || mode == "grid"
        || mode == "noise" || mode == "minimal";
}

bool ReadAppearanceMode(const std::string& text, AppearanceMode& out)
{
    if (text == "wireframe") { out = AppearanceMode::Wireframe; }
    else if (text == "wireframe_with_glow") { out = AppearanceMode::WireframeGlow; }
    else if (text == "transparent_surface") { out = AppearanceMode::TransparentSurface; }
    else if (text == "surface_with_edges") { out = AppearanceMode::SurfaceWithEdges; }
    else if (text == "solid_visualization") { out = AppearanceMode::Solid; }
    else if (text == "particle_representation") { out = AppearanceMode::ParticleRepresentation; }
    else if (text == "hybrid") { out = AppearanceMode::Hybrid; }
    else { return false; }
    return true;
}

bool IsParticleKind(const std::string& text)
{
    return text == "ambient_dust" || text == "star_particles"
        || text == "energy_particles" || text == "flow_particles"
        || text == "exhaust_particles" || text == "spark_particles"
        || text == "impact_particles" || text == "micro_particles"
        || text == "trail_particles" || text == "field_particles";
}

bool IsLineStyle(const std::string& text)
{
    return text == "silhouette" || text == "structural" || text == "technical"
        || text == "motion_path" || text == "force_vector"
        || text == "flow_line" || text == "connection" || text == "scan_line"
        || text == "beam" || text == "leader";
}

bool IsAnnotationType(const std::string& text)
{
    return text == "scene_title" || text == "object_label"
        || text == "component_label" || text == "physical_label"
        || text == "data_label" || text == "phase_label"
        || text == "annotation_note";
}

bool IsAnnotationPlacement(const std::string& text)
{
    return text == "world_anchored" || text == "fixed_screen"
        || text == "screen_anchored_with_leader" || text == "world_billboard";
}

bool IsAnnotationLeader(const std::string& text)
{
    return text == "none" || text == "straight" || text == "elbow"
        || text == "curve";
}

bool IsVisualPreset(const std::string& text)
{
    return text == "custom" || text == "cinematic_technical"
        || text == "deep_space" || text == "scientific_visualization"
        || text == "energy_flow" || text == "minimal_holographic"
        || text == "organic_micro";
}

// Palette defaults for the documented art directions. They seed only fields
// the document left out, so a preset can never silently override an authored
// colour.
// The presets seed a scene-wide art direction for scenes without semantic
// colour needs. Per-object colour still wins wherever a part must be told
// apart by identity or state.
void ApplyPresetPalette(const std::string& preset, VisualStyle& style)
{
    if (preset == "cinematic_technical")
    {
        style.primaryColor = 0xC9D4E8;
        style.secondaryColor = 0x5E6C7C;
        style.accentColor = 0xFFB347;
        style.glowIntensity = 0.28f;
        style.surfaceOpacity = 0.32f;
        style.bloomStrength = 1.1f;
    }
    else if (preset == "deep_space")
    {
        style.primaryColor = 0x9BAEFF;
        style.secondaryColor = 0x3A2E5A;
        style.accentColor = 0xFFD27A;
        style.glowIntensity = 0.30f;
        style.surfaceOpacity = 0.18f;
        style.bloomStrength = 1.2f;
    }
    else if (preset == "scientific_visualization")
    {
        style.primaryColor = 0x6FE3C9;
        style.secondaryColor = 0x2C6E8F;
        style.accentColor = 0xFFE066;
        style.glowIntensity = 0.24f;
        style.surfaceOpacity = 0.22f;
        style.bloomStrength = 0.9f;
    }
    else if (preset == "energy_flow")
    {
        style.primaryColor = 0x7AF7FF;
        style.secondaryColor = 0x2B4CFF;
        style.accentColor = 0xFF7AF2;
        style.glowIntensity = 0.35f;
        style.surfaceOpacity = 0.20f;
        style.bloomStrength = 1.3f;
    }
    else if (preset == "minimal_holographic")
    {
        style.primaryColor = 0x39D8FF;
        style.secondaryColor = 0x1688B8;
        style.accentColor = 0xB7F3FF;
        style.glowIntensity = 0.22f;
        style.surfaceOpacity = 0.16f;
        style.bloomStrength = 0.8f;
    }
    else if (preset == "organic_micro")
    {
        style.primaryColor = 0x9BE8A8;
        style.secondaryColor = 0x2E6B4F;
        style.accentColor = 0xFFD9A0;
        style.glowIntensity = 0.26f;
        style.surfaceOpacity = 0.30f;
        style.bloomStrength = 1.0f;
    }
}

void ApplyPresetBackdrop(const std::string& preset, Backdrop& back)
{
    back.enabled = true;
    if (preset == "cinematic_technical")
    {
        back.mode = "atmosphere";
        back.topColor = 0x07101C;
        back.bottomColor = 0x261C18;
        back.glowColor = 0xFF9A55;
        back.glowX = 0.52f;
        back.glowY = 0.62f;
        back.glowSize = 0.55f;
        back.glowStrength = 0.10f;
        back.stars = 0.04f;
        back.nebula = 0.04f;
        back.vignette = 0.48f;
        back.haze = 0.22f;
        back.parallax = 0.15f;
    }
    else if (preset == "deep_space")
    {
        back.mode = "nebula";
        back.topColor = 0x04030C;
        back.bottomColor = 0x0E0718;
        back.glowColor = 0x7A5CFF;
        back.glowX = 0.5f;
        back.glowY = 0.52f;
        back.glowSize = 0.5f;
        back.glowStrength = 0.06f;
        back.stars = 0.30f;
        back.nebula = 0.35f;
        back.vignette = 0.5f;
        back.parallax = 0.35f;
    }
    else if (preset == "scientific_visualization")
    {
        back.mode = "gradient";
        back.topColor = 0x04100E;
        back.bottomColor = 0x0A1E24;
        back.glowColor = 0x1FA3A0;
        back.glowSize = 0.6f;
        back.glowStrength = 0.05f;
        back.stars = 0.04f;
        back.nebula = 0.06f;
        back.vignette = 0.45f;
    }
    else if (preset == "energy_flow")
    {
        back.mode = "noise";
        back.topColor = 0x05030F;
        back.bottomColor = 0x120A24;
        back.glowColor = 0x7B4CFF;
        back.glowSize = 0.55f;
        back.glowStrength = 0.12f;
        back.stars = 0.06f;
        back.nebula = 0.16f;
        back.vignette = 0.5f;
        back.parallax = 0.5f;
    }
    else if (preset == "minimal_holographic")
    {
        back.mode = "minimal";
        back.topColor = 0x000000;
        back.bottomColor = 0x03060A;
        back.glowColor = 0x1E5F86;
        back.glowSize = 0.7f;
        back.glowStrength = 0.03f;
        back.stars = 0.0f;
        back.nebula = 0.0f;
        back.vignette = 0.42f;
    }
    else if (preset == "organic_micro")
    {
        back.mode = "gradient";
        back.topColor = 0x04120C;
        back.bottomColor = 0x0E1E14;
        back.glowColor = 0x3FBF7F;
        back.glowSize = 0.6f;
        back.glowStrength = 0.08f;
        back.stars = 0.02f;
        back.nebula = 0.10f;
        back.vignette = 0.5f;
    }
}

class Validator
{
public:
    Validator(Document& out, const ValidateOptions& options)
        : out_(out)
        , options_(options)
    {
    }

    ValidationResult Run(const Value& root)
    {
        if (root.type != Value::Type::Object)
        {
            Fail(Code::WrongType, "/", "root must be an object");
            return Finish();
        }

        const std::size_t before = diagnostics_.size();
        CheckKeys(root, "/",
                  {"schema", "version", "scene", "environment", "visual_style",
                   "lighting", "camera", "objects", "animations", "annotations",
                   "effects", "timeline"});

        std::string schema;
        if (GetString(root, "/", "schema", schema, true, 64u, false))
        {
            if (schema != kSchemaName)
            {
                Fail(Code::UnsupportedSchema, "/schema",
                     "expected \"" + std::string(kSchemaName) + "\"");
            }
        }
        std::string version;
        if (GetString(root, "/", "version", version, true, 32u, false))
        {
            if (version != kSchemaVersion)
            {
                Fail(Code::UnsupportedVersion, "/version",
                     "expected \"" + std::string(kSchemaVersion) + "\"");
            }
        }

        const Value* scene = json::Find(root, "scene");
        if (scene == nullptr)
        {
            Fail(Code::MissingField, "/scene", "missing scene");
        }
        else
        {
            ParseScene(*scene);
        }

        const Value* environment = json::Find(root, "environment");
        if (environment != nullptr)
        {
            ParseEnvironment(*environment);
        }

        const Value* style = json::Find(root, "visual_style");
        if (style != nullptr)
        {
            ParseStyle(*style);
        }

        const Value* lighting = json::Find(root, "lighting");
        if (lighting != nullptr)
        {
            ParseLighting(*lighting);
        }

        const Value* camera = json::Find(root, "camera");
        if (camera == nullptr)
        {
            Fail(Code::MissingField, "/camera", "missing camera");
        }
        else
        {
            ParseCamera(*camera);
        }

        const Value* objects = json::Find(root, "objects");
        if (objects == nullptr)
        {
            Fail(Code::MissingField, "/objects", "missing objects");
        }
        else
        {
            ParseObjects(*objects);
        }

        const Value* animations = json::Find(root, "animations");
        if (animations != nullptr)
        {
            ParseAnimations(*animations);
        }

        const Value* annotations = json::Find(root, "annotations");
        if (annotations != nullptr)
        {
            ParseAnnotations(*annotations);
        }

        const Value* effects = json::Find(root, "effects");
        if (effects != nullptr)
        {
            ParseEffects(*effects);
        }

        const Value* timeline = json::Find(root, "timeline");
        if (timeline != nullptr)
        {
            ParseTimeline(*timeline);
        }

        ResolveReferences();
        if (diagnostics_.size() == before && !HasCode(Code::EmptyScene))
        {
            CheckVisibleGeometry();
        }
        return Finish();
    }

private:
    // --- diagnostics -------------------------------------------------------
    bool Fail(Code code, std::string path, std::string message)
    {
        if (diagnostics_.size() < kMaxDiagnostics)
        {
            Diagnostic diagnostic;
            diagnostic.code = code;
            diagnostic.path = std::move(path);
            diagnostic.message = std::move(message);
            diagnostics_.push_back(std::move(diagnostic));
        }
        return false;
    }

    bool HasCode(Code code) const
    {
        for (const Diagnostic& diagnostic : diagnostics_)
        {
            if (diagnostic.code == code)
            {
                return true;
            }
        }
        return false;
    }

    ValidationResult Finish()
    {
        ValidationResult result;
        result.diagnostics = std::move(diagnostics_);
        result.ok = result.diagnostics.empty();
        return result;
    }

    static std::string Child(const std::string& path, const char* key)
    {
        return path + "/" + key;
    }

    // --- structural helpers ------------------------------------------------
    bool CheckKeys(const Value& object,
                   const std::string& path,
                   std::initializer_list<const char*> allowed)
    {
        if (object.type != Value::Type::Object)
        {
            return Fail(Code::WrongType, path, "expected object");
        }
        std::set<std::string> seen;
        bool ok = true;
        for (const auto& member : object.members)
        {
            if (!seen.insert(member.first).second)
            {
                ok = Fail(Code::InvalidValue, Child(path, member.first.c_str()),
                          "duplicate key");
                continue;
            }
            bool known = false;
            for (const char* key : allowed)
            {
                if (member.first == key)
                {
                    known = true;
                    break;
                }
            }
            if (!known)
            {
                ok = Fail(Code::UnknownField,
                          Child(path, member.first.c_str()), "unknown field");
            }
        }
        return ok;
    }

    bool GetString(const Value& object,
                   const std::string& path,
                   const char* key,
                   std::string& out,
                   bool required,
                   std::size_t maxBytes,
                   bool identifier,
                   bool utf8 = false)
    {
        const Value* value = json::Find(object, key);
        if (value == nullptr)
        {
            if (required)
            {
                return Fail(Code::MissingField, Child(path, key), "missing");
            }
            return true;
        }
        if (value->type != Value::Type::String)
        {
            return Fail(Code::WrongType, Child(path, key),
                        "expected string");
        }
        if (value->text.size() > maxBytes)
        {
            return Fail(Code::InvalidValue, Child(path, key),
                        "string exceeds " + std::to_string(maxBytes) + " bytes");
        }
        if (identifier && !IsIdentifierText(value->text))
        {
            return Fail(Code::InvalidValue, Child(path, key),
                        "id must be 1..128 chars of A-Za-z0-9_.-/");
        }
        if (utf8 && !IsUtf8(value->text))
        {
            return Fail(Code::InvalidValue, Child(path, key),
                        "invalid UTF-8");
        }
        out = value->text;
        return true;
    }

    bool GetNumber(const Value& object,
                   const std::string& path,
                   const char* key,
                   double& out,
                   bool required,
                   double minValue,
                   double maxValue)
    {
        const Value* value = json::Find(object, key);
        if (value == nullptr)
        {
            if (required)
            {
                return Fail(Code::MissingField, Child(path, key), "missing");
            }
            return true;
        }
        if (value->type != Value::Type::Number)
        {
            return Fail(Code::WrongType, Child(path, key),
                        "expected number");
        }
        if (!IsFinite(value->number) || value->number < minValue
            || value->number > maxValue)
        {
            return Fail(Code::InvalidValue, Child(path, key),
                        "number out of range");
        }
        out = value->number;
        return true;
    }

    bool GetBool(const Value& object,
                 const std::string& path,
                 const char* key,
                 bool& out,
                 bool required)
    {
        const Value* value = json::Find(object, key);
        if (value == nullptr)
        {
            if (required)
            {
                return Fail(Code::MissingField, Child(path, key), "missing");
            }
            return true;
        }
        if (value->type != Value::Type::Bool)
        {
            return Fail(Code::WrongType, Child(path, key), "expected bool");
        }
        out = value->boolean;
        return true;
    }

    bool GetVec3(const Value& object,
                 const std::string& path,
                 const char* key,
                 Vec3& out,
                 bool required)
    {
        const Value* value = json::Find(object, key);
        if (value == nullptr)
        {
            if (required)
            {
                return Fail(Code::MissingField, Child(path, key), "missing");
            }
            return true;
        }
        if (value->type != Value::Type::Array || value->elements.size() != 3u)
        {
            return Fail(Code::WrongType, Child(path, key),
                        "expected [x, y, z]");
        }
        float components[3];
        for (std::size_t i = 0; i < 3; ++i)
        {
            const Value& element = value->elements[i];
            if (element.type != Value::Type::Number
                || !IsFinite(element.number))
            {
                return Fail(Code::WrongType, Child(path, key),
                            "vector component must be a finite number");
            }
            components[i] = static_cast<float>(element.number);
        }
        out = Vec3{components[0], components[1], components[2]};
        return true;
    }

    bool GetColor(const Value& object,
                  const std::string& path,
                  const char* key,
                  unsigned int& out,
                  bool required)
    {
        const Value* value = json::Find(object, key);
        if (value == nullptr)
        {
            if (required)
            {
                return Fail(Code::MissingField, Child(path, key), "missing");
            }
            return true;
        }
        if (value->type != Value::Type::String)
        {
            return Fail(Code::WrongType, Child(path, key),
                        "expected \"#RRGGBB\"");
        }
        unsigned int parsed = 0;
        if (!ParseColor(value->text, parsed))
        {
            return Fail(Code::InvalidColor, Child(path, key),
                        "expected \"#RRGGBB\"");
        }
        out = parsed;
        return true;
    }

    // --- sections ----------------------------------------------------------
    void ParseScene(const Value& value)
    {
        const std::string path = "/scene";
        CheckKeys(value, path, {"id", "title", "domain", "duration", "loop"});
        GetString(value, path, "id", out_.scene.id, true, kMaxIdBytes, true);
        GetString(value, path, "title", out_.scene.title, true, 512u, false,
                  true);
        if (out_.scene.title.empty())
        {
            Fail(Code::InvalidValue, "/scene/title", "title must not be empty");
        }
        std::string domain;
        if (GetString(value, path, "domain", domain, true, kMaxIdBytes, false))
        {
            if (!IsDomainText(domain))
            {
                Fail(Code::InvalidValue, "/scene/domain",
                     "domain must be dot-separated lower snake");
            }
            out_.scene.domain = domain;
        }
        double duration = 0.0;
        if (GetNumber(value, path, "duration", duration, true, 0.1,
                      static_cast<double>(kMaxSceneSeconds)))
        {
            out_.scene.duration = static_cast<float>(duration);
        }
        GetBool(value, path, "loop", out_.scene.loop, false);
    }

    void ParseEnvironment(const Value& value)
    {
        const std::string path = "/environment";
        CheckKeys(value, path,
                  {"background", "world_scale", "up_axis", "forward_axis",
                   "gravity"});
        const Value* background = json::Find(value, "background");
        backgroundExplicit_ = background != nullptr;
        if (background != nullptr)
        {
            if (background->type == Value::Type::String)
            {
                const std::string& name = background->text;
                if (name != "black" && name != "deep_blue")
                {
                    Fail(Code::InvalidValue, "/environment/background",
                         "expected black, deep_blue or a backdrop object");
                }
                out_.environment.background = name;
            }
            else if (background->type == Value::Type::Object)
            {
                ParseBackdrop(*background, "/environment/background");
            }
            else
            {
                Fail(Code::WrongType, "/environment/background",
                     "expected a string or a backdrop object");
            }
        }
        std::string scale = out_.environment.worldScale;
        if (GetString(value, path, "world_scale", scale, false, 32u, false))
        {
            if (scale != "meter")
            {
                Fail(Code::InvalidValue, "/environment/world_scale",
                     "schema 1.0 supports only meter");
            }
            out_.environment.worldScale = scale;
        }
        std::string up = out_.environment.upAxis;
        if (GetString(value, path, "up_axis", up, false, 16u, false))
        {
            if (up != "Y")
            {
                Fail(Code::UnsupportedAxis, "/environment/up_axis",
                     "schema 1.0 supports only Y up");
            }
            out_.environment.upAxis = up;
        }
        std::string forward = out_.environment.forwardAxis;
        if (GetString(value, path, "forward_axis", forward, false, 16u, false))
        {
            if (forward != "-Z")
            {
                Fail(Code::UnsupportedAxis, "/environment/forward_axis",
                     "schema 1.0 supports only -Z forward");
            }
            out_.environment.forwardAxis = forward;
        }
        GetVec3(value, path, "gravity", out_.environment.gravity, false);
    }

    void ParseLighting(const Value& value)
    {
        const std::string path = "/lighting";
        CheckKeys(value, path,
                  {"key_direction", "key_color", "intensity", "ambient",
                   "fill"});
        Lighting& light = out_.lighting;
        light.enabled = true;
        GetVec3(value, path, "key_direction", light.keyDirection, false);
        const float length = std::sqrt(
            light.keyDirection.x * light.keyDirection.x
            + light.keyDirection.y * light.keyDirection.y
            + light.keyDirection.z * light.keyDirection.z);
        if (length < 1.0e-4f)
        {
            Fail(Code::InvalidValue, "/lighting/key_direction",
                 "direction must not be zero");
            light.keyDirection = Vec3{-0.52f, 0.74f, 0.42f};
        }
        else
        {
            light.keyDirection = Vec3{
                light.keyDirection.x / length,
                light.keyDirection.y / length,
                light.keyDirection.z / length};
        }
        GetColor(value, path, "key_color", light.keyColor, false);
        double number = light.intensity;
        if (GetNumber(value, path, "intensity", number, false, 0.2, 2.0))
        {
            light.intensity = static_cast<float>(number);
        }
        number = light.ambient;
        if (GetNumber(value, path, "ambient", number, false, 0.0, 2.0))
        {
            light.ambient = static_cast<float>(number);
        }
        number = light.fill;
        if (GetNumber(value, path, "fill", number, false, 0.0, 2.0))
        {
            light.fill = static_cast<float>(number);
        }
    }

    void ParseBackdrop(const Value& value, const std::string& path)
    {
        CheckKeys(value, path,
                  {"mode", "top_color", "bottom_color", "glow_color",
                   "glow_x", "glow_y", "glow_size", "glow_strength", "stars",
                   "nebula", "vignette", "parallax", "grid", "haze"});
        Backdrop& back = out_.environment.backdrop;
        back.enabled = true;
        GetString(value, path, "mode", back.mode, false, 32u, false);
        if (!IsBackdropMode(back.mode))
        {
            Fail(Code::InvalidValue, Child(path, "mode"),
                 "expected solid, gradient, starfield, nebula, atmosphere, "
                 "grid, noise or minimal");
        }
        GetColor(value, path, "top_color", back.topColor, false);
        back.bottomColor = back.topColor;
        GetColor(value, path, "bottom_color", back.bottomColor, false);
        GetColor(value, path, "glow_color", back.glowColor, false);
        double glowX = back.glowX;
        double glowY = back.glowY;
        double glowSize = back.glowSize;
        double glowStrength = back.glowStrength;
        double stars = back.stars;
        double nebula = back.nebula;
        double vignette = back.vignette;
        double parallax = back.parallax;
        double grid = back.grid;
        double haze = back.haze;
        GetNumber(value, path, "glow_x", glowX, false, 0.0, 1.0);
        GetNumber(value, path, "glow_y", glowY, false, 0.0, 1.0);
        GetNumber(value, path, "glow_size", glowSize, false, 0.01, 2.0);
        GetNumber(value, path, "glow_strength", glowStrength, false, 0.0, 3.0);
        GetNumber(value, path, "stars", stars, false, 0.0, 1.0);
        GetNumber(value, path, "nebula", nebula, false, 0.0, 1.0);
        GetNumber(value, path, "vignette", vignette, false, 0.0, 1.0);
        GetNumber(value, path, "parallax", parallax, false, 0.0, 2.0);
        GetNumber(value, path, "grid", grid, false, 0.0, 1.0);
        GetNumber(value, path, "haze", haze, false, 0.0, 1.0);
        back.glowX = static_cast<float>(glowX);
        back.glowY = static_cast<float>(glowY);
        back.glowSize = static_cast<float>(glowSize);
        back.glowStrength = static_cast<float>(glowStrength);
        back.stars = static_cast<float>(stars);
        back.nebula = static_cast<float>(nebula);
        back.vignette = static_cast<float>(vignette);
        back.parallax = static_cast<float>(parallax);
        back.grid = static_cast<float>(grid);
        back.haze = static_cast<float>(haze);
    }

    void ParseStyle(const Value& value)
    {
        const std::string path = "/visual_style";
        CheckKeys(value, path,
                  {"mode", "preset", "primary_color", "secondary_color",
                   "accent_color", "line_width", "glow_intensity",
                   "surface_opacity", "bloom", "exposure", "dof",
                   "show_surface_fill", "show_textures",
                   "show_material_shading"});
        std::string mode = out_.style.mode;
        if (GetString(value, path, "mode", mode, false, 64u, false))
        {
            if (mode != "holographic_wireframe")
            {
                Fail(Code::UnsupportedStyle, "/visual_style/mode",
                     "use holographic_wireframe plus a preset");
            }
            out_.style.mode = mode;
        }

        // A preset seeds the fields the document did not spell out. Read it
        // first, then let every explicit key overwrite its seed.
        std::string preset = out_.style.preset;
        if (GetString(value, path, "preset", preset, false, 48u, false))
        {
            if (!IsVisualPreset(preset))
            {
                Fail(Code::InvalidValue, Child(path, "preset"),
                     "unknown visual preset \"" + preset + "\"");
                preset = "custom";
            }
            out_.style.preset = preset;
            ApplyPresetPalette(preset, out_.style);
            if (preset != "custom" && !backgroundExplicit_)
            {
                ApplyPresetBackdrop(preset, out_.environment.backdrop);
            }
        }

        GetColor(value, path, "primary_color", out_.style.primaryColor, false);
        GetColor(value, path, "secondary_color", out_.style.secondaryColor,
                 false);
        GetColor(value, path, "accent_color", out_.style.accentColor, false);
        double lineWidth = out_.style.lineWidth;
        if (GetNumber(value, path, "line_width", lineWidth, false, 0.4, 4.0))
        {
            out_.style.lineWidth = static_cast<float>(lineWidth);
        }
        double glow = out_.style.glowIntensity;
        if (GetNumber(value, path, "glow_intensity", glow, false, 0.0, 1.0))
        {
            out_.style.glowIntensity = static_cast<float>(glow);
        }
        double surfaceOpacity = out_.style.surfaceOpacity;
        if (GetNumber(value, path, "surface_opacity", surfaceOpacity, false,
                      0.05, 0.95))
        {
            out_.style.surfaceOpacity = static_cast<float>(surfaceOpacity);
        }
        double bloom = out_.style.bloomStrength;
        if (GetNumber(value, path, "bloom", bloom, false, 0.0, 2.0))
        {
            out_.style.bloomStrength = static_cast<float>(bloom);
        }
        double exposure = out_.style.exposure;
        if (GetNumber(value, path, "exposure", exposure, false, 0.25, 4.0))
        {
            out_.style.exposure = static_cast<float>(exposure);
        }
        double dof = out_.style.dofStrength;
        if (GetNumber(value, path, "dof", dof, false, 0.0, 2.0))
        {
            out_.style.dofStrength = static_cast<float>(dof);
        }
        // The old hard rule (no fills/textures/shading) is retired: local
        // surface appearance is authored per object instead. The flags stay
        // in the schema for compatibility and simply select the legacy
        // line-only default when a document still sets them.
        bool fill = false;
        bool textures = false;
        bool shading = false;
        GetBool(value, path, "show_surface_fill", fill, false);
        GetBool(value, path, "show_textures", textures, false);
        GetBool(value, path, "show_material_shading", shading, false);
        out_.style.showSurfaceFill = fill;
        out_.style.showTextures = textures;
        out_.style.showMaterialShading = shading;
    }

    static bool ReadShotPreset(const std::string& text, ShotPreset& out)
    {
        if (text == "establishing")
        {
            out = ShotPreset::Establishing;
        }
        else if (text == "three_quarter")
        {
            out = ShotPreset::ThreeQuarter;
        }
        else if (text == "side_follow")
        {
            out = ShotPreset::SideFollow;
        }
        else if (text == "close_up")
        {
            out = ShotPreset::CloseUp;
        }
        else if (text == "orbit_detail")
        {
            out = ShotPreset::OrbitDetail;
        }
        else if (text == "cutaway")
        {
            out = ShotPreset::Cutaway;
        }
        else if (text == "top_down")
        {
            out = ShotPreset::TopDown;
        }
        else if (text == "custom")
        {
            out = ShotPreset::Custom;
        }
        else
        {
            return false;
        }
        return true;
    }

    static bool ReadEasing(const std::string& text, Easing& out)
    {
        if (text == "linear")
        {
            out = Easing::Linear;
        }
        else if (text == "ease_in")
        {
            out = Easing::EaseIn;
        }
        else if (text == "ease_out")
        {
            out = Easing::EaseOut;
        }
        else if (text == "ease_in_out")
        {
            out = Easing::EaseInOut;
        }
        else if (text == "step")
        {
            out = Easing::Step;
        }
        else
        {
            return false;
        }
        return true;
    }

    void ParseCamera(const Value& value)
    {
        const std::string path = "/camera";
        CheckKeys(value, path,
                  {"projection", "fov_degrees", "ortho_height", "near", "far",
                   "shots", "auto_frame", "frame_margin"});
        std::string projection = out_.camera.projection;
        if (GetString(value, path, "projection", projection, false, 32u, false))
        {
            if (projection != "perspective" && projection != "orthographic")
            {
                Fail(Code::InvalidValue, "/camera/projection",
                     "expected perspective or orthographic");
            }
            out_.camera.projection = projection;
        }
        double fov = out_.camera.fovDegrees;
        if (GetNumber(value, path, "fov_degrees", fov, false, 20.0, 100.0))
        {
            out_.camera.fovDegrees = static_cast<float>(fov);
        }
        double orthoHeight = out_.camera.orthoHeight;
        if (GetNumber(value, path, "ortho_height", orthoHeight, false, 0.05,
                      10000.0))
        {
            out_.camera.orthoHeight = static_cast<float>(orthoHeight);
        }
        double nearPlane = out_.camera.nearPlane;
        if (GetNumber(value, path, "near", nearPlane, false, 0.001, 1000.0))
        {
            out_.camera.nearPlane = static_cast<float>(nearPlane);
        }
        double farPlane = out_.camera.farPlane;
        if (GetNumber(value, path, "far", farPlane, false, 0.01, 100000.0))
        {
            out_.camera.farPlane = static_cast<float>(farPlane);
        }
        if (out_.camera.farPlane <= out_.camera.nearPlane)
        {
            Fail(Code::InvalidValue, "/camera/far",
                 "far must be greater than near");
        }
        GetBool(value, path, "auto_frame", out_.camera.autoFrame, false);
        double frameMargin = out_.camera.frameMargin;
        if (GetNumber(value, path, "frame_margin", frameMargin, false, 1.0,
                      2.5))
        {
            out_.camera.frameMargin = static_cast<float>(frameMargin);
        }

        const Value* shots = json::Find(value, "shots");
        if (shots == nullptr)
        {
            Fail(Code::MissingField, "/camera/shots", "missing shots");
            return;
        }
        if (shots->type != Value::Type::Array)
        {
            Fail(Code::WrongType, "/camera/shots", "expected array");
            return;
        }
        if (shots->elements.size() > kMaxCameraShots)
        {
            Fail(Code::BudgetExceeded, "/camera/shots",
                 "more than " + std::to_string(kMaxCameraShots) + " shots");
        }
        if (options_.requireCameraShot && shots->elements.empty())
        {
            Fail(Code::InvalidValue, "/camera/shots",
                 "at least one shot is required");
            return;
        }
        std::set<std::string> ids;
        for (std::size_t i = 0; i < shots->elements.size(); ++i)
        {
            if (i >= kMaxCameraShots)
            {
                break;
            }
            ParseShot(shots->elements[i], "/camera/shots/" + std::to_string(i),
                      ids);
        }
    }

    void ParseShot(const Value& value, const std::string& path,
                   std::set<std::string>& ids)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path,
                  {"id", "preset", "position", "target", "up", "start", "end",
                   "transition_seconds", "transition_easing"});
        CameraShot shot;
        if (GetString(value, path, "id", shot.id, true, kMaxIdBytes, true))
        {
            if (!ids.insert(shot.id).second)
            {
                Fail(Code::DuplicateId, Child(path, "id"),
                     "duplicate shot id \"" + shot.id + "\"");
            }
        }
        if (Has(value, "preset"))
        {
            std::string preset;
            if (GetString(value, path, "preset", preset, true, 32u, false)
                && !ReadShotPreset(preset, shot.preset))
            {
                Fail(Code::InvalidValue, Child(path, "preset"),
                     "unknown camera preset \"" + preset + "\"");
            }
        }
        GetVec3(value, path, "position", shot.position, true);
        GetVec3(value, path, "target", shot.target, true);
        GetVec3(value, path, "up", shot.up, false);
        double start = 0.0;
        double end = out_.scene.duration;
        if (GetNumber(value, path, "start", start, false, 0.0,
                      static_cast<double>(kMaxSceneSeconds)))
        {
            shot.start = static_cast<float>(start);
        }
        if (GetNumber(value, path, "end", end, false, 0.0,
                      static_cast<double>(kMaxSceneSeconds)))
        {
            shot.end = static_cast<float>(end);
        }
        if (!(shot.start < shot.end) || shot.end > out_.scene.duration + 1.0e-4f
            || shot.start >= out_.scene.duration)
        {
            Fail(Code::InvalidTimeRange, path,
                 "shot must satisfy 0 <= start < end <= scene.duration");
        }
        double transition = shot.transitionSeconds;
        if (GetNumber(value, path, "transition_seconds", transition, false, 0.0,
                      10.0))
        {
            shot.transitionSeconds = static_cast<float>(transition);
        }
        if (Has(value, "transition_easing"))
        {
            std::string easing;
            if (GetString(value, path, "transition_easing", easing, true, 32u,
                          false)
                && !ReadEasing(easing, shot.transitionEasing))
            {
                Fail(Code::InvalidValue, Child(path, "transition_easing"),
                     "unknown easing \"" + easing + "\"");
            }
        }
        out_.camera.shots.push_back(std::move(shot));
    }

    static bool ReadObjectType(const std::string& text, ObjectType& out)
    {
        if (text == "group")
        {
            out = ObjectType::Group;
        }
        else if (text == "mesh")
        {
            out = ObjectType::Mesh;
        }
        else if (text == "primitive")
        {
            out = ObjectType::Primitive;
        }
        else if (text == "joint")
        {
            out = ObjectType::Joint;
        }
        else if (text == "annotation_anchor")
        {
            out = ObjectType::AnnotationAnchor;
        }
        else
        {
            return false;
        }
        return true;
    }

    static bool ReadPrimitive(const std::string& text, PrimitiveKind& out)
    {
        if (text == "box")
        {
            out = PrimitiveKind::Box;
        }
        else if (text == "sphere")
        {
            out = PrimitiveKind::Sphere;
        }
        else if (text == "cylinder")
        {
            out = PrimitiveKind::Cylinder;
        }
        else if (text == "cone")
        {
            out = PrimitiveKind::Cone;
        }
        else if (text == "torus")
        {
            out = PrimitiveKind::Torus;
        }
        else if (text == "capsule")
        {
            out = PrimitiveKind::Capsule;
        }
        else
        {
            return false;
        }
        return true;
    }

    static bool ReadJointType(const std::string& text, JointType& out)
    {
        if (text == "revolute")
        {
            out = JointType::Revolute;
        }
        else if (text == "prismatic")
        {
            out = JointType::Prismatic;
        }
        else if (text == "fixed")
        {
            out = JointType::Fixed;
        }
        else
        {
            return false;
        }
        return true;
    }

    void ParseObjects(const Value& value)
    {
        if (value.type != Value::Type::Array)
        {
            Fail(Code::WrongType, "/objects", "expected array");
            return;
        }
        if (value.elements.empty())
        {
            Fail(Code::EmptyScene, "/objects", "no objects");
            return;
        }
        if (value.elements.size() > kMaxObjects)
        {
            Fail(Code::BudgetExceeded, "/objects",
                 "more than " + std::to_string(kMaxObjects) + " objects");
        }
        for (std::size_t i = 0; i < value.elements.size(); ++i)
        {
            if (i >= kMaxObjects)
            {
                break;
            }
            ParseObject(value.elements[i], "/objects/" + std::to_string(i));
        }
    }

    void ParseAppearance(const Value& value, const std::string& path,
                         Appearance& out)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path, {"mode", "opacity", "emissive", "glow"});
        if (Has(value, "mode"))
        {
            std::string mode;
            if (GetString(value, path, "mode", mode, false, 48u, false)
                && !ReadAppearanceMode(mode, out.mode))
            {
                Fail(Code::InvalidValue, Child(path, "mode"),
                     "expected wireframe, wireframe_with_glow, "
                     "transparent_surface, surface_with_edges, "
                     "solid_visualization, particle_representation or hybrid");
            }
        }
        double opacity = out.opacity;
        if (GetNumber(value, path, "opacity", opacity, false, 0.05, 1.0))
        {
            out.opacity = static_cast<float>(opacity);
        }
        double emissive = out.emissive;
        if (GetNumber(value, path, "emissive", emissive, false, 0.0, 2.0))
        {
            out.emissive = static_cast<float>(emissive);
        }
        double glow = out.glow;
        if (GetNumber(value, path, "glow", glow, false, 0.0, 2.0))
        {
            out.glow = static_cast<float>(glow);
        }
    }

    void ParseObject(const Value& value, const std::string& path)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path,
                  {"id", "type", "geometry", "parent", "transform", "visible",
                   "wireframe", "joint", "semantic_role", "semantic_type",
                   "name", "fidelity", "bounds", "metadata", "provenance",
                   "color", "appearance"});
        Object object;
        if (!GetString(value, path, "id", object.id, true, kMaxIdBytes, true))
        {
            return;
        }
        if (!seenObjectIds_.insert(object.id).second)
        {
            Fail(Code::DuplicateId, Child(path, "id"),
                 "duplicate object id \"" + object.id + "\"");
            return;
        }

        std::string type;
        if (!GetString(value, path, "type", type, true, 32u, false))
        {
            return;
        }
        if (!ReadObjectType(type, object.type))
        {
            Fail(Code::InvalidValue, Child(path, "type"),
                 "unknown object type \"" + type + "\"");
            return;
        }

        if (object.type == ObjectType::Mesh
            || object.type == ObjectType::Primitive)
        {
            const Value* geometry = json::Find(value, "geometry");
            if (geometry == nullptr)
            {
                Fail(Code::MissingField, Child(path, "geometry"),
                     "geometry is required for mesh/primitive objects");
            }
            else
            {
                ParseGeometry(*geometry, Child(path, "geometry"),
                              object.geometry, object.type);
            }
        }
        else if (object.type == ObjectType::Joint)
        {
            const Value* joint = json::Find(value, "joint");
            if (joint == nullptr)
            {
                Fail(Code::MissingField, Child(path, "joint"),
                     "joint is required for joint objects");
            }
            else
            {
                ParseJoint(*joint, Child(path, "joint"), object.joint);
            }
        }

        if (GetString(value, path, "parent", object.parent, false, kMaxIdBytes,
                      true))
        {
            // Resolution happens once every id is known.
        }
        const Value* transform = json::Find(value, "transform");
        if (transform != nullptr)
        {
            ParseTransform(*transform, Child(path, "transform"),
                           object.transform);
        }
        GetBool(value, path, "visible", object.visible, false);
        const Value* wire = json::Find(value, "wireframe");
        if (wire != nullptr)
        {
            ParseWire(*wire, Child(path, "wireframe"), object.wire);
        }
        GetString(value, path, "semantic_role", object.semanticRole, false, 64u,
                  false);
        std::string semanticType;
        if (GetString(value, path, "semantic_type", semanticType, false, 64u,
                      false) && !semanticType.empty())
        {
            if (!object.semanticRole.empty()
                && object.semanticRole != semanticType)
            {
                Fail(Code::InvalidValue, Child(path, "semantic_type"),
                     "semantic_type disagrees with semantic_role");
            }
            else
            {
                object.semanticRole = semanticType;
            }
        }
        GetString(value, path, "name", object.name, false, 128u, false);
        GetString(value, path, "fidelity", object.fidelity, false, 32u, false);
        const Value* bounds = json::Find(value, "bounds");
        if (bounds != nullptr)
        {
            if (bounds->type != Value::Type::Array
                || bounds->elements.size() != 6u)
            {
                Fail(Code::WrongType, Child(path, "bounds"),
                     "bounds must be [minx,miny,minz,maxx,maxy,maxz]");
            }
            else
            {
                float values[6] = {};
                bool valid = true;
                for (std::size_t i = 0; i < 6u; ++i)
                {
                    const Value& item = bounds->elements[i];
                    if (item.type != Value::Type::Number
                        || !IsFinite(item.number)
                        || std::fabs(item.number) > 1000000.0)
                    {
                        Fail(Code::InvalidValue, Child(path, "bounds"),
                             "bounds components must be finite and in range");
                        valid = false;
                        break;
                    }
                    values[i] = static_cast<float>(item.number);
                }
                if (valid)
                {
                    if (values[0] > values[3] || values[1] > values[4]
                        || values[2] > values[5])
                    {
                        Fail(Code::InvalidValue, Child(path, "bounds"),
                             "bounds minimum exceeds maximum");
                    }
                    else
                    {
                        object.hasBounds = true;
                        object.boundsMin = {values[0], values[1], values[2]};
                        object.boundsMax = {values[3], values[4], values[5]};
                    }
                }
            }
        }
        for (const char* key : {"metadata", "provenance"})
        {
            const Value* objectValue = json::Find(value, key);
            if (objectValue == nullptr)
            {
                continue;
            }
            if (objectValue->type != Value::Type::Object)
            {
                Fail(Code::WrongType, Child(path, key), "expected object");
                continue;
            }
            std::string serialized;
            json::Serialize(*objectValue, serialized);
            if (serialized.size() > 4096u)
            {
                Fail(Code::BudgetExceeded, Child(path, key),
                     "metadata/provenance exceeds 4096 bytes");
                continue;
            }
            if (std::string(key) == "metadata")
            {
                object.metadataJson = std::move(serialized);
            }
            else
            {
                object.provenanceJson = std::move(serialized);
            }
        }
        const Value* appearance = json::Find(value, "appearance");
        if (appearance != nullptr)
        {
            ParseAppearance(*appearance, Child(path, "appearance"),
                            object.appearance);
        }
        GetColor(value, path, "color", object.color, false);
        objectIndex_[object.id] = out_.objects.size();
        out_.objects.push_back(std::move(object));
    }

    void ParseGeometry(const Value& value, const std::string& path,
                       GeometryRef& out, ObjectType type)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path,
                  {"primitive", "procedural", "asset", "mesh", "params"});
        const bool hasPrimitive = json::Find(value, "primitive") != nullptr;
        const bool hasProcedural = json::Find(value, "procedural") != nullptr;
        const bool hasAsset = json::Find(value, "asset") != nullptr;
        const Value* mesh = json::Find(value, "mesh");
        const bool hasMesh = mesh != nullptr;
        const int sources = (hasPrimitive ? 1 : 0) + (hasProcedural ? 1 : 0)
            + (hasAsset ? 1 : 0) + (hasMesh ? 1 : 0);
        if (sources != 1)
        {
            Fail(Code::InvalidValue, path,
                 "exactly one of primitive/procedural/asset/mesh is required");
            return;
        }
        if (hasMesh)
        {
            if (type != ObjectType::Mesh)
            {
                Fail(Code::InvalidValue, path,
                     "inline mesh geometry needs a mesh object");
            }
            if (json::Find(value, "params") != nullptr)
            {
                Fail(Code::InvalidValue, Child(path, "params"),
                     "inline mesh geometry does not take params");
            }
            ParseInlineMesh(*mesh, Child(path, "mesh"), out);
        }
        if (hasPrimitive)
        {
            std::string primitive;
            if (GetString(value, path, "primitive", primitive, true, 32u,
                          false))
            {
                if (!ReadPrimitive(primitive, out.primitive))
                {
                    Fail(Code::InvalidValue, Child(path, "primitive"),
                         "unknown primitive \"" + primitive + "\"");
                }
            }
            if (type != ObjectType::Primitive && type != ObjectType::Mesh)
            {
                Fail(Code::InvalidValue, path,
                     "primitive geometry needs a primitive/mesh object");
            }
        }
        if (hasProcedural)
        {
            GetString(value, path, "procedural", out.procedural, true, 64u,
                      false);
        }
        if (hasAsset)
        {
            GetString(value, path, "asset", out.asset, true, 128u, false);
        }
        const Value* params = json::Find(value, "params");
        if (params != nullptr)
        {
            if (params->type != Value::Type::Object)
            {
                Fail(Code::WrongType, Child(path, "params"),
                     "expected object");
                return;
            }
            if (params->members.size() > kMaxGeometryParams)
            {
                Fail(Code::BudgetExceeded, Child(path, "params"),
                     "more than " + std::to_string(kMaxGeometryParams)
                         + " params");
            }
            for (const auto& member : params->members)
            {
                if (out.params.size() >= kMaxGeometryParams)
                {
                    break;
                }
                if (member.first.size() > 64u)
                {
                    Fail(Code::InvalidValue,
                         Child(path, "params/" ) + member.first,
                         "param name too long");
                    continue;
                }
                if (member.second.type != Value::Type::Number
                    || !IsFinite(member.second.number))
                {
                    Fail(Code::WrongType,
                         Child(path, "params/") + member.first,
                         "param value must be a finite number");
                    continue;
                }
                out.params.emplace_back(member.first, member.second.number);
            }
        }
    }

    void ParseInlineMesh(const Value& value, const std::string& path,
                         GeometryRef& out)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path, {"positions", "indices", "edges"});
        const Value* positions = json::Find(value, "positions");
        if (positions == nullptr)
        {
            Fail(Code::MissingField, Child(path, "positions"),
                 "inline mesh positions are required");
            return;
        }
        if (positions->type != Value::Type::Array
            || positions->elements.size() % 3u != 0u)
        {
            Fail(Code::WrongType, Child(path, "positions"),
                 "positions must be an array of xyz triples");
            return;
        }
        const std::size_t vertexCount = positions->elements.size() / 3u;
        if (vertexCount == 0u || vertexCount > kMaxInlineVertices)
        {
            Fail(Code::BudgetExceeded, Child(path, "positions"),
                 "vertex count outside 1.." + std::to_string(kMaxInlineVertices));
            return;
        }
        out.meshPositions.reserve(vertexCount);
        for (std::size_t i = 0; i < positions->elements.size(); i += 3u)
        {
            Vec3 vertex;
            float* components[3] = {&vertex.x, &vertex.y, &vertex.z};
            for (std::size_t axis = 0; axis < 3u; ++axis)
            {
                const Value& component = positions->elements[i + axis];
                if (component.type != Value::Type::Number
                    || !IsFinite(component.number))
                {
                    Fail(Code::WrongType, Child(path, "positions"),
                         "position components must be finite numbers");
                    return;
                }
                if (std::fabs(component.number) > 1000000.0)
                {
                    Fail(Code::InvalidValue, Child(path, "positions"),
                         "position component out of range");
                    return;
                }
                *components[axis] = static_cast<float>(component.number);
            }
            out.meshPositions.push_back(vertex);
        }

        const Value* indices = json::Find(value, "indices");
        if (indices != nullptr)
        {
            if (indices->type != Value::Type::Array
                || indices->elements.size() % 3u != 0u)
            {
                Fail(Code::WrongType, Child(path, "indices"),
                     "indices must be an array of triangle triples");
                return;
            }
            if (indices->elements.size() / 3u > kMaxInlineTriangles)
            {
                Fail(Code::BudgetExceeded, Child(path, "indices"),
                     "more than " + std::to_string(kMaxInlineTriangles)
                         + " triangles");
                return;
            }
            out.meshIndices.reserve(indices->elements.size());
            for (const Value& element : indices->elements)
            {
                if (element.type != Value::Type::Number
                    || !IsFinite(element.number)
                    || std::floor(element.number) != element.number
                    || element.number < 0.0
                    || element.number >= static_cast<double>(vertexCount))
                {
                    Fail(Code::InvalidValue, Child(path, "indices"),
                         "triangle index out of range");
                    return;
                }
                out.meshIndices.push_back(
                    static_cast<uint32_t>(element.number));
            }
        }

        const Value* edges = json::Find(value, "edges");
        if (edges != nullptr)
        {
            if (edges->type != Value::Type::Array
                || edges->elements.size() % 2u != 0u)
            {
                Fail(Code::WrongType, Child(path, "edges"),
                     "edges must be an array of index pairs");
                return;
            }
            if (edges->elements.size() / 2u > kMaxInlineEdges)
            {
                Fail(Code::BudgetExceeded, Child(path, "edges"),
                     "more than " + std::to_string(kMaxInlineEdges)
                         + " edges");
                return;
            }
            out.meshEdges.reserve(edges->elements.size() / 2u);
            for (std::size_t i = 0; i < edges->elements.size(); i += 2u)
            {
                uint32_t pair[2] = {0u, 0u};
                for (std::size_t end = 0; end < 2u; ++end)
                {
                    const Value& element = edges->elements[i + end];
                    if (element.type != Value::Type::Number
                        || !IsFinite(element.number)
                        || std::floor(element.number) != element.number
                        || element.number < 0.0
                        || element.number >= static_cast<double>(vertexCount))
                    {
                        Fail(Code::InvalidValue, Child(path, "edges"),
                             "edge index out of range");
                        return;
                    }
                    pair[end] = static_cast<uint32_t>(element.number);
                }
                if (pair[0] == pair[1])
                {
                    Fail(Code::InvalidValue, Child(path, "edges"),
                         "self-loop edge");
                    return;
                }
                out.meshEdges.emplace_back(pair[0], pair[1]);
            }
        }
        if (out.meshIndices.empty() && out.meshEdges.empty())
        {
            Fail(Code::MissingField, path,
                 "inline mesh requires indices or edges");
        }
    }

    void ParseTransform(const Value& value, const std::string& path,
                        Transform& out)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path, {"translation", "rotation_euler_deg", "scale"});
        GetVec3(value, path, "translation", out.translation, false);
        GetVec3(value, path, "rotation_euler_deg", out.rotationEulerDeg, false);
        GetVec3(value, path, "scale", out.scale, false);
        if (out.scale.x <= 0.0f || out.scale.y <= 0.0f || out.scale.z <= 0.0f)
        {
            Fail(Code::InvalidValue, Child(path, "scale"),
                 "scale components must be positive");
        }
        if (out.scale.x > 1000.0f || out.scale.y > 1000.0f
            || out.scale.z > 1000.0f)
        {
            Fail(Code::InvalidValue, Child(path, "scale"),
                 "scale components must not exceed 1000");
        }
    }

    void ParseWire(const Value& value, const std::string& path,
                   WireProfile& out)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path, {"style", "density", "hidden_edges"});
        if (Has(value, "style"))
        {
            std::string style;
            if (GetString(value, path, "style", style, true, 32u, false))
            {
                if (style == "structural")
                {
                    out.style = WireStyle::Structural;
                }
                else if (style == "silhouette")
                {
                    out.style = WireStyle::Silhouette;
                }
                else if (style == "mesh")
                {
                    out.style = WireStyle::Mesh;
                }
                else
                {
                    Fail(Code::InvalidValue, Child(path, "style"),
                         "unknown wireframe style \"" + style + "\"");
                }
            }
        }
        double density = out.density;
        if (GetNumber(value, path, "density", density, false, 0.4, 1.6))
        {
            out.density = static_cast<float>(density);
        }
        GetBool(value, path, "hidden_edges", out.hiddenEdges, false);
    }

    void ParseJoint(const Value& value, const std::string& path, Joint& out)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path, {"type", "axis", "limits"});
        std::string type;
        if (GetString(value, path, "type", type, true, 32u, false))
        {
            if (!ReadJointType(type, out.type))
            {
                Fail(Code::InvalidValue, Child(path, "type"),
                     "unknown joint type \"" + type + "\"");
            }
        }
        GetVec3(value, path, "axis", out.axis, false);
        if (std::abs(out.axis.x) + std::abs(out.axis.y) + std::abs(out.axis.z)
            < 1.0e-5f)
        {
            Fail(Code::InvalidValue, Child(path, "axis"),
                 "joint axis must be non-zero");
        }
        const Value* limits = json::Find(value, "limits");
        if (limits != nullptr)
        {
            if (limits->type != Value::Type::Array
                || limits->elements.size() != 2u)
            {
                Fail(Code::WrongType, Child(path, "limits"),
                     "expected [min, max]");
                return;
            }
            double minValue = 0.0;
            double maxValue = 0.0;
            for (std::size_t i = 0; i < 2u; ++i)
            {
                const Value& element = limits->elements[i];
                if (element.type != Value::Type::Number
                    || !IsFinite(element.number))
                {
                    Fail(Code::WrongType, Child(path, "limits"),
                         "limits must be finite numbers");
                    return;
                }
                (i == 0 ? minValue : maxValue) = element.number;
            }
            if (minValue > maxValue)
            {
                Fail(Code::InvalidValue, Child(path, "limits"),
                     "min must not exceed max");
            }
            out.minValue = static_cast<float>(minValue);
            out.maxValue = static_cast<float>(maxValue);
        }
    }

    static bool ReadProperty(const std::string& text, Property& out)
    {
        if (text == "translation")
        {
            out = Property::Translation;
        }
        else if (text == "rotation_euler_deg")
        {
            out = Property::RotationEulerDeg;
        }
        else if (text == "scale")
        {
            out = Property::Scale;
        }
        else if (text == "joint_angle_deg")
        {
            out = Property::JointAngleDeg;
        }
        else if (text == "joint_offset")
        {
            out = Property::JointOffset;
        }
        else if (text == "visibility")
        {
            out = Property::Visibility;
        }
        else
        {
            return false;
        }
        return true;
    }

    static bool ReadInterpolation(const std::string& text, Interpolation& out)
    {
        if (text == "step")
        {
            out = Interpolation::Step;
        }
        else if (text == "linear")
        {
            out = Interpolation::Linear;
        }
        else if (text == "ease_in_out")
        {
            out = Interpolation::EaseInOut;
        }
        else if (text == "cubic")
        {
            out = Interpolation::Cubic;
        }
        else
        {
            return false;
        }
        return true;
    }

    void ParseAnimations(const Value& value)
    {
        if (value.type != Value::Type::Array)
        {
            Fail(Code::WrongType, "/animations", "expected array");
            return;
        }
        if (value.elements.size() > kMaxAnimations)
        {
            Fail(Code::BudgetExceeded, "/animations",
                 "more than " + std::to_string(kMaxAnimations)
                     + " animations");
        }
        std::set<std::string> ids;
        for (std::size_t i = 0; i < value.elements.size(); ++i)
        {
            if (i >= kMaxAnimations)
            {
                break;
            }
            ParseAnimation(value.elements[i],
                           "/animations/" + std::to_string(i), ids);
        }
    }

    void ParseAnimation(const Value& value, const std::string& path,
                        std::set<std::string>& ids)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path,
                  {"id", "target", "property", "start", "end", "loop",
                   "interpolation", "keyframes"});
        Animation animation;
        if (GetString(value, path, "id", animation.id, true, kMaxIdBytes, true))
        {
            if (!ids.insert(animation.id).second)
            {
                Fail(Code::DuplicateId, Child(path, "id"),
                     "duplicate animation id");
            }
        }
        GetString(value, path, "target", animation.target, true, kMaxIdBytes,
                  true);
        std::string property;
        if (GetString(value, path, "property", property, true, 32u, false))
        {
            if (!ReadProperty(property, animation.property))
            {
                Fail(Code::InvalidValue, Child(path, "property"),
                     "unknown property \"" + property + "\"");
            }
        }
        double start = 0.0;
        double end = out_.scene.duration;
        GetNumber(value, path, "start", start, false, 0.0,
                  static_cast<double>(kMaxSceneSeconds));
        GetNumber(value, path, "end", end, false, 0.0,
                  static_cast<double>(kMaxSceneSeconds));
        animation.start = static_cast<float>(start);
        animation.end = static_cast<float>(end);
        if (!(animation.start < animation.end)
            || animation.end > out_.scene.duration + 1.0e-4f)
        {
            Fail(Code::InvalidTimeRange, path,
                 "animation must satisfy 0 <= start < end <= scene.duration");
        }
        GetBool(value, path, "loop", animation.loop, false);
        if (Has(value, "interpolation"))
        {
            std::string interpolation;
            if (GetString(value, path, "interpolation", interpolation, true,
                          32u, false)
                && !ReadInterpolation(interpolation,
                                      animation.interpolation))
            {
                Fail(Code::InvalidValue, Child(path, "interpolation"),
                     "unknown interpolation \"" + interpolation + "\"");
            }
        }
        const Value* keyframes = json::Find(value, "keyframes");
        if (keyframes == nullptr)
        {
            Fail(Code::MissingField, Child(path, "keyframes"), "missing");
            return;
        }
        if (keyframes->type != Value::Type::Array
            || keyframes->elements.empty())
        {
            Fail(Code::InvalidValue, Child(path, "keyframes"),
                 "expected a non-empty array");
            return;
        }
        if (keyframes->elements.size() > kMaxKeyframes)
        {
            Fail(Code::BudgetExceeded, Child(path, "keyframes"),
                 "more than " + std::to_string(kMaxKeyframes) + " keyframes");
        }
        float previous = -1.0e30f;
        for (std::size_t i = 0; i < keyframes->elements.size(); ++i)
        {
            if (i >= kMaxKeyframes)
            {
                break;
            }
            ParseKeyframe(keyframes->elements[i],
                          Child(path, "keyframes") + "/" + std::to_string(i),
                          animation, previous);
        }
        if (!animation.keyframes.empty())
        {
            const float first = animation.keyframes.front().t;
            const float last = animation.keyframes.back().t;
            if (first < animation.start - 1.0e-4f
                || last > animation.end + 1.0e-4f)
            {
                Fail(Code::InvalidTimeRange, Child(path, "keyframes"),
                     "keyframes must lie within [start, end]");
            }
        }
        out_.animations.push_back(std::move(animation));
    }

    void ParseKeyframe(const Value& value, const std::string& path,
                       Animation& animation, float& previous)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path, {"t", "value"});
        Keyframe keyframe;
        double t = 0.0;
        if (!GetNumber(value, path, "t", t, true, 0.0,
                       static_cast<double>(kMaxSceneSeconds)))
        {
            return;
        }
        keyframe.t = static_cast<float>(t);
        if (keyframe.t < previous)
        {
            Fail(Code::InvalidTimeRange, Child(path, "t"),
                 "keyframes must be sorted by strictly increasing t");
            return;
        }
        previous = keyframe.t;
        const Value* key = json::Find(value, "value");
        if (key == nullptr)
        {
            Fail(Code::MissingField, Child(path, "value"), "missing");
            return;
        }
        switch (animation.property)
        {
        case Property::Translation:
        case Property::RotationEulerDeg:
        case Property::Scale:
            if (key->type != Value::Type::Array
                || key->elements.size() != 3u)
            {
                Fail(Code::WrongType, Child(path, "value"),
                     "expected [x, y, z]");
                return;
            }
            {
                float components[3];
                for (std::size_t i = 0; i < 3u; ++i)
                {
                    const Value& element = key->elements[i];
                    if (element.type != Value::Type::Number
                        || !IsFinite(element.number))
                    {
                        Fail(Code::WrongType, Child(path, "value"),
                             "vector component must be a finite number");
                        return;
                    }
                    components[i] = static_cast<float>(element.number);
                }
                keyframe.value.type = KeyValue::Type::Vec3;
                keyframe.value.vec = Vec3{components[0], components[1],
                                          components[2]};
            }
            break;
        case Property::Visibility:
            if (key->type != Value::Type::Bool)
            {
                Fail(Code::WrongType, Child(path, "value"), "expected bool");
                return;
            }
            keyframe.value.type = KeyValue::Type::Bool;
            keyframe.value.boolean = key->boolean;
            break;
        case Property::JointAngleDeg:
        case Property::JointOffset:
            if (key->type != Value::Type::Number
                || !IsFinite(key->number))
            {
                Fail(Code::WrongType, Child(path, "value"),
                     "expected number");
                return;
            }
            keyframe.value.type = KeyValue::Type::Number;
            keyframe.value.number = key->number;
            break;
        }
        animation.keyframes.push_back(std::move(keyframe));
    }

    void ParseAnnotations(const Value& value)
    {
        if (value.type != Value::Type::Array)
        {
            Fail(Code::WrongType, "/annotations", "expected array");
            return;
        }
        if (value.elements.size() > kMaxAnnotations)
        {
            Fail(Code::BudgetExceeded, "/annotations",
                 "more than " + std::to_string(kMaxAnnotations)
                     + " annotations");
        }
        std::set<std::string> ids;
        for (std::size_t i = 0; i < value.elements.size(); ++i)
        {
            if (i >= kMaxAnnotations)
            {
                break;
            }
            ParseAnnotation(value.elements[i],
                            "/annotations/" + std::to_string(i), ids);
        }
    }

    void ParseAnnotation(const Value& value, const std::string& path,
                         std::set<std::string>& ids)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path,
                  {"id", "text", "anchor", "size", "max_width", "color",
                   "start", "end", "priority", "avoid", "type", "placement",
                   "screen_position", "leader"});
        Annotation annotation;
        if (GetString(value, path, "id", annotation.id, true, kMaxIdBytes, true))
        {
            if (!ids.insert(annotation.id).second)
            {
                Fail(Code::DuplicateId, Child(path, "id"),
                     "duplicate annotation id");
            }
        }
        if (GetString(value, path, "text", annotation.text, true, kMaxTextBytes,
                      false, true))
        {
            if (annotation.text.empty())
            {
                Fail(Code::InvalidValue, Child(path, "text"),
                     "text must not be empty");
            }
        }
        const Value* anchor = json::Find(value, "anchor");
        if (anchor == nullptr)
        {
            Fail(Code::MissingField, Child(path, "anchor"), "missing");
        }
        else
        {
            ParseAnchor(*anchor, Child(path, "anchor"), annotation.anchor);
        }
        double size = annotation.size;
        if (GetNumber(value, path, "size", size, false, 8.0, 96.0))
        {
            annotation.size = static_cast<float>(size);
        }
        double maxWidth = annotation.maxWidth;
        if (GetNumber(value, path, "max_width", maxWidth, false, 32.0, 2000.0))
        {
            annotation.maxWidth = static_cast<float>(maxWidth);
        }
        GetColor(value, path, "color", annotation.color, false);
        double start = 0.0;
        double end = out_.scene.duration;
        GetNumber(value, path, "start", start, false, 0.0,
                  static_cast<double>(kMaxSceneSeconds));
        GetNumber(value, path, "end", end, false, 0.0,
                  static_cast<double>(kMaxSceneSeconds));
        annotation.start = static_cast<float>(start);
        annotation.end = static_cast<float>(end);
        if (!(annotation.start < annotation.end)
            || annotation.end > out_.scene.duration + 1.0e-4f)
        {
            Fail(Code::InvalidTimeRange, path,
                 "annotation must satisfy 0 <= start < end <= scene.duration");
        }
        double priority = annotation.priority;
        if (GetNumber(value, path, "priority", priority, false, 0.0, 10.0))
        {
            annotation.priority = static_cast<int>(priority);
        }
        GetBool(value, path, "avoid", annotation.avoid, false);

        // Annotation Manager fields. Each is optional; the defaults keep the
        // older world-anchored behaviour exactly.
        if (GetString(value, path, "type", annotation.type, false, 32u,
                      false, true)
            && !IsAnnotationType(annotation.type))
        {
            Fail(Code::InvalidValue, Child(path, "type"),
                 "expected scene_title, object_label, component_label, "
                 "physical_label, data_label, phase_label or annotation_note");
        }
        if (GetString(value, path, "placement", annotation.placement, false,
                      32u, false, true)
            && !IsAnnotationPlacement(annotation.placement))
        {
            Fail(Code::InvalidValue, Child(path, "placement"),
                 "expected world_anchored, fixed_screen, "
                 "screen_anchored_with_leader or world_billboard");
        }
        const Value* slot = json::Find(value, "screen_position");
        if (slot != nullptr)
        {
            if (slot->type != Value::Type::Array
                || slot->elements.size() != 2u)
            {
                Fail(Code::WrongType, Child(path, "screen_position"),
                     "expected [x, y] normalized 0-1");
            }
            else
            {
                float components[2] = {0.5f, 0.5f};
                bool valid = true;
                for (std::size_t i = 0; i < 2; ++i)
                {
                    const Value& element = slot->elements[i];
                    if (element.type != Value::Type::Number
                        || !IsFinite(element.number)
                        || element.number < 0.0 || element.number > 1.0)
                    {
                        valid = false;
                        break;
                    }
                    components[i] = static_cast<float>(element.number);
                }
                if (!valid)
                {
                    Fail(Code::InvalidValue,
                         Child(path, "screen_position"),
                         "components must be finite and inside 0-1");
                }
                else
                {
                    annotation.hasScreenPosition = true;
                    annotation.screenX = components[0];
                    annotation.screenY = components[1];
                }
            }
        }
        if (GetString(value, path, "leader", annotation.leader, false, 16u,
                      false, true)
            && !IsAnnotationLeader(annotation.leader))
        {
            Fail(Code::InvalidValue, Child(path, "leader"),
                 "expected none, straight, elbow or curve");
        }
        out_.annotations.push_back(std::move(annotation));
    }

    void ParseAnchor(const Value& value, const std::string& path,
                     AnnotationAnchor& out)
    {
        if (value.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        CheckKeys(value, path, {"object", "point", "offset"});
        GetString(value, path, "object", out.object, false, kMaxIdBytes, true);
        out.hasPoint = json::Find(value, "point") != nullptr;
        GetVec3(value, path, "point", out.point, false);
        if (!out.hasPoint && out.object.empty())
        {
            Fail(Code::MissingField, path,
                 "anchor needs an object or a point");
        }
        GetVec3(value, path, "offset", out.offset, false);
    }

    static bool ReadEffectType(const std::string& text, EffectType& out)
    {
        if (text == "particles")
        {
            out = EffectType::Particles;
        }
        else if (text == "lines")
        {
            out = EffectType::Lines;
        }
        else
        {
            return false;
        }
        return true;
    }

    static bool ReadEmitterShape(const std::string& text, EmitterShape& out)
    {
        if (text == "point")
        {
            out = EmitterShape::Point;
        }
        else if (text == "box")
        {
            out = EmitterShape::Box;
        }
        else if (text == "sphere")
        {
            out = EmitterShape::Sphere;
        }
        else
        {
            return false;
        }
        return true;
    }

    void ParseEffects(const Value& value)
    {
        if (value.type != Value::Type::Array)
        {
            Fail(Code::WrongType, "/effects", "expected array");
            return;
        }
        if (value.elements.size() > kMaxEffects)
        {
            Fail(Code::BudgetExceeded, "/effects",
                 "more than " + std::to_string(kMaxEffects) + " effects");
        }
        std::set<std::string> ids;
        std::size_t particleTotal = 0;
        std::size_t pointTotal = 0;
        for (std::size_t i = 0; i < value.elements.size(); ++i)
        {
            if (i >= kMaxEffects)
            {
                break;
            }
            ParseEffect(value.elements[i], "/effects/" + std::to_string(i),
                        ids, particleTotal, pointTotal);
        }
    }

    void ParseEffect(const Value& element, const std::string& path,
                     std::set<std::string>& ids, std::size_t& particleTotal,
                     std::size_t& pointTotal)
    {
        if (element.type != Value::Type::Object)
        {
            Fail(Code::WrongType, path, "expected object");
            return;
        }
        std::string typeName;
        if (!GetString(element, path, "type", typeName, true, 32u, false))
        {
            return;
        }
        Effect effect;
        if (!ReadEffectType(typeName, effect.type))
        {
            Fail(Code::InvalidValue, Child(path, "type"),
                 "expected particles or lines");
            return;
        }
        if (effect.type == EffectType::Particles)
        {
            CheckKeys(element, path,
                      {"id", "type", "parent", "start", "end", "kind",
                       "emitter", "center", "size", "radius", "count",
                       "lifetime", "speed", "spread", "turbulence",
                       "direction", "gravity", "drag", "size_start",
                       "size_end", "color", "color_end", "alpha", "cell",
                       "seed"});
        }
        else
        {
            CheckKeys(element, path,
                      {"id", "type", "parent", "start", "end", "style",
                       "points", "color", "width", "glow", "alpha", "dash",
                       "closed", "arrow", "flow_speed", "flow_period"});
        }
        if (!GetString(element, path, "id", effect.id, true, kMaxIdBytes, true))
        {
            return;
        }
        if (!ids.insert(effect.id).second)
        {
            Fail(Code::DuplicateId, Child(path, "id"),
                 "duplicate effect id \"" + effect.id + "\"");
            return;
        }
        GetString(element, path, "parent", effect.parent, false, kMaxIdBytes,
                  true);
        double start = 0.0;
        double end = out_.scene.duration;
        GetNumber(element, path, "start", start, false, 0.0,
                  static_cast<double>(kMaxSceneSeconds));
        GetNumber(element, path, "end", end, false, 0.0,
                  static_cast<double>(kMaxSceneSeconds));
        effect.start = static_cast<float>(start);
        effect.end = static_cast<float>(end);
        if (!(effect.start < effect.end)
            || effect.end > out_.scene.duration + 1.0e-4f)
        {
            Fail(Code::InvalidTimeRange, path,
                 "effect must satisfy 0 <= start < end <= scene.duration");
        }

        if (effect.type == EffectType::Particles)
        {
            ParseParticles(element, path, effect);
            particleTotal +=
                static_cast<std::size_t>(std::max(effect.particles.count, 0));
            if (particleTotal > kMaxParticleTotal)
            {
                Fail(Code::BudgetExceeded, path,
                     "particle total exceeds "
                         + std::to_string(kMaxParticleTotal));
            }
        }
        else
        {
            ParseLines(element, path, effect);
            pointTotal += effect.lines.points.size();
            if (pointTotal > kMaxEffectLineTotalPoints)
            {
                Fail(Code::BudgetExceeded, path,
                     "effect line point total exceeds "
                         + std::to_string(kMaxEffectLineTotalPoints));
            }
        }
        out_.effects.push_back(std::move(effect));
    }

    void ParseParticles(const Value& value, const std::string& path,
                        Effect& effect)
    {
        ParticleEffect& particles = effect.particles;
        particles.colorStart = out_.style.accentColor;
        particles.colorEnd = out_.style.accentColor;

        // The semantic family seeds presentation defaults only. Explicit keys
        // below overwrite them, so a document can always override the look.
        std::string kind = particles.kind;
        if (GetString(value, path, "kind", kind, false, 32u, false))
        {
            if (!IsParticleKind(kind))
            {
                Fail(Code::InvalidValue, Child(path, "kind"),
                     "unknown particle kind \"" + kind + "\"");
                kind = "energy_particles";
            }
        }
        particles.kind = kind;
        if (json::Find(value, "cell") == nullptr)
        {
            particles.cell = kind == "spark_particles"
                    || kind == "impact_particles"
                ? 1
                : (kind == "ambient_dust" || kind == "star_particles"
                           || kind == "micro_particles"
                           || kind == "field_particles"
                       ? 0
                       : 2);
        }
        if (json::Find(value, "alpha") == nullptr)
        {
            particles.alpha = kind == "spark_particles"
                    || kind == "impact_particles"
                ? 0.9f
                : (kind == "ambient_dust" || kind == "micro_particles"
                           || kind == "field_particles"
                       ? 0.32f
                       : (kind == "flow_particles"
                                  || kind == "exhaust_particles"
                              ? 0.42f
                              : 0.6f));
        }
        if (json::Find(value, "turbulence") == nullptr)
        {
            particles.turbulence = kind == "exhaust_particles"
                    || kind == "impact_particles"
                ? 0.28f
                : (kind == "ambient_dust" || kind == "field_particles"
                           || kind == "flow_particles"
                       ? 0.12f
                       : 0.0f);
        }

        if (json::Find(value, "emitter") != nullptr)
        {
            // GetString treats an absent optional key as success without
            // touching the output, so the presence check must come first.
            std::string shape;
            if (GetString(value, path, "emitter", shape, false, 16u, false)
                && !ReadEmitterShape(shape, particles.shape))
            {
                Fail(Code::InvalidValue, Child(path, "emitter"),
                     "expected point, box or sphere");
            }
        }
        GetVec3(value, path, "center", particles.center, false);
        GetVec3(value, path, "size", particles.size, false);
        GetVec3(value, path, "direction", particles.direction, false);
        GetVec3(value, path, "gravity", particles.gravity, false);
        double count = particles.count;
        if (GetNumber(value, path, "count", count, false, 1.0,
                      static_cast<double>(kMaxParticlesPerEffect)))
        {
            particles.count = static_cast<int>(count);
        }
        double lifetime = particles.lifetime;
        if (GetNumber(value, path, "lifetime", lifetime, false, 0.05, 60.0))
        {
            particles.lifetime = static_cast<float>(lifetime);
        }
        double speed = particles.speed;
        if (GetNumber(value, path, "speed", speed, false, 0.0, 100.0))
        {
            particles.speed = static_cast<float>(speed);
        }
        double radius = particles.radius;
        if (GetNumber(value, path, "radius", radius, false, 0.001, 100.0))
        {
            particles.radius = static_cast<float>(radius);
        }
        double spread = particles.spread;
        if (GetNumber(value, path, "spread", spread, false, 0.0, 1.0))
        {
            particles.spread = static_cast<float>(spread);
        }
        double drag = particles.drag;
        if (GetNumber(value, path, "drag", drag, false, 0.0, 10.0))
        {
            particles.drag = static_cast<float>(drag);
        }
        double turbulence = particles.turbulence;
        if (GetNumber(value, path, "turbulence", turbulence, false, 0.0, 5.0))
        {
            particles.turbulence = static_cast<float>(turbulence);
        }
        double sizeStart = particles.sizeStart;
        double sizeEnd = particles.sizeEnd;
        if (GetNumber(value, path, "size_start", sizeStart, false, 0.5, 64.0))
        {
            particles.sizeStart = static_cast<float>(sizeStart);
        }
        if (GetNumber(value, path, "size_end", sizeEnd, false, 0.5, 64.0))
        {
            particles.sizeEnd = static_cast<float>(sizeEnd);
        }
        GetColor(value, path, "color", particles.colorStart, false);
        GetColor(value, path, "color_end", particles.colorEnd, false);
        double alpha = particles.alpha;
        if (GetNumber(value, path, "alpha", alpha, false, 0.0, 1.0))
        {
            particles.alpha = static_cast<float>(alpha);
        }
        // Pre-seeded: GetNumber succeeds without writing when the key is
        // absent, which would otherwise erase the kind's cell default.
        double cell = particles.cell;
        if (GetNumber(value, path, "cell", cell, false, 0.0, 2.0))
        {
            particles.cell = static_cast<int>(cell);
        }
        double seed = particles.seed;
        if (GetNumber(value, path, "seed", seed, false, 0.0, 2147483647.0))
        {
            particles.seed = static_cast<int>(seed);
        }
        if (particles.size.x <= 0.0f || particles.size.y <= 0.0f
            || particles.size.z <= 0.0f)
        {
            Fail(Code::InvalidValue, Child(path, "size"),
                 "box half extents must be positive");
        }
        const float directionLength = std::sqrt(
            particles.direction.x * particles.direction.x
            + particles.direction.y * particles.direction.y
            + particles.direction.z * particles.direction.z);
        if (!(directionLength > 1.0e-5f))
        {
            Fail(Code::InvalidValue, Child(path, "direction"),
                 "direction must be non-zero");
        }
    }

    void ParseLines(const Value& value, const std::string& path,
                    Effect& effect)
    {
        LineEffect& lines = effect.lines;
        lines.color = out_.style.accentColor;

        // Semantic family seeds width/glow/dash/arrow. Explicit keys win.
        std::string style = lines.style;
        if (GetString(value, path, "style", style, false, 32u, false))
        {
            if (!IsLineStyle(style))
            {
                Fail(Code::InvalidValue, Child(path, "style"),
                     "unknown line style \"" + style + "\"");
                style = "structural";
            }
        }
        lines.style = style;
        if (json::Find(value, "width") == nullptr)
        {
            lines.width = style == "beam" ? 3.5f
                : (style == "silhouette" ? 2.4f : 2.0f);
        }
        if (json::Find(value, "glow") == nullptr)
        {
            lines.glow = style == "beam" ? 0.85f
                : (style == "scan_line" ? 0.7f
                   : (style == "force_vector" ? 0.65f : 0.5f));
        }
        if (json::Find(value, "dash") == nullptr)
        {
            lines.dash = style == "technical" ? 0.6f
                : (style == "motion_path" ? 1.2f
                   : (style == "scan_line" ? 0.35f
                      : (style == "leader" ? 0.5f : 0.0f)));
        }
        if (json::Find(value, "arrow") == nullptr)
        {
            lines.arrow = style == "force_vector" || style == "motion_path";
        }
        if (json::Find(value, "flow_speed") == nullptr
            && (style == "flow_line" || style == "scan_line"))
        {
            lines.flowSpeed = 2.0f;
        }
        const Value* points = json::Find(value, "points");
        if (points == nullptr)
        {
            Fail(Code::MissingField, Child(path, "points"),
                 "points are required for a line effect");
        }
        else if (points->type != Value::Type::Array)
        {
            Fail(Code::WrongType, Child(path, "points"), "expected array");
        }
        else
        {
            if (points->elements.size() < 2u)
            {
                Fail(Code::InvalidValue, Child(path, "points"),
                     "a line needs at least two points");
            }
            if (points->elements.size() > kMaxEffectLinePoints)
            {
                Fail(Code::BudgetExceeded, Child(path, "points"),
                     "more than " + std::to_string(kMaxEffectLinePoints)
                         + " points");
            }
            for (std::size_t i = 0; i < points->elements.size(); ++i)
            {
                if (i >= kMaxEffectLinePoints)
                {
                    break;
                }
                const Value& element = points->elements[i];
                const std::string pointPath =
                    Child(path, "points") + "/" + std::to_string(i);
                if (element.type != Value::Type::Array
                    || element.elements.size() != 3u)
                {
                    Fail(Code::WrongType, pointPath, "expected [x, y, z]");
                    continue;
                }
                Vec3 point;
                bool ok = true;
                float components[3];
                for (std::size_t c = 0; c < 3u; ++c)
                {
                    if (element.elements[c].type != Value::Type::Number
                        || !IsFinite(element.elements[c].number))
                    {
                        Fail(Code::WrongType, pointPath,
                             "component must be a finite number");
                        ok = false;
                        break;
                    }
                    components[c] = static_cast<float>(
                        element.elements[c].number);
                }
                if (ok)
                {
                    point = Vec3{components[0], components[1], components[2]};
                    lines.points.push_back(point);
                }
            }
        }
        GetColor(value, path, "color", lines.color, false);
        double width = lines.width;
        if (GetNumber(value, path, "width", width, false, 0.5, 16.0))
        {
            lines.width = static_cast<float>(width);
        }
        double glow = lines.glow;
        if (GetNumber(value, path, "glow", glow, false, 0.0, 1.0))
        {
            lines.glow = static_cast<float>(glow);
        }
        double alpha = lines.alpha;
        if (GetNumber(value, path, "alpha", alpha, false, 0.0, 1.0))
        {
            lines.alpha = static_cast<float>(alpha);
        }
        double dash = lines.dash;
        if (GetNumber(value, path, "dash", dash, false, 0.0, 20.0))
        {
            lines.dash = static_cast<float>(dash);
        }
        GetBool(value, path, "arrow", lines.arrow, false);
        GetBool(value, path, "closed", lines.closed, false);
        double flowSpeed = lines.flowSpeed;
        if (GetNumber(value, path, "flow_speed", flowSpeed, false, -20.0,
                      20.0))
        {
            lines.flowSpeed = static_cast<float>(flowSpeed);
        }
        double flowPeriod = lines.flowPeriod;
        if (GetNumber(value, path, "flow_period", flowPeriod, false, 0.05,
                      20.0))
        {
            lines.flowPeriod = static_cast<float>(flowPeriod);
        }
    }

    static bool ReadEventKind(const std::string& text, TimelineEventKind& out)
    {
        if (text == "camera_shot")
        {
            out = TimelineEventKind::CameraShot;
        }
        else if (text == "annotation_visible")
        {
            out = TimelineEventKind::AnnotationVisible;
        }
        else if (text == "pause")
        {
            out = TimelineEventKind::Pause;
        }
        else if (text == "speed")
        {
            out = TimelineEventKind::Speed;
        }
        else
        {
            return false;
        }
        return true;
    }

    void ParseTimeline(const Value& value)
    {
        if (value.type != Value::Type::Array)
        {
            Fail(Code::WrongType, "/timeline", "expected array");
            return;
        }
        if (value.elements.size() > kMaxTimelineEvents)
        {
            Fail(Code::BudgetExceeded, "/timeline",
                 "more than " + std::to_string(kMaxTimelineEvents)
                     + " events");
        }
        float previous = -1.0e30f;
        for (std::size_t i = 0; i < value.elements.size(); ++i)
        {
            if (i >= kMaxTimelineEvents)
            {
                break;
            }
            const Value& element = value.elements[i];
            const std::string path = "/timeline/" + std::to_string(i);
            if (element.type != Value::Type::Object)
            {
                Fail(Code::WrongType, path, "expected object");
                continue;
            }
            CheckKeys(element, path, {"time", "event", "target", "value"});
            TimelineEvent event;
            double time = 0.0;
            if (GetNumber(element, path, "time", time, true, 0.0,
                          static_cast<double>(kMaxSceneSeconds)))
            {
                event.time = static_cast<float>(time);
            }
            if (event.time > out_.scene.duration + 1.0e-4f)
            {
                Fail(Code::InvalidTimeRange, Child(path, "time"),
                     "event is after scene.duration");
            }
            if (event.time < previous)
            {
                Fail(Code::InvalidTimeRange, Child(path, "time"),
                     "timeline must be sorted by non-decreasing time");
            }
            previous = event.time;
            std::string kind;
            if (GetString(element, path, "event", kind, true, 32u, false))
            {
                if (!ReadEventKind(kind, event.kind))
                {
                    Fail(Code::InvalidValue, Child(path, "event"),
                         "unknown event \"" + kind + "\"");
                }
            }
            GetString(element, path, "target", event.target, false, kMaxIdBytes,
                      true);
            if (event.kind == TimelineEventKind::CameraShot
                && event.target.empty())
            {
                Fail(Code::MissingField, Child(path, "target"),
                     "camera_shot needs a shot id");
            }
            if (event.kind == TimelineEventKind::AnnotationVisible
                && event.target.empty())
            {
                Fail(Code::MissingField, Child(path, "target"),
                     "annotation_visible needs an annotation id");
            }
            const bool hasValue = json::Find(element, "value") != nullptr;
            double eventValue = 0.0;
            if (GetNumber(element, path, "value", eventValue, false, -1.0e9,
                          1.0e9))
            {
                event.value = eventValue;
            }
            // `annotation_visible` without a value means "show" (a hide must
            // say value: 0); the event carries a visibility flag, not a time.
            if (!hasValue
                && event.kind == TimelineEventKind::AnnotationVisible)
            {
                event.value = 1.0;
            }
            out_.timeline.push_back(std::move(event));
        }
    }

    // --- cross references --------------------------------------------------
    void ResolveReferences()
    {
        // Hierarchy: parents exist, no self-loop, no cycles.
        for (const Object& object : out_.objects)
        {
            if (object.parent.empty())
            {
                continue;
            }
            if (object.parent == object.id)
            {
                Fail(Code::HierarchyCycle, "/objects/" + object.id,
                     "object is its own parent");
                continue;
            }
            if (objectIndex_.count(object.parent) == 0u)
            {
                Fail(Code::UnknownReference, "/objects/" + object.id + "/parent",
                     "unknown parent \"" + object.parent + "\"");
            }
        }
        for (const Object& object : out_.objects)
        {
            std::string current = object.parent;
            std::set<std::string> seen;
            int depth = 0;
            while (!current.empty())
            {
                if (!seen.insert(current).second
                    || ++depth > kMaxHierarchyDepth)
                {
                    Fail(Code::HierarchyCycle, "/objects/" + object.id,
                         "parent chain contains a cycle");
                    break;
                }
                const auto it = objectIndex_.find(current);
                if (it == objectIndex_.end())
                {
                    break;
                }
                current = out_.objects[it->second].parent;
            }
        }

        // Animation targets and property/object compatibility.
        for (const Animation& animation : out_.animations)
        {
            const auto it = objectIndex_.find(animation.target);
            if (it == objectIndex_.end() || it->second >= out_.objects.size())
            {
                Fail(Code::UnknownReference, "/animations/" + animation.id
                     + "/target",
                     "unknown object \"" + animation.target + "\"");
                continue;
            }
            const Object& target = out_.objects[it->second];
            const bool jointProperty =
                animation.property == Property::JointAngleDeg
                || animation.property == Property::JointOffset;
            if (jointProperty && target.type != ObjectType::Joint)
            {
                Fail(Code::InvalidValue, "/animations/" + animation.id
                     + "/property",
                     "joint properties need a joint target");
            }
            if (!jointProperty && target.type == ObjectType::Joint)
            {
                Fail(Code::InvalidValue, "/animations/" + animation.id
                     + "/property",
                     "joint target needs a joint property");
            }
        }

        // Annotation anchors.
        for (const Annotation& annotation : out_.annotations)
        {
            if (!annotation.anchor.object.empty()
                && objectIndex_.count(annotation.anchor.object) == 0u)
            {
                Fail(Code::UnknownReference,
                     "/annotations/" + annotation.id + "/anchor/object",
                     "unknown object \"" + annotation.anchor.object + "\"");
            }
        }

        // Effect parents.
        for (const Effect& effect : out_.effects)
        {
            if (!effect.parent.empty()
                && objectIndex_.count(effect.parent) == 0u)
            {
                Fail(Code::UnknownReference, "/effects/" + effect.id
                     + "/parent",
                     "unknown object \"" + effect.parent + "\"");
            }
        }

        // Timeline event targets.
        std::set<std::string> shotIds;
        for (const CameraShot& shot : out_.camera.shots)
        {
            shotIds.insert(shot.id);
        }
        std::set<std::string> annotationIds;
        for (const Annotation& annotation : out_.annotations)
        {
            annotationIds.insert(annotation.id);
        }
        for (std::size_t i = 0; i < out_.timeline.size(); ++i)
        {
            const TimelineEvent& event = out_.timeline[i];
            const std::string path = "/timeline/" + std::to_string(i)
                + "/target";
            if (event.kind == TimelineEventKind::CameraShot
                && !event.target.empty()
                && shotIds.count(event.target) == 0u)
            {
                Fail(Code::UnknownReference, path,
                     "unknown camera shot \"" + event.target + "\"");
            }
            if (event.kind == TimelineEventKind::AnnotationVisible
                && annotationIds.count(event.target) == 0u)
            {
                Fail(Code::UnknownReference, path,
                     "unknown annotation \"" + event.target + "\"");
            }
        }
    }

    void CheckVisibleGeometry()
    {
        if (!options_.requireVisibleGeometry)
        {
            return;
        }
        bool hasGeometry = false;
        for (const Object& object : out_.objects)
        {
            if (object.visible
                && (object.type == ObjectType::Mesh
                    || object.type == ObjectType::Primitive))
            {
                hasGeometry = true;
                break;
            }
        }
        if (!hasGeometry)
        {
            Fail(Code::EmptyScene, "/objects",
                 "no visible mesh/primitive object");
        }
    }

    Document& out_;
    const ValidateOptions& options_;
    std::vector<Diagnostic> diagnostics_;
    bool backgroundExplicit_ = false;
    std::set<std::string> seenObjectIds_;
    std::unordered_map<std::string, std::size_t> objectIndex_;
};

} // namespace

ValidationResult Validate(const std::string& jsonText,
                          Document* out,
                          const ValidateOptions& options)
{
    json::ParseLimits limits;
    limits.maxBytes = options.maxBytes;
    limits.maxDepth = 32;
    limits.maxArrayElements = 4096;
    limits.maxObjectMembers = 4096;
    Value root;
    std::string error;
    if (!json::Parse(jsonText, limits, root, error))
    {
        ValidationResult result;
        Diagnostic diagnostic;
        diagnostic.code = Code::MalformedJson;
        diagnostic.path = "/";
        diagnostic.message = std::move(error);
        result.diagnostics.push_back(std::move(diagnostic));
        return result;
    }

    Document local;
    Validator validator(out != nullptr ? *out : local, options);
    return validator.Run(root);
}

namespace
{

float SrgbChannel(unsigned int value, unsigned int shift)
{
    const float channel =
        static_cast<float>((value >> shift) & 0xffu) / 255.0f;
    return channel <= 0.04045f ? channel / 12.92f
                               : std::pow((channel + 0.055f) / 1.055f, 2.4f);
}

float Luminance(unsigned int color)
{
    return 0.2126f * SrgbChannel(color, 16u)
        + 0.7152f * SrgbChannel(color, 8u) + 0.0722f * SrgbChannel(color, 0u);
}

float ContrastRatio(float a, float b)
{
    const float lighter = std::max(a, b);
    const float darker = std::min(a, b);
    return (lighter + 0.05f) / (darker + 0.05f);
}

} // namespace

std::vector<Diagnostic> AuditVisualContrast(const Document& document)
{
    std::vector<Diagnostic> out;
    unsigned int backgroundTop = 0x000000;
    unsigned int backgroundBottom = 0x000000;
    if (document.environment.backdrop.enabled)
    {
        backgroundTop = document.environment.backdrop.topColor;
        backgroundBottom = document.environment.backdrop.bottomColor;
    }
    else if (document.environment.background == "deep_blue")
    {
        backgroundTop = 0x02060F;
        backgroundBottom = 0x071B2E;
    }
    const float backgroundLuma =
        0.5f * (Luminance(backgroundTop) + Luminance(backgroundBottom));

    for (std::size_t i = 0; i < document.objects.size(); ++i)
    {
        const Object& object = document.objects[i];
        if (object.type != ObjectType::Mesh
            && object.type != ObjectType::Primitive)
        {
            continue;
        }
        const unsigned int color =
            object.color != 0u ? object.color : document.style.primaryColor;
        const float ratio = ContrastRatio(Luminance(color), backgroundLuma);
        // 1.35 is the point where a 1.2 px wire stroke stops separating from
        // the field on a calibrated display; below it the art direction, not
        // the protocol, needs to change.
        if (ratio < 1.35f)
        {
            Diagnostic diagnostic;
            diagnostic.code = Code::LowContrast;
            diagnostic.path = "/objects/" + std::to_string(i) + "/color";
            diagnostic.message = "object '" + object.id
                + "' has contrast " + std::to_string(ratio)
                + " against the backdrop; raise its brightness or darken the "
                  "background";
            out.push_back(std::move(diagnostic));
        }
    }
    return out;
}

namespace
{

bool NamesPart(const std::string& type)
{
    return type == "object_label" || type == "component_label"
        || type == "physical_label" || type == "phase_label";
}

std::string Seconds(float value)
{
    std::string text = std::to_string(value);
    const std::size_t dot = text.find('.');
    if (dot != std::string::npos)
    {
        text.erase(dot + 2);
    }
    return text;
}

} // namespace

std::vector<Diagnostic> AuditSceneDirection(const Document& document)
{
    std::vector<Diagnostic> out;
    const float duration = document.scene.duration;

    // 1. Motion. A still diagram is a failed scene: something the reply
    // describes must move for the picture to perform it. A one-keyframe
    // animation is authored motion that never moves, so it does not count.
    bool hasMotion = false;
    float lastEnd = 0.0f;
    for (const Animation& animation : document.animations)
    {
        if (!(animation.end > animation.start))
        {
            continue;
        }
        if (animation.keyframes.size() < 2u && !animation.loop)
        {
            continue;
        }
        hasMotion = true;
        if (animation.loop)
        {
            lastEnd = std::max(lastEnd, duration);
        }
        else
        {
            lastEnd = std::max(lastEnd, animation.end);
        }
    }
    if (duration > 1.0f)
    {
        if (!hasMotion)
        {
            Diagnostic diagnostic;
            diagnostic.code = Code::StaticScene;
            diagnostic.path = "/animations";
            diagnostic.message = "scene has no moving object: "
                + Seconds(duration) + " s of still picture. A still diagram "
                  "is a failed scene - animate the parts the reply describes "
                  "(spin a body, orbit a moon by rotating a pivot group with "
                  "the moon as its child) across the scene.";
            out.push_back(std::move(diagnostic));
        }
        else if (lastEnd + 1.0f < duration && lastEnd < duration * 0.75f)
        {
            Diagnostic diagnostic;
            diagnostic.code = Code::ShortMotion;
            diagnostic.path = "/animations";
            diagnostic.message = "object animation stops at "
                + Seconds(lastEnd) + " s of a " + Seconds(duration)
                + " s scene, so the last " + Seconds(duration - lastEnd)
                + " s render one frozen pose. Extend the keyframes to the "
                  "scene end (or set the animation's \"loop\") so the motion "
                  "covers the whole performance.";
            out.push_back(std::move(diagnostic));
        }
    }

    // 2. Labels. A bare world point has no geometry under it, so the text
    // names nothing the viewer can see. An object anchor is trusted: the
    // templates deliberately anchor to empty mount groups that sit at the
    // part's pose.
    for (std::size_t i = 0; i < document.annotations.size(); ++i)
    {
        const Annotation& annotation = document.annotations[i];
        const std::string path = "/annotations/" + std::to_string(i);
        // A fixed_screen box is pinned to the stage, not to the world, so its
        // world anchor is only a formality (titles and notes use one).
        if (annotation.placement != "fixed_screen"
            && annotation.anchor.object.empty())
        {
            Diagnostic diagnostic;
            diagnostic.code = Code::FloatingAnchor;
            diagnostic.path = path + "/anchor";
            diagnostic.message = "label '" + annotation.id + "' is anchored "
                "to a bare world point with nothing drawn under it; anchor it "
                "to the part it names (anchor.object plus offset) so it "
                "cannot drift off the geometry.";
            out.push_back(std::move(diagnostic));
        }
        if (annotation.placement == "fixed_screen"
            && NamesPart(annotation.type))
        {
            Diagnostic diagnostic;
            diagnostic.code = Code::UnlinkedLabel;
            diagnostic.path = path + "/placement";
            diagnostic.message = "label '" + annotation.id + "' ("
                + annotation.type + ") names a part but placement is "
                  "fixed_screen: the box stays put while the part moves and "
                  "no leader ties them. Use world_anchored; fixed_screen is "
                  "for scene_title/annotation_note info boxes.";
            out.push_back(std::move(diagnostic));
        }
    }
    return out;
}

} // namespace klina::khse
