#include "frontend/hologram/detail/KhseGlm.h"

#include <cmath>
#include <cstring>

#include <glm/gtc/type_ptr.hpp>

namespace klina::hologram::detail
{
namespace
{

float SrgbToLinear(float channel)
{
    if (channel <= 0.04045f)
    {
        return channel / 12.92f;
    }
    return std::pow((channel + 0.055f) / 1.055f, 2.4f);
}

} // namespace

glm::vec3 KhseLinearColor(unsigned int rgb)
{
    const float r = static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(rgb & 0xFFu) / 255.0f;
    return glm::vec3(SrgbToLinear(r), SrgbToLinear(g), SrgbToLinear(b));
}

glm::mat4 KhseToGlm(const khse::Mat4& matrix)
{
    glm::mat4 out(1.0f);
    std::memcpy(glm::value_ptr(out), matrix.m, sizeof(float) * 16u);
    return out;
}

} // namespace klina::hologram::detail
