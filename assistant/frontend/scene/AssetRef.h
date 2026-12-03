#pragma once

#include <string>
#include <string_view>

namespace klina::scene
{

// A reference into the local asset registry. The only accepted spelling is
// "pack:name"; a pack is [a-z0-9_-]{1,64} (it is a directory name), a name is
// [A-Za-z0-9_-]{1,64} because established packs use camelCase. Path separators,
// ".." and absolute paths are rejected by the character set itself, so a plan
// can never name a file outside its pack.
struct AssetRef
{
    std::string pack;
    std::string name;

    std::string Qualified() const { return pack + ":" + name; }
};

bool IsValidAssetSegment(std::string_view segment);
bool IsValidAssetName(std::string_view name);

// Parses "pack:name". `out` is left untouched on failure.
bool ParseAssetRef(std::string_view text, AssetRef& out, std::string& error);

// A manifest's `file` entry is a plain file name inside the pack directory.
// Slashes, backslashes, "." and ".." are rejected; subdirectories are not
// supported by this runtime.
bool IsSafeAssetFile(std::string_view file);

} // namespace klina::scene
