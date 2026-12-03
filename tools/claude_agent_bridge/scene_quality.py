#!/usr/bin/env python3
"""Deterministic Level-1 scene quality gates (spec section 8.1).

Inputs are the artefacts a render already produces: the final post-processed
BMP that scene_preview writes (the same framebuffer the JPEG preview is
encoded from) and the counters scene_preview prints on stdout. No model call is
involved, so the gate is cheap enough to run on every validation.

Thresholds are per scene domain. An astronomy frame legitimately contains a lot
of empty sky; a four-stroke engine deliberately fills the frame. One global
coverage number would reject one or the other, which is why the profile is
selected from the document's `domain` (astronomy.solar_system,
mechanics.four_stroke_engine, ...).

Used by klina_mcp's scene validation report; also runnable directly:

    python3 scene_quality.py frame.bmp --domain=astronomy.solar_system
"""

import argparse
import json
import struct
import sys

# A pixel counts as blown only when all three channels are saturated: additive
# line blending oversaturates towards white, while a saturated-colour label is a
# deliberate palette choice and must not be flagged.
BLOWN_CHANNEL = 250
# Pixels this close to the estimated background are background. The stage is
# near-black with a faint grid, so a small threshold keeps the grid out while
# catching dim wireframes.
CONTENT_THRESHOLD = 14

# First dotted segment of `domain` -> profile. Values are deliberately floors,
# not targets: the gate rejects a frame that has collapsed, not one that is
# merely less full than the reference template.
PROFILES = {
    "astronomy": {
        "min_subject_coverage": 0.10,
        "min_part_px": 2.0,
        "max_blown_ratio": 0.01,
        "max_labels_clipped": 0,
        "max_labels_overlapping": 0,
        "max_labels_on_subject": 0,
        "max_labels_missing_glyphs": 0,
    },
    "mechanics": {
        "min_subject_coverage": 0.12,
        "min_part_px": 4.0,
        "max_blown_ratio": 0.02,
        "max_labels_clipped": 0,
        "max_labels_overlapping": 0,
        # A cutaway engine fills the frame; one callout on the block is a
        # deliberate part label, not an accident.
        "max_labels_on_subject": 2,
        "max_labels_missing_glyphs": 0,
    },
    "aerodynamics": {
        "min_subject_coverage": 0.12,
        "min_part_px": 5.0,
        "max_blown_ratio": 0.02,
        "max_labels_clipped": 0,
        "max_labels_overlapping": 0,
        "max_labels_on_subject": 1,
        "max_labels_missing_glyphs": 0,
    },
    "physics": {
        "min_subject_coverage": 0.08,
        "min_part_px": 3.0,
        "max_blown_ratio": 0.015,
        "max_labels_clipped": 0,
        "max_labels_overlapping": 0,
        "max_labels_on_subject": 1,
        "max_labels_missing_glyphs": 0,
    },
    "default": {
        "min_subject_coverage": 0.05,
        "min_part_px": 3.0,
        "max_blown_ratio": 0.02,
        "max_labels_clipped": 0,
        "max_labels_overlapping": 0,
        "max_labels_on_subject": 1,
        "max_labels_missing_glyphs": 0,
    },
}


class BmpError(ValueError):
    pass


def read_bmp(data):
    """Decode an uncompressed 24/32-bit BMP into (width, height, rgb bytes).

    Rows are returned top-down. scene_preview writes bottom-up 24-bit BI_RGB,
    but accepting both orientations keeps the tool usable on screenshots saved
    by other tools.
    """
    if len(data) < 54 or data[0:2] != b"BM":
        raise BmpError("not a BMP file")
    (offset,) = struct.unpack_from("<I", data, 10)
    (info_size,) = struct.unpack_from("<I", data, 14)
    if info_size < 40:
        raise BmpError("unsupported BMP info header")
    width, height = struct.unpack_from("<ii", data, 18)
    (planes, bits, compression) = struct.unpack_from("<HHI", data, 26)
    if planes != 1 or compression != 0:
        raise BmpError("only uncompressed BMP is supported")
    if bits not in (24, 32):
        raise BmpError("only 24/32-bit BMP is supported")
    if width <= 0 or height == 0:
        raise BmpError("invalid BMP dimensions")
    bottom_up = height > 0
    rows = abs(height)
    stride = ((width * bits + 31) // 32) * 4
    if offset + stride * rows > len(data):
        raise BmpError("truncated BMP pixel data")
    out = bytearray(width * rows * 3)
    for y in range(rows):
        src_y = (rows - 1 - y) if bottom_up else y
        src = offset + src_y * stride
        dst = y * width * 3
        for x in range(width):
            b = data[src + x * (bits // 8)]
            g = data[src + x * (bits // 8) + 1]
            r = data[src + x * (bits // 8) + 2]
            out[dst + x * 3] = r
            out[dst + x * 3 + 1] = g
            out[dst + x * 3 + 2] = b
    return width, rows, bytes(out)


def _corner_background(pixels, width, height):
    """Median corner colour, a robust estimate of the stage background.

    The corners are where the hologram stage is never the subject. Median
    rather than mean so one corner behind a bright label does not skew it.
    """
    sample = max(1, min(width, height) // 24)
    values = []
    for cx, cy in ((0, 0), (width - sample, 0),
                   (0, height - sample), (width - sample, height - sample)):
        for y in range(cy, cy + sample):
            row = y * width * 3
            for x in range(cx, cx + sample):
                i = row + x * 3
                values.append(pixels[i:i + 3])
    channels = []
    for c in range(3):
        column = sorted(v[c] for v in values)
        channels.append(column[len(column) // 2])
    return tuple(channels)


def frame_stats(width, height, pixels):
    """Pixel facts of one frame: content bbox/coverage and blown ratio."""
    background = _corner_background(pixels, width, height)
    br, bg, bb = background
    min_x, min_y, max_x, max_y = width, height, -1, -1
    content = 0
    blown = 0
    for y in range(height):
        row = y * width * 3
        for x in range(width):
            i = row + x * 3
            r, g, b = pixels[i], pixels[i + 1], pixels[i + 2]
            if (r >= BLOWN_CHANNEL and g >= BLOWN_CHANNEL
                    and b >= BLOWN_CHANNEL):
                blown += 1
            if (abs(r - br) > CONTENT_THRESHOLD
                    or abs(g - bg) > CONTENT_THRESHOLD
                    or abs(b - bb) > CONTENT_THRESHOLD):
                content += 1
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y
    if max_x < 0:
        bbox = None
        coverage = 0.0
        fill = 0.0
    else:
        bbox = [min_x, min_y, max_x + 1, max_y + 1]
        bbox_area = (max_x - min_x + 1) * (max_y - min_y + 1)
        coverage = bbox_area / float(width * height)
        fill = content / float(bbox_area)
    return {
        "width": width,
        "height": height,
        "background_rgb": list(background),
        "content_pixels": content,
        "content_fraction": content / float(width * height),
        "content_bbox": bbox,
        "content_bbox_coverage": round(coverage, 4),
        "content_bbox_fill": round(fill, 4),
        "blown_pixels": blown,
        "blown_ratio": round(blown / float(width * height), 6),
    }


def _profile_for(domain):
    key = (domain or "").split(".", 1)[0].strip().lower()
    return key, dict(PROFILES.get(key, PROFILES["default"]))


def evaluate(frame, report=None, domain=None):
    """Grade one frame against its domain profile.

    `frame` is the dict returned by frame_stats; `report` is the parsed
    scene_preview report (its `metrics` and `annotations` blocks carry the
    geometry/label counters). Missing counters are skipped rather than assumed
    good, so this stays honest when run on a bare BMP.
    """
    report = report or {}
    metrics = report.get("metrics") or {}
    annotations = report.get("annotations") or {}
    key, profile = _profile_for(domain or report.get("domain"))

    violations = []

    def fail(code, message, value, threshold):
        violations.append({"code": code, "message": message,
                           "value": value, "threshold": threshold})

    if frame["content_fraction"] < 0.001:
        fail("frame_empty", "the frame has no renderable content",
             frame["content_fraction"], 0.001)

    coverage = metrics.get("subject_coverage")
    if coverage is not None and coverage < profile["min_subject_coverage"]:
        fail("subject_too_small",
             "subject bbox covers {:.1%} of the frame; {} profile needs "
             "at least {:.0%}".format(
                 coverage, key, profile["min_subject_coverage"]),
             coverage, profile["min_subject_coverage"])

    if metrics.get("subject_offscreen") and not metrics.get("authored_crop"):
        fail("subject_offscreen",
             "subject geometry extends outside the frame outside an authored "
             "close-up/cutaway",
             1, 0)

    min_part = metrics.get("min_part_px")
    if min_part is not None and min_part < profile["min_part_px"]:
        fail("part_too_small",
             "smallest visible part is {:.1f}px; {} profile needs at least "
             "{:.1f}px".format(min_part, key, profile["min_part_px"]),
             min_part, profile["min_part_px"])

    if frame["blown_ratio"] > profile["max_blown_ratio"]:
        fail("blown_pixels",
             "{:.2%} of pixels are saturated white; budget is {:.2%} "
             "(additive line overdraw)".format(
                 frame["blown_ratio"], profile["max_blown_ratio"]),
             frame["blown_ratio"], profile["max_blown_ratio"])

    for counter, code, limit_key, label in (
            ("clipped", "labels_clipped", "max_labels_clipped",
             "labels clipped by the frame edge"),
            ("overlapping", "labels_overlapping", "max_labels_overlapping",
             "labels overlapping each other"),
            ("subject_overlap", "labels_on_subject", "max_labels_on_subject",
             "label boxes on the subject keep-out"),
            ("missing_glyphs", "labels_missing_glyphs",
             "max_labels_missing_glyphs", "labels with missing glyphs")):
        value = annotations.get(counter)
        limit = profile[limit_key]
        if value is not None and value > limit:
            fail(code, "{} (max {})".format(label, limit), value, limit)

    if metrics.get("near_far_valid") is False:
        fail("near_far", "camera near/far planes do not contain the subject",
             0, 1)

    return {
        "ok": not violations,
        "domain": domain or report.get("domain") or "",
        "profile": key,
        "thresholds": profile,
        "frame": frame,
        "violations": violations,
    }


def analyze_bmp(data, report=None, domain=None):
    width, height, pixels = read_bmp(data)
    return evaluate(frame_stats(width, height, pixels), report, domain)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("frame", help="BMP written by scene_preview")
    parser.add_argument("--report", help="JSON with metrics/annotations "
                                         "counters (scene_preview report)")
    parser.add_argument("--domain", help="scene domain, e.g. "
                                         "mechanics.four_stroke_engine")
    parser.add_argument("--json", action="store_true", help="print JSON")
    args = parser.parse_args(argv)
    with open(args.frame, "rb") as handle:
        data = handle.read()
    report = None
    if args.report:
        with open(args.report, encoding="utf-8") as handle:
            report = json.load(handle)
    result = analyze_bmp(data, report, args.domain)
    if args.json:
        print(json.dumps(result, ensure_ascii=False, indent=2))
    else:
        frame = result["frame"]
        print("quality: {} domain={} profile={}".format(
            "ok" if result["ok"] else "FAILED",
            result["domain"] or "-", result["profile"]))
        print("  content={:.2%} bbox={} blown={:.3%}".format(
            frame["content_fraction"], frame["content_bbox"],
            frame["blown_ratio"]))
        for item in result["violations"]:
            print("  {} {} (value={} threshold={})".format(
                item["code"], item["message"], item["value"],
                item["threshold"]))
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
