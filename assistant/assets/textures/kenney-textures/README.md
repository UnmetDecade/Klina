# kenney-textures

Six 256x256 CC0 surface textures from Kenney Prototype Textures: panel grids,
cross-bracing, a crosshair grid and a checker plate.

- License: CC0-1.0. See `LICENSE.txt`; provenance and per-file mapping are in
  `SOURCES.md`.
- Runtime reference: `kenney-textures:<name>` (for example
  `kenney-textures:panel_grid_dark`), used through
  `asset{...,texture:"kenney-textures:panel_grid_dark",texture_scale:...}`.
- These are monochrome albedo maps multiplied by the hologram theme colour;
  the theme, not the texture, supplies the rendered hue. There are no normal,
  roughness or emissive maps in this library.
- Offline: the files are committed; no runtime download exists.
