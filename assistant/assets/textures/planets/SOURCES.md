# planets

Equirectangular albedo maps used by `bodies3d` for the solar-system bodies.
They are the source colours, not the monochrome material library: pass
`tint: 0` so the hologram does not multiply them by the theme colour. The
material treats every one of them exactly as it treats Earth: the fresnel rim,
scanlines and glow stay on top, so a textured planet still reads as part of the
hologram.

| File | Original | Source | License |
| --- | --- | --- | --- |
| `earth.png` | `earth_atmos_2048.jpg`, 2048x1024 | NASA Blue Marble / Visible Earth, mirror `https://threejs.org/examples/textures/planets/earth_atmos_2048.jpg` | NASA public domain |
| `moon.png` | `lroc_color_poles_1k.jpg`, 1024x512 | NASA SVS 4720, `https://svs.gsfc.nasa.gov/vis/a000000/a004700/a004720/lroc_color_poles_1k.jpg` (LRO/LOLA) | NASA public domain |
| `mercury.png` | `2k_mercury.jpg`, 2048x1024 | Solar System Scope, `https://www.solarsystemscope.com/textures/` (MESSENGER mosaic) | CC BY 4.0 |
| `venus.png` | `2k_venus_atmosphere.jpg`, 2048x1024 | Solar System Scope (cloud deck, what the planet actually shows from outside) | CC BY 4.0 |
| `mars.png` | `2k_mars.jpg`, 2048x1024 | Solar System Scope | CC BY 4.0 |
| `jupiter.png` | `2k_jupiter.jpg`, 2048x1024 | Solar System Scope | CC BY 4.0 |
| `saturn.png` | `2k_saturn.jpg`, 2048x1024 | Solar System Scope | CC BY 4.0 |
| `uranus.png` | `2k_uranus.jpg`, 2048x1024 | Solar System Scope | CC BY 4.0 |
| `neptune.png` | `2k_neptune.jpg`, 2048x1024 | Solar System Scope | CC BY 4.0 |

Attribution for the CC BY 4.0 maps: "Solar System Scope"
(https://www.solarsystemscope.com/textures/), licensed CC BY 4.0
(https://creativecommons.org/licenses/by/4.0/). The pack declares CC-BY-4.0 as
a whole because it contains this material; the NASA maps remain public domain.

## Ingest

Downloads happened once, outside the repository, in `/tmp/planettex`.
Earth and Moon were resized with macOS `sips` to 512x256; the Solar System
Scope maps to 1024x512:

```sh
sips -z 256 512 -s format png earth_src.jpg --out earth.png
sips -z 512 1024 -s format png mercury.jpg  --out mercury.png   # and the rest
```

No pixel editing, colour grading, or compositing was performed. The committed
files are exactly the sips output; their sha256 values are recorded in
`manifest.json`. Runtime is offline: the renderer only reads the local PNGs.

## Projection

Every map covers longitude 0..360 by latitude -90..90 in a 2:1 equirectangular
projection. The `bodies3d` unit sphere uses the same UV convention
(`u = longitude / 2pi`, `v = 1 - latitude / pi`), so no extra UV transform is
needed. A body with `spin` rotates its map around the tilted polar axis; `tilt`
is the obliquity in degrees.

## Choosing a map

The director names the map with `texture: "planets:<name>"`. When a body has a
map it is used instead of the procedural surface; `surface` remains the
fallback for bodies the catalogue does not cover (moons, invented worlds).
This is the same path Earth has always used, which is why the catalogue is a
data file and not a shader branch: adding a body means adding a row here, not
editing the renderer.
