# Texture library ingest (one-time, offline)

This directory holds the curated CC0 surface library's selection list and the
deterministic ingester. Nothing here runs at application runtime; the renderer
only reads the committed PNGs and `manifest.json` files under
`assistant/assets/textures/`.

## Sources (all CC0-1.0 / Public Domain)

| Source | License | Used for | Recorded archive |
|---|---|---|---|
| [Kenney Prototype Textures](https://kenney.nl/assets/prototype-textures) via the [ETdoFresh mirror](https://github.com/ETdoFresh/kenney.nl) | CC0-1.0 (`License.txt` in the package) | dark/light panel grids, cross-bracing, crosshair and checker patterns | mirror commit `45df48c4d45f8716216b1a9e22df0b69cd9f5932` |
| [Screaming Brain Studios Synthetic Texture Pack](https://opengameart.org/content/synthetic-texture-pack) | CC0/Public Domain (`License.txt` in the ZIP) | brushed/speckled metal, stone and concrete, burlap/canvas/knit fabric, wood, circuit boards | `sbs_-_synthetic_texture_pack_-_256x256_0.zip` |
| [Screaming Brain Studios Texture Grid Pack](https://opengameart.org/content/texture-grid-pack) | CC0/Public Domain (`License.txt` in the ZIP) | high-contrast bright-seam panel and grille grids | `sbs_-_texture_grid_pack_0.zip` |

Every source package's license file is checked by the script before any texture
is copied. The licenses are also repeated in each committed pack's
`LICENSE.txt` and `SOURCES.md`.

## One-time download (outside the repository)

```bash
mkdir -p /tmp/klina-tex-src && cd /tmp/klina-tex-src

# Kenney mirror, pinned to the commit recorded in selection.json.
git init kenney && cd kenney
git remote add origin https://github.com/ETdoFresh/kenney.nl.git
git fetch --depth 1 origin 45df48c4d45f8716216b1a9e22df0b69cd9f5932
git checkout FETCH_HEAD
cd ..

# Screaming Brain Studios ZIPs; verify the sha256 values in the pack SOURCES.md.
mkdir -p zips sbs && cd zips
curl -O https://opengameart.org/sites/default/files/sbs_-_synthetic_texture_pack_-_256x256_0.zip
curl -O https://opengameart.org/sites/default/files/sbs_-_texture_grid_pack_0.zip
cd ../sbs
unzip -q ../zips/sbs_-_synthetic_texture_pack_-_256x256_0.zip
unzip -q ../zips/sbs_-_texture_grid_pack_0.zip
```

The ZIPs and the mirror are not committed. Only the 28 curated 256x256 PNGs are.

## Build / verify

```bash
# Write the library into an asset root (the repository, or a staging copy).
python3 assistant/tools/texture_library/build_library.py \
    --kenney-root /tmp/klina-tex-src/kenney \
    --sbs-root /tmp/klina-tex-src/sbs \
    --out-root assistant/assets

# Re-run the selection against the committed tree without writing to it.
python3 assistant/tools/texture_library/build_library.py --check \
    --kenney-root /tmp/klina-tex-src/kenney \
    --sbs-root /tmp/klina-tex-src/sbs \
    --out-root assistant/assets
```

Every source is resized to 256x256 with `sips`, converted to luminance, and
contrast-normalized: the 2nd and 98th histogram percentiles map to output
levels 0.16 and 1.0, followed by gamma 0.90. The result is written as an RGB
PNG by the script's own zlib writer. This is deliberately not a byte copy: the
hologram shader multiplies the albedo by the theme colour, so an unnormalized
photographic map disappears at 1280x720. Monochrome also means the theme owns
the final hue, and source names such as `metal_blue` describe the original
material, not the rendered colour.

The pipeline is deterministic: the same inputs produce byte-identical outputs,
and the committed `manifest.json` stores sha256, byte count, width and height
for every texture. `--check` reprocesses into a temporary directory and
compares the results without writing to the asset tree.

## Budget

* 256x256 PNG per entry, 28 entries, 936,325 bytes total.
* Largest single file: 70,124 bytes (limit 300 KB).
* Addition is ~0.9 MB (limit 8 MB); `assistant/assets/` stays under 30 MB.

## Categories in `selection.json`

`panel`, `hull`, `grating`, `metal`, `stone`, `concrete`, `fabric`, `wood`,
`scifi`. The same strings are stored in each manifest entry.
