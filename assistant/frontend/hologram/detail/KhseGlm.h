#pragma once

// The two conversions every KHSE-to-renderer bridge needs. They live in their
// own header so the mesh adapter and the annotation layout share one
// implementation instead of each carrying a copy:
//
//   KhseLinearColor: document colours are sRGB bytes; the HDR target is linear.
//   KhseToGlm:       Khse Mat4 is column-major, same as glm, so it is a copy.

#include <glm/glm.hpp>

#include "frontend/khse/KhseMath.h"

namespace klina::hologram::detail
{

// sRGB 0..255 (the document colour encoding) -> linear RGB for the HDR target.
glm::vec3 KhseLinearColor(unsigned int rgb);

// Column-major KHSE matrix -> glm (both are column-major, so this is a copy).
glm::mat4 KhseToGlm(const khse::Mat4& matrix);

} // namespace klina::hologram::detail
