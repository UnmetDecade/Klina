#include "frontend/khse/KhseTemplates.h"

#include <cctype>
#include <string>

#include "frontend/khse/KhseTemplateInternal.h"

namespace klina::khse
{

namespace internal
{

// ASCII-only lowercasing: command text can be UTF-8, and bytes >= 0x80 are
// passed through untouched so CJK keywords still match.
std::string LowerAscii(const std::string& text)
{
    std::string lower = text;
    for (char& c : lower)
    {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (byte < 0x80)
        {
            c = static_cast<char>(std::tolower(byte));
        }
    }
    return lower;
}

} // namespace internal

const GeometryRegistry& DomainGeometryRegistry()
{
    static const GeometryRegistry registry = []
    {
        GeometryRegistry built;
        internal::RegisterAircraftBuilders(built);
        internal::RegisterEngineBuilders(built);
        internal::RegisterSolarBuilders(built);
        internal::RegisterAtomBuilders(built);
        internal::RegisterMachineBuilders(built);
        internal::RegisterGenericBuilders(built);
        return built;
    }();
    return registry;
}

FixedSceneResult ResolveFixedScene(const std::string& command,
                                   const FixedSceneInput& input)
{
    FixedSceneResult result;
    const std::string lower = internal::LowerAscii(command);

    // Only a device command is a fixed scene. Weather is an ordinary answer
    // whose visual the brain authors, so it falls through here.
    if (internal::MatchesDeviceCommand(lower))
    {
        result.matched = true;
        result.document.id = "home_devices";
        result.document.json = internal::BuildHomeDevicesJson(input);
        result.document.ok = !result.document.json.empty();
        if (!result.document.ok)
        {
            result.document.error = "home_devices document is empty";
        }
        return result;
    }
    return result;
}

} // namespace klina::khse
