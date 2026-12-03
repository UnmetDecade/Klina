# Kenney Prototype Textures (curated surface subset)

- Source: Kenney Prototype Textures 1.0, created/distributed by Kenney.
  Original page: <https://kenney.nl/assets/prototype-textures>
- Mirror used for download: <https://github.com/ETdoFresh/kenney.nl>
  at commit `45df48c4d45f8716216b1a9e22df0b69cd9f5932`
  (`kenney_prototypetextures/`).
- License: CC0 1.0 Universal. The mirror package's `License.txt` was checked
  before ingestion; see `LICENSE.txt` in this directory.
- Retrieved: 2026-11-26.
- Processing: 1024x1024 PNG originals resized to 256x256 with `sips`, then
  converted to luminance and contrast-normalized by
  `assistant/tools/texture_library/build_library.py` (2nd..98th percentile to
  0.16..1.0, gamma 0.90). The committed maps are monochrome; the hologram
  theme supplies the rendered colour.
- Offline: this package was downloaded once during development. The
  application does not perform network requests.

## Files

| Name | Category | Use | Original path |
|---|---|---|---|
| `panel_grid_dark` | panel | two-by-two panel grid with thin bright seams | `kenney_prototypetextures/PNG/Dark/texture_01.png` |
| `panel_grid_light` | panel | two-by-two panel grid with broad plates for hull sections | `kenney_prototypetextures/PNG/Light/texture_01.png` |
| `panel_braces_dark` | hull | diagonal cross-braced frame for structural hull sections | `kenney_prototypetextures/PNG/Dark/texture_05.png` |
| `panel_braces_light` | hull | diagonal cross-braced frame for structural hull sections | `kenney_prototypetextures/PNG/Light/texture_05.png` |
| `panel_cross_dark` | grating | crosshair alignment grid for machinery panels | `kenney_prototypetextures/PNG/Dark/texture_03.png` |
| `panel_checker_dark` | grating | small checker plate pattern for walkways and grilles | `kenney_prototypetextures/PNG/Dark/texture_07.png` |

The authoritative size, byte count and sha256 for every file is in
`manifest.json`.
