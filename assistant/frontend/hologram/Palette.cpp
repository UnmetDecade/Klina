#include "frontend/hologram/Palette.h"

namespace klina::hologram
{

const Palette& OrbPalette()
{
    static const Palette palette;
    return palette;
}

} // namespace klina::hologram
