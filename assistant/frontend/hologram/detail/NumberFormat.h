#pragma once

// Single numeric formatter for every chart label and HUD value. It is a pure
// function of the value so the renderers cannot drift: 363000 renders as
// "36.3万", 384000 as "38.4万", and a value never reaches the screen in
// scientific notation ("3.84e+05" was a real incident).
//
// Chinese prose is the primary context, so magnitudes at or above 10,000 use
// the 万/亿 scale with at most one decimal. Smaller values keep plain decimal
// digits with trailing zeros removed. Very small values still render as plain
// decimals (down to six places) rather than switching to an exponent.

#include <cmath>
#include <cstdio>
#include <string>

namespace klina::hologram::detail
{

inline std::string FormatCompact(double value)
{
    if (!std::isfinite(value))
    {
        return "0";
    }
    if (std::fabs(value) < 0.0000005)
    {
        value = 0.0;
    }

    const double magnitude = std::fabs(value);
    if (magnitude >= 10000.0)
    {
        const bool useYi = magnitude >= 99999999.5;
        const double divisor = useYi ? 100000000.0 : 10000.0;
        const char* unit = useYi ? "\xE4\xBA\xBF" : "\xE4\xB8\x87"; // 亿/万
        char buffer[64] = {};
        std::snprintf(buffer, sizeof(buffer), "%.1f", value / divisor);
        std::string text = buffer;
        while (!text.empty() && text.back() == '0')
        {
            text.pop_back();
        }
        if (!text.empty() && text.back() == '.')
        {
            text.pop_back();
        }
        return text + unit;
    }

    char buffer[64] = {};
    if (magnitude >= 1.0)
    {
        std::snprintf(buffer, sizeof(buffer), "%.2f", value);
    }
    else
    {
        std::snprintf(buffer, sizeof(buffer), "%.6f", value);
    }
    std::string text = buffer;
    while (!text.empty() && text.back() == '0')
    {
        text.pop_back();
    }
    if (!text.empty() && text.back() == '.')
    {
        text.pop_back();
    }
    return text.empty() ? std::string("0") : text;
}

} // namespace klina::hologram::detail
