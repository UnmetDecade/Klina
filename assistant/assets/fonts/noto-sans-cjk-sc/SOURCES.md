# Noto Sans SC — source and license record

## Upstream

- Project: Noto Sans CJK / Noto Sans SC (Simplified Chinese subset)
- Project home: https://github.com/notofonts/noto-cjk
- Author / copyright: © 2014-2021 Adobe (http://www.adobe.com/), for Google Noto
- Version: Noto Sans SC Regular, font version 2.004
- Downloaded: 2026-11-25
- Source file: `Sans/SubsetOTF/SC/NotoSansSC-Regular.otf`
- Pinned download URL:
  `https://raw.githubusercontent.com/notofonts/noto-cjk/165c01b46ea533872e002e0785ff17e44f6d97d8/Sans/SubsetOTF/SC/NotoSansSC-Regular.otf`
- Source size: 8,331,336 bytes
- Source SHA-256:
  `faa6c9df652116dde789d351359f3d7e5d2285a2b2a1f04a2d7244df706d5ea9`
- License text: `LICENSE.txt`, copied verbatim from
  `Sans/LICENSE` in the same repository.

Why this file: it is the official Google/Noto repository, the SC-only regular
weight, and roughly half the size of the full multi-language OTF. The original
OTF is **not** stored in the runtime asset tree; it is a build-time source.

### Baking source used for the current atlas (2026-11-26)

The current atlas was rebaked from the pinned OTF above (present on the build
host) to add the Greek alphabet. The 2026-11-25 bake used the same Noto Sans SC
2.004 release in TTF form, taken from the LVGL test fixtures already present on
the host, because the pinned OTF could not be re-downloaded at that time:

- File: `NotoSansSC-Regular.ttf`
- Version: `2.004-H2` (name ID 5), family `Noto Sans SC`
- Size: 10,560,380 bytes
- SHA-256:
  `ae82f4e2a55e1316a55bcc1d05e9555ce08d8bda07e893b486896b626fd852ff`

The TTF and the pinned OTF share the same 2.004 outlines; the TTF bakes with
TrueType hinting, so 40 advance widths round by at most 1 px compared with an
OTF bake. The 2026-11-26 rebake uses the pinned OTF, which is now the only
source of record.

## License

Noto Sans CJK is licensed under the **SIL Open Font License, Version 1.1**
(OFL-1.1). OFL is accepted in Klina under the font-only exception approved by
the project owner on 2026-11-25. The exception
applies to baked text atlases; `--asset-check` still rejects OFL for model and
icon packs.

The generated atlas is a derivative work and remains under OFL-1.1. Attribution
and the full license text ship in this directory.

## Reserved Font Name check

The font's name table declares the upstream reserved name:

- name ID 0: `© 2014-2021 Adobe (http://www.adobe.com/), with Reserved Font
  Name 'Source'.`

OFL §3 forbids a Modified Version from using a Reserved Font Name. Klina's
derived artifact does not use `Source` in its name: it is identified by the
asset-pack name `noto-sans-cjk-sc` and described as a rasterized subset, not as
the unmodified Noto Sans SC font. No further rename is required.

## Generated artifacts

Produced by `assistant/tools/font_atlas/build_atlas.py` (Pillow + fontTools,
development-time only). The runtime never loads the OTF and never links a font
rasterizer.

| File | Contents |
| --- | --- |
| `atlas.png` | 2048×4096 RGBA alpha atlas, white RGB, coverage in alpha |
| `metrics.json` | per-codepoint UVs, advance, cell size, line height, license |

The atlas grew downward on 2026-11-27 to make room for Traditional Chinese
(see "Modifications and coverage"): the GL texture limit is 16384 px on every
target, so a second 2048-wide band costs memory but no capability.

Regenerate with:

```sh
python3 assistant/tools/font_atlas/build_atlas.py \
  --pack noto-sans-cjk-sc \
  --font /path/to/NotoSansSC-Regular.otf \
  --atlas-size 2048 --atlas-height 4096 \
  --extra-chars '璋丞幔熵霾–−µ呤嘌苷' \
  --preserve assistant/assets/fonts/noto-sans-cjk-sc/metrics.json \
  --preserve-atlas assistant/assets/fonts/noto-sans-cjk-sc/atlas.png
```

`--preserve` replays the recorded packing order so every glyph already in
use keeps its exact cell; the byte-exact 2D output depends on those cells
not moving. `--preserve-atlas` goes one step further: it copies the old
pixels verbatim, keeps each preserved glyph's recorded advance and cell,
renormalises only the v coordinate against the taller atlas, and rasterises
just the new code points in the appended band. This is the path to use when
the active FreeType/Pillow advance table differs from the one that produced
the current atlas: a full repack from scratch would move existing cells and
change the rendered output. Run the command above without
`--preserve`/`--preserve-atlas` only when intentionally repacking every
cell.

## Modifications and coverage

- Rasterized at 24 px (the same size as the WQY atlas), 1 px padding,
  shelf-packed by code point for reproducible output. The atlas is
  rectangular (2048×4096) because coverage outgrew a square page; metrics
  carry `atlas_width`/`atlas_height` and UVs are normalised per axis.
- Character set: printable ASCII, CJK punctuation/fullwidth forms, common
  units and symbols, the Greek alphabet (2026-11-26: physics answers label
  with Δ, ρ, ω, λ, θ), GB2312 level-1 Hanzi (3755 characters), Big5 level-1
  Hanzi (2026-11-27: traditional answers such as `四衝程內燃機工作循環`
  and `進氣門`/`排氣門` render without replacement boxes), plus the
  product-specific characters passed with `--extra-chars`. The current atlas
  adds 璋 (U+748B) and 丞 (U+4E1E), both GB2312 level-2, so the default font
  can render `朱元璋废丞相…` without replacement boxes. It also adds 幔 (the
  Earth's mantle in the structure diagram), 熵 (entropy answers), 霾 (haze
  weather), the micro sign µ for micrometre facts, and the typographic en
  dash/minus. U+2026 is part of the base punctuation set. The 2026-11-27
  append adds 呤 (U+5464), 嘌 (U+560C) and 苷 (U+82F7), so purine/caffeine
  answers (`咖啡因` / `腺苷` / `嘌呤`) render without replacement boxes.
- 7180 of 7196 requested code points are present. The 16 missing code points
  are rare superscript/subscript digits that this SC subset omits
  (`⁰⁵⁶⁷⁸⁹₀₁₂₃₄₅₆₇₈₉`). The runtime draws a visible replacement box for a
  missing glyph; it never silently skips text. Noto Sans SC supplies the
  Big5 glyph shapes from the same pan-CJK outlines; coverage is the
  character set, not a separate Traditional face.
- Extension is additive: the 2026-11-27 bake changed 0 of the 4124 existing
  glyph records (u/advance/absolute v all identical) and the old pixel rows
  are byte-identical; only the appended band above row 2006 differs.
- Four of the baked cells are zero-width combining tone marks
  (U+302A–U+302D, `w` is 0). The runtime metrics parser rejects zero-width
  cells; `--asset-check` reports the baked count.
- No colour, outline or hinting data is retained: the atlas stores coverage
  only.
