#!/usr/bin/env python3
"""Deterministic offline ingester for the curated CC0 texture library.

This script is run once by a maintainer after the source archives have been
downloaded outside the repository. It never touches the network and is not
part of the application build or runtime.

Inputs (see selection.json for the exact file list):

  <kenney-root>/kenney_prototypetextures/PNG/{Dark,Light}/*.png
  <sbs-root>/synthetic256/256x256/{Metal,Stone,Fabric,Wood,Misc}/*.png
  <sbs-root>/grid/256x256/Gray/*.png

Rules:

  * PNG output, 256x256. Sources are resized with macOS sips, decoded to
    luminance and contrast-normalized (2nd..98th percentile -> 0.16..1.0,
    gamma 0.90) so panel seams, weave and grain stay readable after the shader
    multiplies the albedo by the theme colour. The output is a monochrome RGB
    PNG written by this script with zlib, not a re-encode of the source.
  * Each file <= 300 KB; the whole addition <= 8 MB.
  * Per-pack LICENSE source files must exist and state CC0/Public Domain.
  * manifest.json records name, file, sha256, bytes, width, height, category,
    use and the source URL for every texture.

Usage:

  python3 build_library.py --kenney-root /tmp/kenney --sbs-root /tmp/sbs \
      --out-root /tmp/stage/assets

  python3 build_library.py --check --out-root assistant/assets
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

SELECTION = Path(__file__).resolve().with_name("selection.json")
REPO_ROOT = Path(__file__).resolve().parents[3]

SOURCE_ROOT_KEYS = {
    "kenney-textures": "kenney",
    "sbs-textures": "sbs",
}

RESOLUTION = 256
MAX_FILE_BYTES = 300 * 1024
MAX_ADDITION_BYTES = 8 * 1024 * 1024

# Hologram material normalization. The shader multiplies the albedo by the
# theme colour, so a low-contrast photographic map disappears at 1280x720.
# We convert each source to luminance and stretch its 2nd..98th percentile to
# 0.16..1.0 with a mild gamma. This keeps the pattern (seams, weave, grain,
# circuit traces) readable while letting the theme own the colour.
LO_PERCENTILE = 0.02
HI_PERCENTILE = 0.98
OUT_LO = 0.16
OUT_HI = 1.0
GAMMA = 0.90


class IngestError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def run_sips(*args: str) -> str:
    result = subprocess.run(
        ["sips", *args],
        check=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if result.returncode != 0:
        raise IngestError(
            "sips failed: " + " ".join(args) + "\n" + result.stderr.strip()
        )
    return result.stdout


def image_size(path: Path) -> tuple[int, int]:
    output = run_sips("-g", "pixelWidth", "-g", "pixelHeight", str(path))
    width = height = None
    for line in output.splitlines():
        line = line.strip()
        if line.startswith("pixelWidth:"):
            width = int(line.split(":", 1)[1])
        elif line.startswith("pixelHeight:"):
            height = int(line.split(":", 1)[1])
    if width is None or height is None:
        raise IngestError(f"cannot read image size: {path}")
    return width, height


def read_bmp_rgb(path: Path) -> list[bytes]:
    """Reads a 24/32-bit uncompressed BMP and returns top-down RGB rows.

    sips writes the intermediate bitmap; keeping its decode here avoids a PIL
    or third-party dependency. Only the simple BITMAPINFOHEADER forms that sips
    emits are accepted, and anything else fails loudly instead of silently
    ingesting garbage.
    """
    data = path.read_bytes()
    if len(data) < 54 or data[:2] != b"BM":
        raise IngestError(f"not a BMP: {path}")
    offset = struct.unpack_from("<I", data, 10)[0]
    width = struct.unpack_from("<i", data, 18)[0]
    height = struct.unpack_from("<i", data, 22)[0]
    bpp = struct.unpack_from("<H", data, 28)[0]
    compression = struct.unpack_from("<I", data, 30)[0]
    if width != RESOLUTION or abs(height) != RESOLUTION:
        raise IngestError(
            f"unexpected intermediate bitmap {width}x{height}: {path}")
    if bpp not in (24, 32) or compression != 0:
        raise IngestError(
            f"unsupported BMP (bpp={bpp}, compression={compression}): {path}")
    top_down = height < 0
    rows: list[bytes] = []
    stride = ((width * bpp + 31) // 32) * 4
    step = bpp // 8
    for y in range(abs(height)):
        source_y = y if top_down else abs(height) - 1 - y
        base = offset + source_y * stride
        row = bytearray(width * 3)
        for x in range(width):
            pixel = base + x * step
            row[3 * x] = data[pixel + 2]
            row[3 * x + 1] = data[pixel + 1]
            row[3 * x + 2] = data[pixel]
        rows.append(bytes(row))
    return rows


def png_chunk(tag: bytes, payload: bytes) -> bytes:
    body = tag + payload
    return (struct.pack(">I", len(payload)) + body
            + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF))


def write_png_rgb(path: Path, rows: list[bytes]) -> None:
    raw = b"".join(b"\x00" + row for row in rows)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", struct.pack(">IIBBBBB", RESOLUTION, RESOLUTION,
                                         8, 2, 0, 0, 0))
        + png_chunk(b"IDAT", zlib.compress(raw, 9))
        + png_chunk(b"IEND", b"")
    )


def percentile(histogram: list[int], count: int, fraction: float) -> float:
    target = count * fraction
    seen = 0
    for value, occurrences in enumerate(histogram):
        seen += occurrences
        if seen >= target:
            return value / 255.0
    return 1.0


def normalize_rows(rows: list[bytes]) -> list[bytes]:
    """Luminance + percentile contrast stretch, as documented above."""
    histogram = [0] * 256
    for row in rows:
        for x in range(0, len(row), 3):
            luma = int(round(0.2126 * row[x] + 0.7152 * row[x + 1]
                             + 0.0722 * row[x + 2]))
            histogram[max(0, min(255, luma))] += 1

    count = RESOLUTION * RESOLUTION
    low = percentile(histogram, count, LO_PERCENTILE)
    high = percentile(histogram, count, HI_PERCENTILE)
    if high - low < 0.03:
        high = min(1.0, low + 0.03)

    lut = [0] * 256
    for value in range(256):
        t = (value / 255.0 - low) / (high - low)
        t = 0.0 if t < 0.0 else (1.0 if t > 1.0 else t)
        output = OUT_LO + (OUT_HI - OUT_LO) * (t ** GAMMA)
        lut[value] = max(0, min(255, int(round(output * 255.0))))

    normalized: list[bytes] = []
    for row in rows:
        out = bytearray(len(row))
        for x in range(0, len(row), 3):
            luma = int(round(0.2126 * row[x] + 0.7152 * row[x + 1]
                             + 0.0722 * row[x + 2]))
            value = lut[max(0, min(255, luma))]
            out[x] = value
            out[x + 1] = value
            out[x + 2] = value
        normalized.append(bytes(out))
    return normalized


def process_texture(source: Path, destination: Path) -> None:
    if not source.is_file():
        raise IngestError(f"source texture is missing: {source}")
    width, height = image_size(source)
    if width < 1 or height < 1:
        raise IngestError(f"invalid image size: {source}")
    if width != height:
        raise IngestError(
            f"non-square source needs a crop policy: {source} "
            f"({width}x{height})"
        )

    destination.parent.mkdir(parents=True, exist_ok=True)
    handle, temporary = tempfile.mkstemp(prefix="klina-tex-", suffix=".bmp")
    os.close(handle)
    temporary_path = Path(temporary)
    try:
        run_sips(
            "-s", "format", "bmp",
            "--resampleHeightWidth", str(RESOLUTION), str(RESOLUTION),
            str(source),
            "--out", str(temporary_path),
        )
        rows = normalize_rows(read_bmp_rgb(temporary_path))
        write_png_rgb(destination, rows)
    finally:
        temporary_path.unlink(missing_ok=True)

    out_width, out_height = image_size(destination)
    if (out_width, out_height) != (RESOLUTION, RESOLUTION):
        raise IngestError(
            f"processed texture is {out_width}x{out_height}, "
            f"expected {RESOLUTION}x{RESOLUTION}: {destination}"
        )
    size = destination.stat().st_size
    if size > MAX_FILE_BYTES:
        raise IngestError(
            f"{destination.name} is {size} bytes, over the 300 KB budget"
        )


def verify_licenses(pack: dict, root: Path) -> None:
    files = pack.get("license_files") or []
    if not files:
        raise IngestError("pack has no license_files to verify")
    for relative in files:
        path = root / relative
        if not path.is_file():
            raise IngestError(f"license file is missing: {path}")
        text = path.read_text(encoding="utf-8", errors="replace").lower()
        if "cc0" not in text and "public domain" not in text:
            raise IngestError(f"license file does not state CC0: {path}")


def build_pack(pack_name: str,
               pack: dict,
               root: Path,
               pack_dir: Path,
               retrieved: str) -> tuple[dict, int]:
    verify_licenses(pack, root)

    names: set[str] = set()
    entries: list[dict] = []
    total_bytes = 0
    for item in pack["textures"]:
        name = item["name"]
        if name in names:
            raise IngestError(f"duplicate texture name: {name}")
        names.add(name)

        source = root / item["source"]
        destination = pack_dir / f"{name}.png"
        process_texture(source, destination)
        size = destination.stat().st_size
        total_bytes += size
        entries.append({
            "name": name,
            "file": destination.name,
            "sha256": sha256_file(destination),
            "bytes": size,
            "width": RESOLUTION,
            "height": RESOLUTION,
            "category": item["category"],
            "use": item["use"],
            "source": item["source"],
            "source_url": item["source_url"],
        })

    manifest = {
        "pack": pack_name,
        "title": pack["title"],
        "license": pack["license"],
        "license_file": "LICENSE.txt",
        "source": pack["source"],
        "author": pack["author"],
        "version": "1.0",
        "retrieved": retrieved,
        "notes": pack["notes"],
        "textures": entries,
    }
    return manifest, total_bytes


def write_manifest(path: Path, manifest: dict) -> None:
    path.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )


def check_pack(pack_name: str, pack_dir: Path, manifest: dict) -> int:
    failures = 0
    manifest_path = pack_dir / "manifest.json"
    if not manifest_path.is_file():
        print(f"FAIL {pack_name}: manifest.json is missing")
        return 1
    existing = json.loads(manifest_path.read_text(encoding="utf-8"))
    expected = {entry["name"]: entry for entry in manifest["textures"]}
    actual = {entry["name"]: entry for entry in existing.get("textures", [])}
    if set(expected) != set(actual):
        print(f"FAIL {pack_name}: manifest texture set is stale")
        failures += 1
    for name in sorted(set(expected) & set(actual)):
        want = expected[name]
        have = actual[name]
        if want != have:
            print(f"FAIL {pack_name}:{name}: manifest entry is stale")
            failures += 1
        file_path = pack_dir / have.get("file", "")
        if not file_path.is_file():
            print(f"FAIL {pack_name}:{name}: file is missing")
            failures += 1
            continue
        size = file_path.stat().st_size
        if size != have.get("bytes"):
            print(f"FAIL {pack_name}:{name}: bytes do not match")
            failures += 1
        if sha256_file(file_path) != have.get("sha256"):
            print(f"FAIL {pack_name}:{name}: sha256 does not match")
            failures += 1
        width, height = image_size(file_path)
        if (width, height) != (have.get("width"), have.get("height")):
            print(f"FAIL {pack_name}:{name}: size does not match")
            failures += 1
    if existing.get("pack") != pack_name:
        print(f"FAIL {pack_name}: manifest pack name is wrong")
        failures += 1
    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kenney-root", type=Path,
                        help="root of the Kenney mirror checkout")
    parser.add_argument("--sbs-root", type=Path,
                        help="root containing synthetic256/ and grid/")
    parser.add_argument("--out-root", type=Path,
                        default=REPO_ROOT / "assistant" / "assets",
                        help="asset root; packs are written under textures/")
    parser.add_argument("--check", action="store_true",
                        help="verify existing manifests/files, write nothing")
    args = parser.parse_args()

    selection = json.loads(SELECTION.read_text(encoding="utf-8"))
    roots = {
        "kenney": args.kenney_root,
        "sbs": args.sbs_root,
    }

    if args.check:
        failures = 0
        total = 0
        with tempfile.TemporaryDirectory(prefix="klina-tex-check-") as stage:
            for pack_name, pack in selection["packs"].items():
                root = roots[SOURCE_ROOT_KEYS[pack_name]]
                if root is None:
                    print(f"FAIL {pack_name}: source root argument is missing")
                    failures += 1
                    continue
                # Reprocess into a throwaway directory, then compare its
                # manifest with the committed one. The asset tree is read-only
                # in this mode.
                staged_dir = Path(stage) / pack_name
                manifest, _ = build_pack(
                    pack_name, pack, root, staged_dir,
                    selection["retrieved"])
                failures += check_pack(
                    pack_name, args.out_root / "textures" / pack_name,
                    manifest)
                total += sum(entry["bytes"] for entry in manifest["textures"])
        print(f"check: packs={len(selection['packs'])} bytes={total} "
              f"failures={failures}")
        return 0 if failures == 0 else 1

    failures = 0
    addition = 0
    for pack_name, pack in selection["packs"].items():
        root = roots[SOURCE_ROOT_KEYS[pack_name]]
        if root is None:
            print(f"FAIL {pack_name}: pass --{SOURCE_ROOT_KEYS[pack_name]}-root")
            failures += 1
            continue
        pack_dir = args.out_root / "textures" / pack_name
        pack_dir.mkdir(parents=True, exist_ok=True)
        manifest, pack_bytes = build_pack(
            pack_name, pack, root, pack_dir, selection["retrieved"])
        write_manifest(pack_dir / "manifest.json", manifest)
        addition += pack_bytes
        print(f"pack {pack_name}: textures={len(manifest['textures'])} "
              f"bytes={pack_bytes}")

    if addition > MAX_ADDITION_BYTES:
        print(f"FAIL total addition {addition} exceeds the 8 MB budget")
        failures += 1
    print(f"built: packs={len(selection['packs'])} bytes={addition} "
          f"failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except IngestError as error:
        print(f"error: {error}", file=sys.stderr)
        sys.exit(1)
