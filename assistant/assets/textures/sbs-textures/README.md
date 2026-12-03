# sbs-textures

Twenty-two 256x256 CC0 surface textures from Screaming Brain Studios:

- `panel` / `grating`: bright-seam grid and checker plates (Texture Grid Pack).
- `metal`, `stone`, `concrete`, `fabric`, `wood`: photographic material grain
  (Synthetic Texture Pack).
- `scifi`: printed circuit-board traces and crosshair plating.

- License: CC0-1.0. See `LICENSE.txt`; archive hashes and the per-file
  original path are in `SOURCES.md`.
- Runtime reference: `sbs-textures:<name>` (for example
  `sbs-textures:grid_panels_2x2`), used through
  `asset{...,texture:"sbs-textures:grid_panels_2x2",texture_scale:...}`.
- These are monochrome albedo maps multiplied by the hologram theme colour;
  the theme, not the texture, supplies the rendered hue. There are no normal,
  roughness or emissive maps in this library.
- Offline: the files are committed; no runtime download exists.
