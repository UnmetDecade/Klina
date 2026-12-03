# WenQuanYi Micro Hei — source and license record

## Upstream

- Project: WenQuanYi Micro Hei (文泉驿微米黑), version 0.2.0-beta
- Project home: https://wenq.org/wqy2/index.cgi?MicroHei
- Download URL:
  `https://downloads.sourceforge.net/project/wqy/wqy-microhei/0.2.0-beta/wqy-microhei-0.2.0-beta.tar.gz`
- Downloaded: 2026-11-25
- Archive SHA-256:
  `2802ac8023aa36a66ea6e7445854e3a078d377ffff42169341bd237871f7213e`
- Archive size: 2,418,536 bytes

The archive was extracted with `--strip-components=1` into this directory.
The original files are kept unmodified:

| File | Purpose |
| --- | --- |
| `wqy-microhei.ttc` | the font (TrueType collection) |
| `LICENSE_Apache2.txt` | Apache License 2.0 |
| `LICENSE_GPLv3.txt` | GNU GPL v3 (the upstream dual-license alternative) |
| `AUTHORS.txt` | upstream authors and copyright |
| `README.txt`, `INSTALL.txt`, `ChangeLog.txt` | upstream documentation |

## License used

Klina uses this font under the **Apache License 2.0**
(`LICENSE_Apache2.txt`), one of the two licenses offered upstream. The GPLv3
file is retained because it is part of the upstream distribution; it is not the
license Klina relies on.

The generated atlas is a derivative of the font and remains under Apache-2.0.
Attribution: Copyright (C) 2008-2009 WenQuanYi Project and contributors; see
`AUTHORS.txt`.

`LICENSE.txt` is the Apache-2.0 text selected for Klina (identical to
`LICENSE_Apache2.txt`); `--asset-check` looks for that canonical name in every
font pack. This pack is the default text atlas. The optional
`noto-sans-cjk-sc/` and `ark-pixel/` packs ship their own OFL-1.1 records.

## Generated artifacts

The product runtime does **not** read the TTC and does not link FreeType,
HarfBuzz, or any font rasterizer. The build-time tool
`assistant/tools/font_atlas/build_atlas.py` (Python + Pillow + fontTools)
produces:

| File | Contents |
| --- | --- |
| `atlas.png` | 2048×2048 RGBA alpha atlas, white RGB, coverage in alpha |
| `metrics.json` | per-codepoint UVs, advance, cell size, line height |

Regenerate with:

```sh
python3 assistant/tools/font_atlas/build_atlas.py \
  --font assistant/assets/fonts/wqy-micro-hei/wqy-microhei.ttc \
  --extra-chars '璋丞幔熵霾–−µ' \
  --preserve assistant/assets/fonts/wqy-micro-hei/metrics.json
```

`--preserve` replays the recorded packing order so existing glyph cells do
not move. The 2026-11-26 atlas was extended in place: the eight new cells
(璋, 丞, 幔, 熵, 霾, –, −, µ) were appended and every pre-existing cell is
unchanged.

## Coverage

- 24 px raster, line height 29 px, 1 px padding, shelf-packed.
- 4096 glyphs (2026-11-26: the Greek alphabet joined the base coverage; the
  same day added the product extras 璋丞幔熵霾–−µ):
  - printable ASCII (0x20–0x7E),
  - CJK punctuation (U+3000–U+303F),
  - fullwidth forms (U+FF01–U+FF5E, U+FFE0–U+FFE6),
  - common units/symbols (°, ±, ×, ÷, ‰, ℃, ℉, ≈, ≠, ≤, ≥, arrows,
    superscripts/subscripts, circled numbers, ㎡, ㎥, ㎏, ㎞, …),
  - the Greek alphabet (α–ω, Α–Ω),
  - GB2312 level-1 Hanzi: the 3755 standard common characters.
- 41 requested code points are absent from the upstream font (mostly rare
  superscript/subscript forms and rare CJK punctuation). The runtime draws a
  visible replacement box for any missing glyph; it never silently skips text.
