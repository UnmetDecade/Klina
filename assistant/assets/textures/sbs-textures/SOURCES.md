# Screaming Brain Studios surface textures (curated subset)

- Author: Screaming Brain Studios
  (<https://opengameart.org/users/screaming-brain-studios>).
- License: CC0 1.0 Universal / Public Domain. Both source ZIPs contain a
  `License.txt` with the same CC0 statement; it was checked before ingestion.
  See `LICENSE.txt` in this directory.
- Retrieved: 2026-11-26.
- Processing: each native 256x256 PNG is resized (a no-op at 256x256),
  converted to luminance and contrast-normalized by
  `assistant/tools/texture_library/build_library.py` (2nd..98th percentile to
  0.16..1.0, gamma 0.90). The committed maps are monochrome; the hologram
  theme supplies the rendered colour. Names follow the source packs.
- Offline: downloaded once during development; the application never performs
  network requests.

## Source archives

| Pack | URL | ZIP | ZIP sha256 |
|---|---|---|---|
| Synthetic Texture Pack | <https://opengameart.org/content/synthetic-texture-pack> | `sbs_-_synthetic_texture_pack_-_256x256_0.zip` (16,597,316 B) | `3e5f325c9f1840b6e54838bfaa4df440c17d5a9554fb01f976c435b3e19f76cf` |
| Texture Grid Pack | <https://opengameart.org/content/texture-grid-pack> | `sbs_-_texture_grid_pack_0.zip` (91,761 B) | `ab921a59f248aa11d8556f132f6431b97c5a88b6b348d425c4119d0bfd99e4cb` |

## Files

| Name | Category | Use | Original path |
|---|---|---|---|
| `grid_panels_2x2` | panel | two-by-two bright-seam panel grid on dark plating | `grid/256x256/Gray/Prototype_Grid_Gray_02-256x256.png` |
| `grid_panels_4x4` | panel | four-by-four bright-seam panel grid on dark plating | `grid/256x256/Gray/Prototype_Grid_Gray_03-256x256.png` |
| `grid_panels_8x8` | grating | eight-by-eight fine panel grid for dense plating | `grid/256x256/Gray/Prototype_Grid_Gray_04-256x256.png` |
| `grid_checker` | grating | alternating checker plate for floors and grilles | `grid/256x256/Gray/Prototype_Grid_Gray_06-256x256.png` |
| `grid_fine_mesh` | grating | dense four-by-four mesh grid for vent covers | `grid/256x256/Gray/Prototype_Grid_Gray_10-256x256.png` |
| `grid_crosshair` | scifi | crosshair alignment marks on dark sci-fi plating | `grid/256x256/Gray/Prototype_Grid_Gray_11-256x256.png` |
| `metal_brushed` | metal | neutral brushed steel with fine horizontal grain | `synthetic256/256x256/Metal/Synth-Metal_06-256x256.png` |
| `metal_speckle` | metal | speckled cast metal with pitted grain | `synthetic256/256x256/Metal/Synth-Metal_10-256x256.png` |
| `metal_blue` | metal | galvanised metal sheet with fine crystalline grain | `synthetic256/256x256/Metal/Synth-Metal_14-256x256.png` |
| `metal_dark` | metal | worn steel plating for heavy machinery | `synthetic256/256x256/Metal/Synth-Metal_15-256x256.png` |
| `stone_rough` | stone | rough basalt surface with coarse pitting | `synthetic256/256x256/Stone/Synth-Stone_03-256x256.png` |
| `concrete_smooth` | concrete | smooth poured concrete with soft mottling | `synthetic256/256x256/Stone/Synth-Stone_08-256x256.png` |
| `concrete_gray` | concrete | cracked concrete with fine aggregate | `synthetic256/256x256/Stone/Synth-Stone_09-256x256.png` |
| `concrete_plain` | concrete | flat minimal concrete for clean structures | `synthetic256/256x256/Stone/Synth-Stone_13-256x256.png` |
| `fabric_burlap` | fabric | woven burlap weave for seats and padding | `synthetic256/256x256/Fabric/Synth-Fabric_06-256x256.png` |
| `fabric_gray` | fabric | coarse canvas weave | `synthetic256/256x256/Fabric/Synth-Fabric_09-256x256.png` |
| `fabric_blue` | fabric | fine knitted cloth weave | `synthetic256/256x256/Fabric/Synth-Fabric_05-256x256.png` |
| `wood_gray` | wood | weathered timber grain | `synthetic256/256x256/Wood/Synth-Wood_01-256x256.png` |
| `wood_dark` | wood | dark-stained wood grain | `synthetic256/256x256/Wood/Synth-Wood_10-256x256.png` |
| `wood_oak` | wood | oak grain for furniture and trim | `synthetic256/256x256/Wood/Synth-Wood_14-256x256.png` |
| `circuit_green` | scifi | printed circuit traces for glowing equipment | `synthetic256/256x256/Misc/Synth-Misc_03-256x256.png` |
| `circuit_red` | scifi | dense circuit board traces for glowing equipment | `synthetic256/256x256/Misc/Synth-Misc_13-256x256.png` |

The authoritative size, byte count and sha256 for every file is in
`manifest.json`.
