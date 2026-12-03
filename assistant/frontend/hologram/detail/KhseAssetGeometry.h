#pragma once

// Bridge between the KHSE scene protocol and the offline AssetRegistry.
//
// A scene document references a local, vetted asset as "pack:name" inside
// geometry.asset. This helper resolves every such reference through the same
// manifest/license/SHA-256 checked registry the fixed scenes use, converts the
// OBJ mesh into the KHSE renderer-neutral MeshData, and registers it under the
// document's own asset string. Compile() then finds it like any procedural
// asset, so scene documents never carry mesh bytes or file paths.
//
// There is no network access here and no fallback to an arbitrary file: an
// unknown, unlicensed or unparsable reference fails the whole scene with an
// error naming the object.

#include <string>

#include "frontend/khse/KhseDocument.h"
#include "frontend/khse/KhseRuntime.h"

namespace klina::hologram::detail
{

// Prepends the domain procedural builders and every geometry.asset the
// document references. Returns false with `error` set on the first asset that
// cannot be resolved or parsed.
bool LoadKhseAssets(const khse::Document& document,
                    khse::GeometryRegistry& registry, std::string& error);

// Convenience: a copy of the domain registry with the document's assets.
bool BuildKhseGeometryRegistry(const khse::Document& document,
                               khse::GeometryRegistry& out,
                               std::string& error);

} // namespace klina::hologram::detail
