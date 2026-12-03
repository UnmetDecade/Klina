# klina-panels — generated hull textures

- Pack: Klina hull panels 1.0
- Author: Klina project (original work)
- License: Creative Commons Zero 1.0 (CC0-1.0), see `LICENSE.txt`
- Origin: generated offline by `generate_textures.py` in this directory
- Generated: 2026-11-26
- Network: none. The script imports only `argparse`, `struct`, `zlib` and
  `pathlib` from the Python standard library; there is no download step.

## Files

| File | Size | Dimensions | Use |
|---|---:|---|---|
| `hull_panels.png` | 32,154 B | 256 × 256 RGB | default hull/plate grid: 64 px plates, seams, rivets, brushed wear |
| `metal_grille.png` | 26,310 B | 256 × 256 RGB | denser slotted grille for machinery and vents |

SHA-256:

```
74f13e011a52b84de262be94533f1c44250dea4769cb646873e469481201b6ce  hull_panels.png
bf553c8cf835d8fb31b52cf23862698960979ada24e5e715ae390840e24fa2a5  metal_grille.png
```

## Reproduction

```
python3 assistant/assets/textures/klina-panels/generate_textures.py
```

The script writes both PNGs into its own directory. Pixel values come from an
integer hash of `(x, y, salt)`; there is no `random`, no clock and no
floating-point accumulation that could vary between machines. zlib level 9
produces the committed bytes on this toolchain. `--out DIR` lets a caller
write to a temporary directory when checking reproducibility without touching
the registered files.

## Runtime contract

Both textures are referenced as `klina-panels:<name>` from a `model` layer's
optional `texture` parameter:

```json
{"kind":"model","params":{"asset":"kenney-space:station",
                          "texture":"klina-panels:hull_panels",
                          "texture_scale":0.05}}
```

`AssetRegistry` resolves the reference through this manifest and verifies the
sha256 exactly like a model file. The true-3D hologram material samples the
texture at the mesh's authored `vt` (multiplied by `texture_scale`; pack
assets use atlas-space coordinates, so scenes tune this per model), then
multiplies by the theme colour. Untextured instances skip the sample entirely,
and a texture that fails to resolve or decode leaves the model on its original
untextured material.

## Budget

Each file is far below the 2 MB per-texture budget and the pack is 58,464 B,
far below the 8 MB pack budget. `scene_preview --asset-check` verifies both
hashes, both sizes and the pack license.
