"""SEG / curve adapter: 3D segments and polylines -> inline edge meshes.

Screen-space 2D is rejected, not projected into 3D. The UI overlay owns that
space; pretending a screen-space line has a world Z would make a camera move
change its meaning. The diagnostic names the boundary explicitly.
"""

from __future__ import annotations

from typing import Any, Dict, List, Optional

from ..geometry import apply_axis, apply_scale
from ..types import (
    Adapter,
    AdapterDescriptor,
    ConversionContext,
    ConversionError,
    IntermediateScene,
)
from .common import (
    MeshBuilder,
    color_from,
    diagnostic,
    group_object,
    mesh_object,
    parse_axis,
    parse_units,
    polyline_points,
    sanitize_id,
    transform_from,
)

SCREEN_SPACES = ("screen", "screen_space", "screen_space_2d", "2d_screen")
WORLD_SPACES = ("", "world", "world_3d", "3d", "world-space")


class SegAdapter(Adapter):
    descriptor = AdapterDescriptor(
        format="seg",
        version="1.0",
        description="3D line segments and polylines -> KHSE inline edge meshes",
        capabilities=["segments", "polylines", "closed_polylines",
                      "per_object_colour", "stable_ids", "z_up_conversion"],
        limitations=["screen-space 2D is rejected",
                     "per-object line width uses the scene-wide width"],
    )

    def convert(self, payload: Any,
                ctx: ConversionContext) -> IntermediateScene:
        if not isinstance(payload, dict):
            raise ConversionError(
                "SEG input must be an object",
                [diagnostic("bad_input", "/", "expected an object")])
        space = str(payload.get("space", "world_3d")).strip().lower()
        if space in SCREEN_SPACES:
            raise ConversionError(
                "screen-space 2D cannot be converted into a 3D KHSE scene",
                [diagnostic(
                    "screen_space_2d_unsupported", "/space",
                    "mark this layer in the UI overlay; do not fake a world Z",
                    severity="error")])
        if space not in WORLD_SPACES:
            ctx.warning("unknown_space", "/space",
                        "unknown space; treating it as world_3d")
        units = parse_units(payload, ctx)
        axis = parse_axis(payload, ctx)
        objects = payload.get("objects")
        if objects is None and "segments" in payload:
            objects = [{"id": "seg.main", "segments": payload.get("segments")}]
        if not isinstance(objects, list) or not objects:
            raise ConversionError(
                "SEG input needs a non-empty objects array",
                [diagnostic("required", "/objects",
                            "at least one line object is required")])
        scene = IntermediateScene()
        scene.provenance = {
            "format": "seg",
            "version": "1.0",
            "source_adapter": "scene_converter.seg",
            "conversion_version": "1.0.0",
        }
        if isinstance(payload.get("scene"), dict):
            scene.scene.update(payload["scene"])
        if isinstance(payload.get("visual_style"), dict):
            scene.visual_style.update(payload["visual_style"])
        widths: List[float] = []
        for index, entry in enumerate(objects):
            path = "/objects/{}".format(index)
            if not isinstance(entry, dict):
                raise ConversionError(
                    "SEG object must be an object",
                    [diagnostic("type", path, "expected an object")])
            identifier = sanitize_id(entry.get("id"), "seg.{}".format(index))
            parent = entry.get("parent")
            parent = sanitize_id(parent, "group") if parent else None
            kind = str(entry.get("type") or "mesh")
            if kind == "group":
                scene.objects.append(group_object(
                    identifier, parent,
                    transform_from(entry.get("transform"), units, axis, ctx,
                                   path + "/transform"),
                    entry.get("name")))
                continue
            builder = MeshBuilder()
            dedupe: Dict[tuple, int] = {}

            def vertex(point):
                key = (round(point[0], 6), round(point[1], 6),
                       round(point[2], 6))
                if key not in dedupe:
                    dedupe[key] = builder.add(point)
                return dedupe[key]

            segments = entry.get("segments") or []
            if not isinstance(segments, list):
                raise ConversionError(
                    "segments must be an array",
                    [diagnostic("type", path + "/segments", "expected an array")])
            for segment_index, segment in enumerate(segments):
                if not isinstance(segment, list) or len(segment) != 2:
                    raise ConversionError(
                        "segment must have two endpoints",
                        [diagnostic("bad_segment",
                                    "{}/segments/{}".format(path,
                                                            segment_index),
                                    "expected [point, point]")])
                points = []
                for point in segment:
                    try:
                        points.append(apply_axis(apply_scale(
                            [float(point[0]), float(point[1]),
                             float(point[2])], units), axis))
                    except (TypeError, ValueError, IndexError):
                        raise ConversionError(
                            "bad segment endpoint",
                            [diagnostic(
                                "bad_point",
                                "{}/segments/{}".format(path, segment_index),
                                "expected xyz numbers")])
                builder.edge(vertex(points[0]), vertex(points[1]))

            polylines = entry.get("polylines") or []
            if not isinstance(polylines, list):
                raise ConversionError(
                    "polylines must be an array",
                    [diagnostic("type", path + "/polylines",
                                "expected an array")])
            for line_index, line in enumerate(polylines):
                if isinstance(line, dict):
                    raw_points = line.get("points")
                    closed = bool(line.get("closed"))
                else:
                    raw_points = line
                    closed = False
                points = polyline_points(
                    raw_points, "{}/polylines/{}".format(path, line_index),
                    units, axis, ctx)
                if len(points) < 2:
                    ctx.warning("short_polyline",
                                "{}/polylines/{}".format(path, line_index),
                                "polyline has fewer than two points")
                    continue
                indices = [vertex(point) for point in points]
                for pair in zip(indices, indices[1:]):
                    builder.edge(pair[0], pair[1])
                if closed and indices[0] != indices[-1]:
                    builder.edge(indices[-1], indices[0])

            if not builder.edges:
                ctx.warning("empty_line_object", path,
                            "object has no segments or polylines; skipped")
                continue
            width = entry.get("line_width", entry.get("width"))
            if isinstance(width, (int, float)) and not isinstance(width, bool):
                widths.append(float(width))
            color = color_from(entry.get("color"))
            if entry.get("color") is not None and color is None:
                ctx.warning("color_ignored", path + "/color",
                            "line colour is not #RRGGBB")
            role = str(entry.get("semantic_role")
                       or entry.get("role")
                       or entry.get("name")
                       or identifier)[:64]
            scene.objects.append(mesh_object(
                identifier, builder, role=role, color=color,
                appearance={"mode": "wireframe"},
                transform=transform_from(entry.get("transform"), units, axis,
                                         ctx, path + "/transform"),
                parent=parent,
                visible=entry.get("visible", True) is not False,
                name=entry.get("name"),
                fidelity=entry.get("fidelity", "schematic"),
                provenance=entry.get("provenance"),
                metadata=entry.get("metadata")))
        if not scene.objects:
            raise ConversionError(
                "SEG input produced no drawable line objects",
                [diagnostic("empty_scene", "/objects",
                            "every line object was empty")])
        if widths:
            distinct = sorted({round(width, 3) for width in widths})
            scene.visual_style.setdefault(
                "line_width", max(0.4, min(4.0, sum(distinct) / len(distinct))))
            if len(distinct) > 1:
                ctx.warning(
                    "line_width_flattened", "/objects",
                    "KHSE has a scene-wide line width; per-object widths were "
                    "flattened to their mean")
        return scene
