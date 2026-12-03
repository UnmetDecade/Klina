# Model library

The scene layer draws its dioramas from a small, curated set of low-poly
models. They are not used as textured meshes: the renderer only reads vertex
positions and turns triangles into the same additive hologram geometry as the
rest of the scene (filled faces plus edge lines), so every object shares the
product palette and the bloom pipeline.

## Kenney Furniture Kit

- Source: https://kenney.nl/assets/furniture-kit
- License: Creative Commons Zero (CC0 1.0), see `kenney/LICENSE.txt`
- Files taken: OBJ only. The kit's textures, MTL files and other formats are
  intentionally not included; the renderer does not sample textures.
- Models in use: walls and window, sofa, coffee table, rug, plant, floor lamp,
  wall lamp, television, speaker, side table, books, desk, monitor, keyboard,
  mouse, desk chair, wide bookcase, drawer cabinet, cardboard box.

At runtime `AssetRegistry` scans `<assets>/models/<pack>/manifest.json` under
the asset root, in order:

1. `$KLINA_ASSETS_DIR`
2. the source tree path compiled into the hologram library (`assistant/assets`)
3. `assistant/assets` relative to the working directory

Scenes reference models as `"kind": "model"` with
`"params": {"asset": "kenney:<name>", ...}`. The legacy `LoadMesh("<name>")`
call site is unchanged and resolves internally to `kenney:<name>`.

Adding a model means dropping an `.obj` here, honoring its license, adding it to
`manifest.json` (sha256, bytes, triangle count, bounds, `default_scale`), and
running `scene_preview --asset-check`. Manifests are cached at startup, so a
manifest edit needs a restart. Missing or corrupt files draw a procedural
placeholder instead of an empty frame.

## Kenney Space Kit

`kenney-space/` is a CC0 subset wired through the same registry, referenced as
`kenney-space:<name>`. It contains `LICENSE.txt`, `SOURCES.md` and a
`manifest.json` with hashes, bounds and default scales. See
`kenney-space/SOURCES.md` for the full source and license record.

## Icons

`icons/` is a separate root-level pack (`icons:name`) declared by
`icons/manifest.json`. Its 16 glyphs are drawn procedurally in
`IconRenderer.cpp`; unknown names draw a visible placeholder glyph.
