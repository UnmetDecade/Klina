#!/usr/bin/env python3
"""Generate the klina-panels texture pack deterministically.

Everything here is integer arithmetic over pixel coordinates; there is no
random source, no clock and no third-party Python package. Running the script
twice produces byte-identical PNGs, and the manifest's sha256 values are the
hashes of exactly those bytes.

Usage:
    python3 generate_textures.py            # write into this directory
    python3 generate_textures.py --out DIR  # write into DIR instead

The two textures are 256x256 RGB:
  hull_panels.png   bright panel grid with seams, rivets and brushed wear
  metal_grille.png  dark slotted grille with lit ribs and bolts

The hologram material multiplies these by the theme colour and keeps its
scanlines/fresnel rim, so the textures are deliberately near-neutral and
bright rather than fully lit albedo maps.
"""

import argparse
import struct
import zlib
from pathlib import Path

SIZE = 256


def _hash(x: int, y: int, salt: int) -> int:
    n = (x * 374761393 + y * 668265263 + salt * 1442695041) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return (n ^ (n >> 16)) & 0xFFFFFFFF


def _unit(x: int, y: int, salt: int) -> float:
    """Deterministic 0..1 value, stable across runs and Python versions."""
    return _hash(x, y, salt) / 4294967295.0


def _clamp(value: int) -> int:
    return 0 if value < 0 else (255 if value > 255 else value)


def _shade(base: int, delta: int) -> tuple[int, int, int]:
    value = _clamp(base + delta)
    # A slight cool cast keeps the neutral texture from fighting the orange
    # theme tint; the shader multiplies the theme colour on top.
    return (value, value, _clamp(value + 4))


def hull_panels() -> list[bytes]:
    rows: list[bytes] = []
    for y in range(SIZE):
        row = bytearray()
        for x in range(SIZE):
            panel_x = x // 64
            panel_y = y // 64
            base = 198 + int(12.0 * (_unit(panel_x, panel_y, 1) - 0.5))
            # Brushed metal: fine horizontal variation, quantised so zlib can
            # still compress the image.
            brushed = (int(_unit(x // 2, y, 2) * 8.0) - 4)
            value = base + brushed

            local_x = x % 64
            local_y = y % 64
            if local_x < 2 or local_y < 2:
                value = 96 + int(_unit(x, y, 3) * 10.0)
            elif local_x < 4 or local_y < 4:
                value = 232
            else:
                # A soft inner bevel makes each panel read as a separate plate.
                edge = min(local_x - 4, 63 - local_x,
                           local_y - 4, 63 - local_y)
                if edge < 5:
                    value += (5 - edge) * 2

            # Rivets at the four inner corners of every panel.
            for rivet_x, rivet_y in ((9, 9), (54, 9), (9, 54), (54, 54)):
                dx = local_x - rivet_x
                dy = local_y - rivet_y
                distance = dx * dx + dy * dy
                if distance <= 6:
                    if dx + dy < 0:
                        value = 240
                    else:
                        value = 118
                elif distance <= 12:
                    value -= 8

            # A sparse deterministic scratch every few panels.
            if (panel_x * 7 + panel_y * 11) % 5 == 0:
                scratch = (x * 3 + y * 11) % 97
                if scratch < 2 and 10 < local_y < 54:
                    value -= 34

            row.extend(_shade(value, 0))
        rows.append(bytes(row))
    return rows


def metal_grille() -> list[bytes]:
    rows: list[bytes] = []
    for y in range(SIZE):
        row = bytearray()
        for x in range(SIZE):
            # Dark recessed slot with a faint dust gradient.
            base = 58 + int(10.0 * (_unit(x // 4, y // 4, 11) - 0.5))
            local_x = x % 64
            local_y = y % 32

            # Vertical support every 64 px, lit from the left.
            if local_x < 7:
                base = 150 + int(45.0 * (1.0 - local_x / 7.0))
            elif local_x < 10:
                base = 105
            # Horizontal slat every 32 px: bright top lip, shadow below.
            if local_y < 3:
                base = 214 - local_y * 8
            elif local_y < 9:
                base = 148 - (local_y - 3) * 7
            elif local_y < 12:
                base = 78

            # Bolts at rib/slat intersections, with a light upper-left face.
            bolt_x = 4
            bolt_y = 16
            dx = local_x - bolt_x
            dy = local_y - bolt_y
            distance = dx * dx + dy * dy
            if distance <= 9:
                base = 205 if dx + dy < 0 else 128
            elif distance <= 16:
                base -= 12

            # Fine deterministic grime inside the recess.
            if local_x >= 10 and local_y >= 12:
                base += int(_unit(x, y, 12) * 9.0) - 5

            colour = _shade(base, -4)
            row.extend(colour)
        rows.append(bytes(row))
    return rows


def write_png(path: Path, rows: list[bytes]) -> None:
    height = len(rows)
    width = len(rows[0]) // 3
    raw = b"".join(b"\x00" + row for row in rows)
    compressed = zlib.compress(raw, 9)

    def chunk(kind: bytes, payload: bytes) -> bytes:
        return (struct.pack(">I", len(payload)) + kind + payload
                + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF))

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", compressed)
        + chunk(b"IEND", b"")
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default=str(Path(__file__).resolve().parent),
                        help="output directory (default: script directory)")
    args = parser.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    write_png(out / "hull_panels.png", hull_panels())
    write_png(out / "metal_grille.png", metal_grille())
    print(f"wrote {out / 'hull_panels.png'}")
    print(f"wrote {out / 'metal_grille.png'}")


if __name__ == "__main__":
    main()
