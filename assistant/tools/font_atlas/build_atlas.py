#!/usr/bin/env python3
"""Build a runtime CJK text atlas for one font pack.

This is a development-time tool only. The product runtime loads the generated
PNG + metrics.json and never links a font rasterizer or reads the TTF/TTC/OTF.

The coverage is deliberately bounded and identical for every pack:

* printable ASCII,
* CJK punctuation and fullwidth forms,
* common units and symbols used by the readout primitives,
* GB2312 level-1 Hanzi (3755 standard "common" characters),
* Big5 level-1 Hanzi (5495 traditional "common" characters).

`--extra-chars` appends product-specific characters to that base coverage
without changing it for every pack (for example the level-2 Hanzi in a demo
scene). The base coverage stays stable so atlases remain comparable.

`--preserve <metrics.json>` extends an existing atlas instead of repacking it:
the recorded codepoints are replayed in their old packing order, so every
character already in use keeps its exact cell, so existing rendered frames
stay byte-identical. New characters are appended on fresh shelves.

The font pack presets select the output directory, the license recorded in
metrics.json and whether glyphs are thresholded to hard pixels (pixel fonts).
The original font file is never written into the runtime asset tree: it stays a
baking source outside the repository, and only the atlas/metrics/license/source
records are kept under assistant/assets/fonts/<pack>/.

Outputs (written to the pack directory by default):

    atlas.png      alpha atlas (white RGB, coverage in alpha); the default is
                   2048x2048, and --atlas-height grows it downward without
                   moving any cell (2048x4096 fits the Simplified + traditional
                   coverage at 24 px)
    metrics.json   per-codepoint UVs, advance and cell size

Requires Pillow and fontTools (``pip install pillow fonttools``).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFont
from fontTools.ttLib import TTCollection, TTFont


# Per-font-pack baking policy. `size` is the raster pixel size: 24 px for the
# outline faces (same as the original WQY atlas) and 24 px for Ark Pixel, i.e.
# exactly 2x its 12 px design grid, so every source pixel stays a 2x2 block.
PACKS: dict[str, dict[str, object]] = {
    "wqy-micro-hei": {
        "license": "Apache-2.0",
        "pixel_mode": False,
        "size": 24,
    },
    "noto-sans-cjk-sc": {
        "license": "OFL-1.1",
        "pixel_mode": False,
        "size": 24,
    },
    "ark-pixel": {
        "license": "OFL-1.1",
        "pixel_mode": True,
        "size": 24,
    },
}
DEFAULT_PACK = "noto-sans-cjk-sc"


def gb2312_level1() -> list[str]:
    """The 3755 level-1 GB2312 Hanzi, ordered by GB2312 code."""
    characters: list[str] = []
    for first in range(0xB0, 0xD8):
        for second in range(0xA1, 0xFF):
            try:
                characters.append(bytes((first, second)).decode("gb2312"))
            except UnicodeDecodeError:
                continue
    return characters


def big5_level1() -> list[str]:
    """The 5495 level-1 Big5 Hanzi, ordered by Big5 code.

    Traditional Chinese answers use these forms (內, 機, 氣, 門, 衝, 循環),
    which the Simplified-only GB2312 table leaves out and the runtime would
    otherwise draw as replacement boxes.
    """
    characters: list[str] = []
    for first in range(0xA4, 0xC7):
        for second in list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF)):
            try:
                characters.append(bytes((first, second)).decode("big5"))
            except UnicodeDecodeError:
                continue
    return characters


def requested_codepoints(extra_chars: str = "") -> list[int]:
    codepoints: set[int] = set()

    # Printable ASCII.
    codepoints.update(range(0x20, 0x7F))

    # CJK punctuation, ideographic space and fullwidth forms.
    codepoints.update(range(0x3000, 0x3040))
    codepoints.update(range(0xFF01, 0xFF5F))
    codepoints.update(range(0xFFE0, 0xFFE7))

    # General punctuation used in Chinese prose: curly
    # quotes, em dash and the horizontal ellipsis. These sit outside
    # U+3000-U+303F, so the runtime's truncation ellipsis would otherwise
    # always take the drawn-dots fallback.
    codepoints.update(ord(character) for character in "—…“”‘’")

    # Units and symbols that show up in assistant answers and readouts.
    extra = (
        "°±×÷·‰′″℃℉≈≠≤≥→←↑↓↔√∞πΩμ"
        "㎡㎥㎏㎞㎝㎜㎎㎖№"
        "⁰¹²³⁴⁵⁶⁷⁸⁹₀₁₂₃₄₅₆₇₈₉"
        "①②③④⑤⑥⑦⑧⑨⑩"
        # The Greek alphabet: physics and maths answers label with Δ, ρ, ω,
        # λ, θ and their relatives, and a missing glyph draws a visible box.
        "αβγδεζηθικλμνξοπρστυφχψω"
        "ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥΦΧΨΩ"
    )
    codepoints.update(ord(character) for character in extra)

    codepoints.update(ord(character) for character in gb2312_level1())
    codepoints.update(ord(character) for character in big5_level1())

    # Product-specific characters, for example to widen a scene demo beyond
    # GB2312 level 1. Newlines and whitespace are ignored.
    codepoints.update(ord(character) for character in extra_chars
                      if not character.isspace())
    return sorted(codepoints)


def load_face(path: str, index: int):
    """Returns the face for a TTC/OTC collection or a single TTF/OTF."""
    if path.lower().endswith((".ttc", ".otc")):
        return TTCollection(path).fonts[index]
    return TTFont(path)


def font_names(path: str, index: int) -> tuple[str, set[int]]:
    """Reads the face's name and cmap with fontTools."""
    face = load_face(path, index)
    name = os.path.basename(path)
    for record in face["name"].names:
        if record.nameID == 1:
            try:
                name = record.toUnicode()
                break
            except UnicodeDecodeError:
                continue
    covered = set(face.getBestCmap().keys())
    return name, covered


def write_outputs(atlas: "Image.Image",
                  glyphs: dict[str, dict[str, float]],
                  out_dir: str,
                  pack: str,
                  family: str,
                  license_name: str,
                  pixel_mode: bool,
                  pixel_size: int,
                  line_height: int,
                  ascent: int,
                  descent: int,
                  atlas_width: int,
                  atlas_height: int,
                  padding: int,
                  used_height: int,
                  requested: list[int],
                  missing: list[int]) -> None:
    os.makedirs(out_dir, exist_ok=True)
    atlas_path = os.path.join(out_dir, "atlas.png")
    metrics_path = os.path.join(out_dir, "metrics.json")
    atlas.save(atlas_path, optimize=True)
    with open(atlas_path, "rb") as atlas_file:
        atlas_digest = hashlib.sha256(atlas_file.read()).hexdigest()

    metrics = {
        "pack": pack,
        "font": family,
        "license": license_name,
        "atlas": "atlas.png",
        "atlas_sha256": atlas_digest,
        "atlas_size": atlas_width,
        "atlas_width": atlas_width,
        "atlas_height": atlas_height,
        "size": pixel_size,
        "line_height": line_height,
        "ascent": ascent,
        "descent": descent,
        "padding": padding,
        "pixel_mode": pixel_mode,
        "count": len(glyphs),
        "generated_by": "assistant/tools/font_atlas/build_atlas.py",
        "glyphs": glyphs,
    }
    with open(metrics_path, "w", encoding="utf-8") as handle:
        json.dump(metrics, handle, ensure_ascii=False, separators=(",", ":"))

    print(f"pack:        {pack}")
    print(f"font:        {family}")
    print(f"license:     {license_name}")
    print(f"atlas:       {atlas_width}x{atlas_height}, used height {used_height}")
    print(f"glyphs:      {len(glyphs)} (requested {len(requested)}, "
          f"missing {len(missing)})")
    if missing:
        preview = "".join(chr(cp) for cp in missing[:20])
        print(f"missing:     {preview}")
    print(f"wrote:       {atlas_path}")
    print(f"wrote:       {metrics_path}")


def build_extended(font,
                   family: str,
                   covered: set[int],
                   previous: dict,
                   old_atlas_path: str,
                   out_dir: str,
                   pack: str,
                   pixel_size: int,
                   atlas_width: int,
                   atlas_height: int,
                   padding: int,
                   license_name: str,
                   pixel_mode: bool,
                   extra_chars: str,
                   ascent: int,
                   descent: int,
                   line_height: int) -> None:
    """Appends characters to an existing atlas without touching old cells.

    `--preserve` alone only replays the *order* of the old glyphs; the new
    bake still recomputes every advance with the local Pillow, and a different
    FreeType/Pillow version rounds advances differently, which would move every
    cell and change every rendered frame. This path instead copies the old atlas
    pixels verbatim, keeps the recorded advance and cell of each preserved
    codepoint, and rasterizes only the characters that were not there before.
    """
    old_width = int(previous.get("atlas_width",
                                 previous.get("atlas_size", 0)))
    old_height = int(previous.get("atlas_height",
                                  previous.get("atlas_size", 0)))
    if old_width != atlas_width:
        raise SystemExit(
            "--preserve needs the same atlas width; only --atlas-height may "
            "grow, because a wider atlas would re-wrap every shelf")
    old_padding = int(previous.get("padding", padding))
    old_line_height = float(previous.get("line_height", line_height))
    old_glyphs: dict[str, dict[str, float]] = previous["glyphs"]

    old_atlas = Image.open(old_atlas_path).convert("RGBA")
    if old_atlas.size != (old_width, old_height):
        raise SystemExit(
            f"preserved atlas is {old_atlas.size}, metrics say "
            f"{old_width}x{old_height}")

    kept = {int(key, 16) for key in old_glyphs}
    requested = requested_codepoints(extra_chars)
    missing = [cp for cp in requested if cp not in covered]
    appended = [cp for cp in requested if cp not in kept and cp in covered]

    used_bottom = 0
    for record in old_glyphs.values():
        used_bottom = max(used_bottom,
                          int(round(record["v1"] * old_height)) + old_padding)

    cells: list[tuple[int, float, int, int]] = []
    for codepoint in appended:
        advance = float(font.getlength(chr(codepoint)))
        cell_width = int(math.ceil(advance)) + padding * 2
        cell_height = int(old_line_height) + padding * 2
        cells.append((codepoint, advance, cell_width, cell_height))

    positions: list[tuple[int, float, int, int, int, int]] = []
    x = 0
    y = used_bottom
    row_height = 0
    for codepoint, advance, cell_width, cell_height in cells:
        if x + cell_width > atlas_width:
            x = 0
            y += row_height
            row_height = 0
        if y + cell_height > atlas_height:
            raise SystemExit(
                f"atlas {atlas_width}x{atlas_height} is too small at "
                f"{pixel_size}px; reduce the coverage or use a larger atlas")
        positions.append((codepoint, advance, cell_width, cell_height, x, y))
        x += cell_width
        row_height = max(row_height, cell_height)
    used_height = y + row_height

    coverage = Image.new("L", (atlas_width, atlas_height), 0)
    coverage.paste(old_atlas.getchannel("A"), (0, 0))
    if positions:
        draw = ImageDraw.Draw(coverage)
        for codepoint, _advance, _cw, _ch, cell_x, cell_y in positions:
            draw.text((cell_x + padding, cell_y + padding), chr(codepoint),
                      font=font, fill=255, anchor="la")
        if pixel_mode:
            band = coverage.crop(
                (0, used_bottom, atlas_width, atlas_height))
            band = band.point(lambda value: 255 if value >= 128 else 0)
            coverage.paste(band, (0, used_bottom))

    white = Image.new("L", (atlas_width, atlas_height), 255)
    atlas = Image.merge("RGBA", (white, white, white, coverage))

    glyphs: dict[str, dict[str, float]] = {}
    for key, record in old_glyphs.items():
        out = dict(record)
        # The width is unchanged, so u0/u1 stay exact; the height doubled (or
        # grew), so v is renormalized against the new height while the texel
        # row stays where it was.
        out["v0"] = round(round(record["v0"] * old_height) / atlas_height, 8)
        out["v1"] = round(round(record["v1"] * old_height) / atlas_height, 8)
        glyphs[key] = out
    for codepoint, advance, _cw, _ch, cell_x, cell_y in positions:
        content_x = cell_x + padding
        content_y = cell_y + padding
        glyphs[f"0x{codepoint:04X}"] = {
            "u0": round(content_x / atlas_width, 8),
            "v0": round(content_y / atlas_height, 8),
            "u1": round((content_x + advance) / atlas_width, 8),
            "v1": round((content_y + old_line_height) / atlas_height, 8),
            "advance": round(advance, 4),
            "w": round(advance, 4),
            "h": float(old_line_height),
            "bearing_x": 0.0,
            "bearing_y": 0.0,
        }

    requested_all = list(kept) + appended
    write_outputs(atlas, glyphs, out_dir, pack, family, license_name,
                  pixel_mode, pixel_size, int(old_line_height), ascent,
                  descent, atlas_width, atlas_height, padding, used_height,
                  requested_all, missing)


def build(font_path: str,
          out_dir: str,
          pack: str,
          font_index: int,
          pixel_size: int,
          atlas_width: int,
          atlas_height: int,
          padding: int,
          license_name: str,
          pixel_mode: bool,
          extra_chars: str,
          preserve: str = "",
          preserve_atlas: str = "") -> None:
    font = ImageFont.truetype(font_path, pixel_size, index=font_index)
    ascent, descent = font.getmetrics()
    line_height = ascent + descent
    family, covered = font_names(font_path, font_index)

    if preserve:
        with open(preserve, encoding="utf-8") as handle:
            previous = json.load(handle)
        source_atlas = preserve_atlas or os.path.join(
            os.path.dirname(os.path.abspath(preserve)), "atlas.png")
        if not os.path.isfile(source_atlas):
            raise SystemExit(f"preserved atlas not found: {source_atlas}")
        build_extended(font, family, covered, previous, source_atlas, out_dir,
                       pack, pixel_size, atlas_width, atlas_height, padding,
                       license_name, pixel_mode, extra_chars, ascent, descent,
                       line_height)
        return

    requested = requested_codepoints(extra_chars)
    available = [codepoint for codepoint in requested if codepoint in covered]
    missing = [codepoint for codepoint in requested if codepoint not in covered]

    cells: list[tuple[int, float, int, int]] = []
    for codepoint in available:
        character = chr(codepoint)
        advance = float(font.getlength(character))
        cell_width = int(math.ceil(advance)) + padding * 2
        cell_height = line_height + padding * 2
        cells.append((codepoint, advance, cell_width, cell_height))

    # Shelf packing, sorted by codepoint for reproducible output.
    positions: list[tuple[int, float, int, int, int, int]] = []
    x = 0
    y = 0
    row_height = 0
    for codepoint, advance, cell_width, cell_height in cells:
        if x + cell_width > atlas_width:
            x = 0
            y += row_height
            row_height = 0
        if y + cell_height > atlas_height:
            raise SystemExit(
                f"atlas {atlas_width}x{atlas_height} is too small at "
                f"{pixel_size}px; reduce the coverage or use a larger atlas")
        positions.append((codepoint, advance, cell_width, cell_height, x, y))
        x += cell_width
        row_height = max(row_height, cell_height)
    used_height = y + row_height

    coverage = Image.new("L", (atlas_width, atlas_height), 0)
    draw = ImageDraw.Draw(coverage)
    for codepoint, _advance, _cw, _ch, cell_x, cell_y in positions:
        draw.text((cell_x + padding, cell_y + padding), chr(codepoint),
                  font=font, fill=255, anchor="la")
    if pixel_mode:
        # Pixel faces are drawn with an outline rasterizer, so threshold the
        # coverage back to hard pixels. At 2x the design grid this yields exact
        # 2x2 blocks; linear atlas filtering at runtime then keeps the chunky
        # look instead of blurring an anti-aliased edge.
        coverage = coverage.point(lambda value: 255 if value >= 128 else 0)

    white = Image.new("L", (atlas_width, atlas_height), 255)
    atlas = Image.merge("RGBA", (white, white, white, coverage))

    glyphs: dict[str, dict[str, float]] = {}
    for codepoint, advance, _cw, _ch, cell_x, cell_y in positions:
        content_x = cell_x + padding
        content_y = cell_y + padding
        glyphs[f"0x{codepoint:04X}"] = {
            "u0": round(content_x / atlas_width, 8),
            "v0": round(content_y / atlas_height, 8),
            "u1": round((content_x + advance) / atlas_width, 8),
            "v1": round((content_y + line_height) / atlas_height, 8),
            "advance": round(advance, 4),
            "w": round(advance, 4),
            "h": float(line_height),
            "bearing_x": 0.0,
            "bearing_y": 0.0,
        }

    write_outputs(atlas, glyphs, out_dir, pack, family, license_name,
                  pixel_mode, pixel_size, line_height, ascent, descent,
                  atlas_width, atlas_height, padding, used_height, requested,
                  missing)


def main() -> int:
    here = os.path.dirname(os.path.abspath(__file__))
    assets = os.path.normpath(os.path.join(here, "..", "..", "assets"))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", choices=sorted(PACKS), default=DEFAULT_PACK,
                        help="font pack preset (default: noto-sans-cjk-sc)")
    parser.add_argument("--font", required=True,
                        help="path to the baking source (.ttc/.otc/.ttf/.otf)")
    parser.add_argument("--out", default=None,
                        help="output directory (default: assets/fonts/<pack>)")
    parser.add_argument("--font-index", type=int, default=0)
    parser.add_argument("--size", type=int, default=None,
                        help="raster pixel size (default: per-pack preset)")
    parser.add_argument("--atlas-size", type=int, default=2048,
                        help="atlas width in pixels (default: 2048)")
    parser.add_argument("--atlas-height", type=int, default=0,
                        help="atlas height in pixels (default: same as width; "
                             "growing only the height keeps every existing "
                             "cell at its old place under --preserve)")
    parser.add_argument("--padding", type=int, default=1)
    parser.add_argument("--license", default=None,
                        help="license recorded in metrics.json")
    parser.add_argument("--pixel-mode", action="store_true",
                        help="threshold glyph coverage to hard pixels")
    parser.add_argument("--extra-chars", default="",
                        help="additional characters to bake on top of the "
                             "standard coverage")
    parser.add_argument("--preserve", default="",
                        help="metrics.json of an existing atlas to extend: "
                             "old glyph cells keep their exact position and "
                             "only new characters are appended")
    parser.add_argument("--preserve-atlas", default="",
                        help="atlas.png that belongs to --preserve (default: "
                             "atlas.png next to the metrics file)")
    arguments = parser.parse_args()

    preset = PACKS[arguments.pack]
    out_dir = arguments.out or os.path.join(assets, "fonts", arguments.pack)
    pixel_size = arguments.size or int(preset["size"])
    license_name = arguments.license or str(preset["license"])
    pixel_mode = bool(preset["pixel_mode"]) or arguments.pixel_mode

    if not os.path.isfile(arguments.font):
        parser.error(f"font not found: {arguments.font}")
    build(arguments.font, out_dir, arguments.pack, arguments.font_index,
          pixel_size, arguments.atlas_size,
          arguments.atlas_height or arguments.atlas_size, arguments.padding,
          license_name, pixel_mode, arguments.extra_chars,
          arguments.preserve, arguments.preserve_atlas)
    return 0


if __name__ == "__main__":
    sys.exit(main())
