# Ark Pixel Font — source and license record

## Upstream

- Project: Ark Pixel Font (方舟像素字体)
- Project home: https://github.com/TakWolf/ark-pixel-font
- Author / copyright: Copyright (c) 2021, TakWolf (https://takwolf.com)
- Release / version: 2026.11.10, 12 px proportional, `zh_hans` face
- Downloaded: 2026-11-25
- Release archive:
  `https://github.com/TakWolf/ark-pixel-font/releases/download/2026.11.10/ark-pixel-font-12px-proportional-ttf-v2026.11.10.zip`
- Archive size: 37,242,834 bytes
- Archive SHA-256 (matches the digest published by GitHub for this release
  asset):
  `8c53c99ef8fa30f62d9b35bdb02532748cc098a1ccf4e9695ce4a9201379cb51`
- Extracted face: `ark-pixel-12px-proportional-zh_hans.ttf`
- Face size: 5,316,984 bytes
- Face SHA-256:
  `0db0854c854ac586bc20cfc64b53e7f1bd7dabc15ab7156d1f78c7398b86c1bc`
- License text: `LICENSE.txt`, copied verbatim from `OFL.txt` inside the same
  release archive.

Why the 12 px face: the release also contains a 10 px proportional build, but
its `zh_hans` cmap only covers 4610 code points and misses 3151 GB2312 level-1
characters. The 12 px `zh_hans` face covers 3956 of Klina's 4084 requested code
points. Both are original OFL artifacts from the official release.

The release archive and TTF are **not** stored in the runtime asset tree; they
are build-time sources only.

## License

Ark Pixel Font is licensed under the **SIL Open Font License, Version 1.1**
(OFL-1.1). OFL is accepted in Klina under the font-only exception approved by
the project owner on 2026-11-25. The exception
applies to baked text atlases; `--asset-check` still rejects OFL for model and
icon packs.

The generated atlas is a derivative work and remains under OFL-1.1. Attribution
and the full license text ship in this directory.

## Reserved Font Name check

Neither the license text (`LICENSE.txt`) nor the font's name table declares a
Reserved Font Name:

- name ID 0: `Copyright (c) 2021, TakWolf (https://takwolf.com)`
- The phrase “with Reserved Font Name …” does not appear in the license or the
  name table.

Therefore OFL §3 does not require a rename. The derived artifact is still
identified by Klina's own asset-pack name `ark-pixel` and is described as a
rasterized subset, not as the unmodified Ark Pixel font.

## Generated artifacts

Produced by `assistant/tools/font_atlas/build_atlas.py` (Pillow + fontTools,
development-time only). The runtime never loads the TTF and never links a font
rasterizer.

| File | Contents |
| --- | --- |
| `atlas.png` | 2048×2048 RGBA alpha atlas, white RGB, coverage in alpha |
| `metrics.json` | per-codepoint UVs, advance, cell size, line height, license |

Regenerate with:

```sh
python3 assistant/tools/font_atlas/build_atlas.py \
  --pack ark-pixel \
  --font /path/to/ark-pixel-12px-proportional-zh_hans.ttf
```

## Modifications and coverage

- Rasterized at 24 px, exactly 2× the 12 px design grid, so every source pixel
  becomes a 2×2 block. Coverage is thresholded at 50% to hard pixels; this
  keeps the intended chunky edge instead of an anti-aliased outline.
- 1 px padding, shelf-packed by code point for reproducible output.
- Character set: printable ASCII, CJK punctuation/fullwidth forms, common
  units and symbols, the Greek alphabet (2026-11-26), and GB2312 level-1 Hanzi
  (3755 characters).
- 4001 of 4129 requested code points are present. Missing:
  - 16 rare superscript/subscript digits and the comparison/root glyphs
    `√∞≈≠≤≥`;
  - 12 unit ligatures `㎎㎏㎖㎜㎝㎞㎡㎥` and nearby forms;
  - 114 GB2312 level-1 Hanzi (for example `券势即嗡嘎囱垦垫奖`). This is a
    coverage gap in the upstream 12 px `zh_hans` face, not a subsetting choice
    on Klina's side.
- Four of the baked cells are zero-width combining tone marks
  (U+302A–U+302D, `w` is 0). The runtime metrics parser rejects zero-width
  cells; `--asset-check` reports the baked count.
- The runtime draws a visible replacement box for a missing glyph; it never
  silently skips text. Because of this gap, the pixel face is offered as an
  alternative, not as the default.
- No colour, outline or hinting data is retained: the atlas stores coverage
  only.
