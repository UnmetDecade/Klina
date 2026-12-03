# Particle sprite atlas

- Pack: Kenney Particle Pack 1.1
- Author: Kenney Vleugels (https://www.kenney.nl)
- License: Creative Commons Zero 1.0 (CC0-1.0), see `LICENSE.txt`
- Original page: https://kenney.nl/assets/particle-pack
- Retrieved from the Godot-packaged mirror:
  https://github.com/Calinou/kenney-particle-pack
  (commit `ab7086639ee73be31abd87feb21bf1402d4e8144`, 2020-12-06,
  directory `addons/kenney_particle_pack`)
- Retrieved: 2026-11-26

## Files taken

Only three 512 x 512 PNG sprites are used. They were packed unchanged, side
by side, into `star_atlas.png` (1536 x 512, RGBA):

| Cell | Source file | Use |
|---|---|---|
| 0 | `star_06.png` | small four-point twinkle for bright field stars |
| 1 | `star_09.png` | four-ray flare for the nebula core, clusters and anchors |
| 2 | `light_01.png` | soft irregular glow for foreground bokeh and haze |

The pack's other sprites, vector sources and Unity package are intentionally
not included. The project does not need them and they would only inflate the
asset root.

## Runtime contract

The pack is referenced as `particles:star_atlas`. `AssetRegistry` resolves and
hashes the atlas exactly like a model file. `scene_preview --asset-check`
verifies the CC0 license, `LICENSE.txt`, file existence, the sha256, the
244,625-byte size and the 2 MB per-texture budget.

The renderer treats alpha as the mask and keeps the vertex colour, so the same
white sprite is tinted by the theme's star/particle colours.
