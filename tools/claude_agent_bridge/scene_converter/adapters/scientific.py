"""Scientific visualization adapter: vectors, trajectories, axes, dimensions.

Scientific marks are line effects and annotations, not invented solid bodies.
Every effect carries a stable id; a root group keeps the scene non-empty and
gives annotations/effects a parent when a source object is not supplied.
"""

from __future__ import annotations

import math
from typing import Any, Dict, List, Optional, Sequence

from ..geometry import add, apply_axis, apply_scale, scale_vec
from ..types import (
    Adapter,
    AdapterDescriptor,
    ConversionContext,
    ConversionError,
    IntermediateScene,
)
from .common import (
    color_from,
    diagnostic,
    group_object,
    parse_axis,
    parse_units,
    polyline_points,
    sanitize_id,
)

MAX_EFFECTS = 16
MAX_LINE_POINTS = 64
FIDELITIES = {"schematic", "measured", "imported", "computed", "inferred",
              "illustrative"}


class ScientificAdapter(Adapter):
    descriptor = AdapterDescriptor(
        format="scientific",
        version="1.0",
        description="Scientific vectors, trajectories, axes and dimensions",
        capabilities=["vectors", "trajectories", "axes", "dimensions",
                      "annotations", "fidelity_tags", "stable_ids"],
        limitations=["scalar fields, slices and charts are not rasterized",
                     "line effects are capped by the KHSE effect budget"],
    )

    def convert(self, payload: Any,
                ctx: ConversionContext) -> IntermediateScene:
        if not isinstance(payload, dict):
            raise ConversionError(
                "scientific input must be an object",
                [diagnostic("bad_input", "/", "expected an object")])
        units = parse_units(payload, ctx)
        axis = parse_axis(payload, ctx)
        fidelity = str(payload.get("fidelity") or "computed").lower()
        if fidelity not in FIDELITIES:
            ctx.warning("unknown_fidelity", "/fidelity",
                        "unknown fidelity; recorded as illustrative")
            fidelity = "illustrative"
        scene = IntermediateScene()
        scene.provenance = {
            "format": "scientific",
            "version": "1.0",
            "source_adapter": "scene_converter.scientific",
            "conversion_version": "1.0.0",
            "fidelity": fidelity,
        }
        if isinstance(payload.get("scene"), dict):
            scene.scene.update(payload["scene"])
        if isinstance(payload.get("visual_style"), dict):
            scene.visual_style.update(payload["visual_style"])
        scene.objects.append(group_object("sci.root", name="Scientific marks"))
        self._annotations(payload.get("annotations"), scene, ctx, units, axis)
        if "vectors" in payload:
            self._vectors(payload.get("vectors"), scene, ctx, units, axis,
                          fidelity)
        if "trajectory" in payload:
            self._trajectory(payload["trajectory"], "trajectory", scene, ctx,
                             units, axis, fidelity)
        if "trajectories" in payload:
            entries = payload.get("trajectories")
            if not isinstance(entries, list):
                raise ConversionError("trajectories must be an array")
            for index, entry in enumerate(entries):
                self._trajectory(entry, "trajectory.{}".format(index), scene,
                                 ctx, units, axis, fidelity)
        if "axes" in payload:
            self._axes(payload.get("axes"), scene, ctx, units, axis, fidelity)
        if "dimensions" in payload:
            self._dimensions(payload.get("dimensions"), scene, ctx, units,
                             axis, fidelity)
        for key in ("scalar_field", "slice", "chart", "timeline"):
            if key in payload:
                raise ConversionError(
                    "{} is not supported by the scientific adapter".format(key),
                    [diagnostic("not_implemented", "/" + key,
                                "this mark needs a raster/analytic layer; it "
                                "is not faked as geometry")])
        if len(scene.effects) > MAX_EFFECTS:
            raise ConversionError(
                "scientific effect budget exceeded",
                [diagnostic("budget", "/effects",
                            "more than {} line effects".format(MAX_EFFECTS))])
        if not scene.effects and not scene.annotations:
            raise ConversionError(
                "scientific input produced no marks",
                [diagnostic("no_marks", "/",
                            "provide vectors, trajectories, axes, dimensions "
                            "or annotations; an empty overlay is not a scene")])
        return scene

    @staticmethod
    def _scene_end(scene: IntermediateScene) -> float:
        try:
            duration = float((scene.scene or {}).get("duration", 8.0))
        except (TypeError, ValueError):
            duration = 8.0
        return max(0.1, min(600.0, duration))

    def _effect(self, scene: IntermediateScene, ctx: ConversionContext,
                identifier: str, style: str, points: List[List[float]],
                color: Optional[str], width: float = 2.0,
                arrow: bool = False, closed: bool = False,
                flow_speed: float = 0.0, parent: str = "sci.root") -> None:
        if len(points) < 2:
            ctx.warning("short_scientific_line", "/effects/" + identifier,
                        "line has fewer than two points; skipped")
            return
        if len(points) > MAX_LINE_POINTS:
            raise ConversionError(
                "scientific line has too many points",
                [diagnostic("budget", "/effects/" + identifier,
                            "more than {} points".format(MAX_LINE_POINTS))])
        effect = {
            "id": identifier,
            "type": "lines",
            "style": style,
            "points": points,
            "start": 0.0,
            "end": self._scene_end(scene),
            "width": max(0.5, min(16.0, float(width))),
            "glow": 0.5,
            "alpha": 0.9,
            "dash": 0.0,
            "arrow": bool(arrow),
            "closed": bool(closed),
            "flow_speed": float(flow_speed),
            "flow_period": 1.0,
        }
        if color:
            effect["color"] = color
        if parent:
            effect["parent"] = parent
        scene.effects.append(effect)

    def _vectors(self, value: Any, scene: IntermediateScene,
                 ctx: ConversionContext, units: float, axis: str,
                 fidelity: str) -> None:
        if not isinstance(value, list):
            raise ConversionError("vectors must be an array")
        for index, entry in enumerate(value):
            path = "/vectors/{}".format(index)
            if not isinstance(entry, dict):
                raise ConversionError(
                    "vector entry must be an object",
                    [diagnostic("type", path, "expected an object")])
            origin = self._point(entry.get("origin") or [0, 0, 0],
                                 path + "/origin", units, axis)
            vector = self._point(entry.get("vector"), path + "/vector",
                                 units, axis)
            scale = float(entry.get("scale", 1.0))
            if not math.isfinite(scale):
                raise ConversionError("vector scale must be finite")
            tip = add(origin, scale_vec(vector, scale))
            identifier = sanitize_id(entry.get("id"),
                                     "vector.{}".format(index))
            self._effect(scene, ctx, identifier, "force_vector",
                         [origin, tip], color_from(entry.get("color")),
                         width=float(entry.get("width", 3.0)), arrow=True,
                         parent=entry.get("parent", "sci.root"))
            if entry.get("label"):
                self._label(scene, ctx, identifier + ".label",
                            str(entry["label"]), tip, entry.get("color"))

    def _trajectory(self, value: Any, identifier: str,
                    scene: IntermediateScene, ctx: ConversionContext,
                    units: float, axis: str, fidelity: str) -> None:
        if isinstance(value, dict):
            points_value = value.get("points") or value.get("path")
            entry_id = value.get("id", identifier)
            color = color_from(value.get("color"))
            flow = float(value.get("flow_speed", 1.0))
        else:
            points_value = value
            entry_id = identifier
            color = None
            flow = 1.0
        points = polyline_points(points_value, "/trajectory/points", units,
                                 axis, ctx)
        if len(points) > MAX_LINE_POINTS:
            raise ConversionError(
                "trajectory has more than {} points".format(MAX_LINE_POINTS),
                [diagnostic("budget", "/trajectory/points",
                            "split the path or simplify it")])
        self._effect(scene, ctx, sanitize_id(entry_id, identifier),
                     "motion_path", points, color, width=2.0,
                     flow_speed=flow)

    def _axes(self, value: Any, scene: IntermediateScene,
              ctx: ConversionContext, units: float, axis: str,
              fidelity: str) -> None:
        if value is None or value is True:
            value = {}
        if not isinstance(value, dict):
            raise ConversionError("axes must be an object")
        origin = self._point(value.get("origin") or [0, 0, 0], "/axes/origin",
                             units, axis)
        length = float(value.get("length", 1.0)) * units
        colors = value.get("colors") or ["#FF5C5C", "#5CFF8A", "#5CA8FF"]
        names = ("x", "y", "z")
        for index, component in enumerate(("X", "Y", "Z")):
            endpoint = list(origin)
            endpoint[index] += length
            color = color_from(colors[index]) if index < len(colors) else None
            self._effect(scene, ctx, "axes." + names[index], "technical",
                         [origin, endpoint], color, width=2.0)

    def _dimensions(self, value: Any, scene: IntermediateScene,
                    ctx: ConversionContext, units: float, axis: str,
                    fidelity: str) -> None:
        if not isinstance(value, list):
            raise ConversionError("dimensions must be an array")
        for index, entry in enumerate(value):
            path = "/dimensions/{}".format(index)
            if not isinstance(entry, dict):
                raise ConversionError(
                    "dimension entry must be an object",
                    [diagnostic("type", path, "expected an object")])
            start = self._point(entry.get("start"), path + "/start", units,
                                axis)
            end = self._point(entry.get("end"), path + "/end", units, axis)
            identifier = sanitize_id(entry.get("id"),
                                     "dimension.{}".format(index))
            self._effect(scene, ctx, identifier, "technical", [start, end],
                         color_from(entry.get("color")), width=1.5)
            label = entry.get("label") or entry.get("text")
            if label:
                midpoint = [(start[i] + end[i]) * 0.5 for i in range(3)]
                self._label(scene, ctx, identifier + ".label", str(label),
                            midpoint, entry.get("color"))

    def _annotations(self, value: Any, scene: IntermediateScene,
                     ctx: ConversionContext, units: float, axis: str) -> None:
        if value is None:
            return
        if not isinstance(value, list):
            raise ConversionError("annotations must be an array")
        for index, entry in enumerate(value):
            path = "/annotations/{}".format(index)
            if not isinstance(entry, dict):
                raise ConversionError(
                    "annotation must be an object",
                    [diagnostic("type", path, "expected an object")])
            text = entry.get("text")
            if not isinstance(text, str) or not text:
                raise ConversionError(
                    "annotation needs text",
                    [diagnostic("required", path + "/text",
                                "text is required")])
            point = self._point(entry.get("point") or [0, 0, 0],
                                path + "/point", units, axis)
            annotation = {
                "id": sanitize_id(entry.get("id"),
                                  "sci.annotation.{}".format(index)),
                "text": text[:2048],
                "anchor": {"point": point},
                "size": float(entry.get("size", 16)),
                "max_width": float(entry.get("max_width", 240)),
                "start": 0.0,
                "end": self._scene_end(scene),
                "avoid": True,
                "type": "data_label",
                "placement": "world_anchored",
            }
            if entry.get("color"):
                color = color_from(entry["color"])
                if color:
                    annotation["color"] = color
            scene.annotations.append(annotation)

    def _label(self, scene: IntermediateScene, ctx: ConversionContext,
               identifier: str, text: str, point: Sequence[float],
               color: Any) -> None:
        annotation = {
            "id": sanitize_id(identifier, "label"),
            "text": text[:2048],
            "anchor": {"point": [float(item) for item in point]},
            "size": 16.0,
            "max_width": 240.0,
            "start": 0.0,
            "end": self._scene_end(scene),
            "avoid": True,
            "type": "data_label",
        }
        parsed = color_from(color)
        if parsed:
            annotation["color"] = parsed
        scene.annotations.append(annotation)

    def _point(self, value: Any, path: str, units: float,
               axis: str) -> List[float]:
        if (not isinstance(value, (list, tuple)) or len(value) != 3
                or not all(isinstance(item, (int, float))
                           and not isinstance(item, bool)
                           and math.isfinite(float(item)) for item in value)):
            raise ConversionError(
                "{} needs three finite numbers".format(path),
                [diagnostic("bad_point", path, "expected xyz")])
        raw = [float(value[0]), float(value[1]), float(value[2])]
        return apply_axis(apply_scale(raw, units), axis)
