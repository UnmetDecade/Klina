#include "frontend/scene/AssetRef.h"

namespace klina::scene
{

namespace
{

constexpr std::size_t kMaxSegmentBytes = 64;

bool IsLowerAlpha(char c)
{
    return c >= 'a' && c <= 'z';
}

bool IsUpperAlpha(char c)
{
    return c >= 'A' && c <= 'Z';
}

bool IsDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool ValidSegment(std::string_view segment, bool allowUpper)
{
    if (segment.empty() || segment.size() > kMaxSegmentBytes)
    {
        return false;
    }
    for (char c : segment)
    {
        if (!IsLowerAlpha(c) && !IsDigit(c) && c != '_' && c != '-'
            && !(allowUpper && IsUpperAlpha(c)))
        {
            return false;
        }
    }
    return true;
}

} // namespace

bool IsValidAssetSegment(std::string_view segment)
{
    return ValidSegment(segment, false);
}

bool IsValidAssetName(std::string_view name)
{
    return ValidSegment(name, true);
}

bool ParseAssetRef(std::string_view text, AssetRef& out, std::string& error)
{
    error.clear();
    const std::size_t colon = text.find(':');
    if (colon == std::string_view::npos)
    {
        error = "asset reference must be pack:name";
        return false;
    }
    if (text.find(':', colon + 1) != std::string_view::npos)
    {
        error = "asset reference has more than one ':'";
        return false;
    }

    const std::string_view pack = text.substr(0, colon);
    const std::string_view name = text.substr(colon + 1);
    if (!IsValidAssetSegment(pack))
    {
        error = "asset pack must match [a-z0-9_-]{1,64}";
        return false;
    }
    if (!IsValidAssetName(name))
    {
        error = "asset name must match [A-Za-z0-9_-]{1,64}";
        return false;
    }

    out.pack = std::string(pack);
    out.name = std::string(name);
    return true;
}

bool IsSafeAssetFile(std::string_view file)
{
    if (file.empty() || file == "." || file == ".." || file.size() > 128)
    {
        return false;
    }
    for (char c : file)
    {
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!alpha && !IsDigit(c) && c != '.' && c != '_' && c != '-')
        {
            return false;
        }
    }
    return true;
}

} // namespace klina::scene
