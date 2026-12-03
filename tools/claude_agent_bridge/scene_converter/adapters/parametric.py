"""Parametric geometry adapter: primitives, extrusion, revolve, loft, sweep.

Operations are deterministic data. The adapter generates triangles/edges in
Python and emits inline KHSE meshes, so the renderer still receives one closed
schema and never executes a model-authored script.
"""

from __future__ import annotations

import math
from typing import Any, Dict, Iterable, List, Optional, Sequence

from ..geometry import (
    add,
    apply_axis,
    apply_scale,
    bounds_of_positions,
    clean_number,
    cross,
    normalize,
    scale_vec,
    subtract,
)
from ..types import (
    Adapter,
    AdapterDescriptor,
    ConversionContext,
    ConversionError,
    IntermediateScene,
)
from .common import (
    MeshBuilder,
    diagnostic,
    group_object,
    material_fields,
    mesh_object,
    parse_axis,
    parse_units,
    primitive_object,
    procedural_object,
    sanitize_id,
    transform_from,
)

PRIMITIVES = {"box", "sphere", "cylinder", "cone", "torus", "capsule"}


def _pair(value: Any, path: str) -> List[float]:
    if (not isinstance(value, (list, tuple)) or len(value) != 2
            or not all(isinstance(item, (int, float))
                       and not isinstance(item, bool)
                       and math.isfinite(float(item)) for item in value)):
        raise ConversionError(
            "{} needs two finite numbers".format(path),
            [diagnostic("bad_profile", path, "expected [u, v]")])
    return [float(value[0]), float(value[1])]


def _vec3(value: Any, path: str) -> List[float]:
    if (not isinstance(value, (list, tuple)) or len(value) != 3
            or not all(isinstance(item, (int, float))
                       and not isinstance(item, bool)
                       and math.isfinite(float(item)) for item in value)):
        raise ConversionError(
            "{} needs three finite numbers".format(path),
            [diagnostic("bad_point", path, "expected [x, y, z]")])
    return [float(value[0]), float(value[1]), float(value[2])]


def _profile(value: Any, path: str) -> List[List[float]]:
    if not isinstance(value, list) or len(value) < 2:
        raise ConversionError(
            "{} needs at least two profile points".format(path),
            [diagnostic("bad_profile", path, "expected an array of [u,v]")])
    return [_pair(item, "{}/{}".format(path, index))
            for index, item in enumerate(value)]


class ParametricAdapter(Adapter):
    descriptor = AdapterDescriptor(
        format="parametric",
        version="1.0",
        description="Structured parametric operations -> KHSE primitives/meshes",
        capabilities=["primitive", "procedural", "extrusion", "revolve",
                      "loft", "sweep", "assembly", "annotations", "camera",
                      "stable_ids"],
        limitations=["section cuts are reported but not clipped",
                     "non-convex cap triangulation uses a fan",
                     "LOD selection is explicit, not automatic"],
    )

    def convert(self, payload: Any,
                ctx: ConversionContext) -> IntermediateScene:
        if not isinstance(payload, dict):
            raise ConversionError(
                "parametric input must be an object",
                [diagnostic("bad_input", "/", "expected an object")])
        units = parse_units(payload, ctx)
        axis = parse_axis(payload, ctx)
        operations = payload.get("operations")
        if operations is None and isinstance(payload.get("ops"), list):
            operations = payload["ops"]
        if not isinstance(operations, list) or not operations:
            raise ConversionError(
                "parametric input needs a non-empty operations array",
                [diagnostic("required", "/operations",
                            "at least one operation is required")])
        scene = IntermediateScene()
        scene.provenance = {
            "format": "parametric",
            "version": "1.0",
            "source_adapter": "scene_converter.parametric",
            "conversion_version": "1.0.0",
        }
        if isinstance(payload.get("scene"), dict):
            scene.scene.update(payload["scene"])
        if isinstance(payload.get("visual_style"), dict):
            scene.visual_style.update(payload["visual_style"])
        for index, operation in enumerate(operations):
            self._operation(operation, index, scene, ctx, units, axis, None)
        if not scene.objects:
            raise ConversionError(
                "parametric input produced no objects",
                [diagnostic("empty_scene", "/operations",
                            "no drawable operation was produced")])
        return scene

    def _operation(self, operation: Any, index: int,
                   scene: IntermediateScene, ctx: ConversionContext,
                   units: float, axis: str, parent: Optional[str]) -> None:
        path = "/operations/{}".format(index)
        if not isinstance(operation, dict):
            raise ConversionError(
                "operation must be an object",
                [diagnostic("type", path, "expected an object")])
        kind = str(operation.get("op") or "").strip().lower()
        identifier = sanitize_id(operation.get("id"), "param.{}".format(index))
        transform = transform_from(operation.get("transform"), units, axis,
                                   ctx, path + "/transform")
        material = material_fields(operation.get("material"),
                                   path + "/material", ctx)
        color = material.get("color")
        appearance = material.get("appearance")
        role = str(operation.get("semantic_role") or operation.get("role")
                   or operation.get("name") or identifier)[:64]
        common = dict(role=role, color=color, appearance=appearance,
                      transform=transform, parent=parent,
                      visible=operation.get("visible", True) is not False,
                      name=operation.get("name"),
                      fidelity=operation.get("fidelity", "computed"),
                      provenance={
                          "source_adapter": "scene_converter.parametric",
                          "adapter_version": "1.0.0",
                          "operation": kind,
                      },
                      metadata=operation.get("metadata"))
        if kind == "primitive":
            primitive = str(operation.get("kind")
                            or operation.get("primitive") or "").lower()
            if primitive not in PRIMITIVES:
                raise ConversionError(
                    "unknown primitive {}".format(primitive),
                    [diagnostic("unknown_primitive",
                                path + "/kind", "unknown primitive")])
            params = operation.get("params") or {}
            if not isinstance(params, dict):
                raise ConversionError(
                    "primitive params must be an object",
                    [diagnostic("bad_params", path + "/params",
                                "expected an object")])
            scene.objects.append(primitive_object(
                identifier, primitive, params, **common))
            return
        if kind == "procedural":
            builder = operation.get("builder")
            if not isinstance(builder, str) or not builder:
                raise ConversionError(
                    "procedural operation needs a builder",
                    [diagnostic("required", path + "/builder",
                                "builder name is required")])
            params = operation.get("params") or {}
            if not isinstance(params, dict):
                raise ConversionError(
                    "procedural params must be an object",
                    [diagnostic("bad_params", path + "/params",
                                "expected an object")])
            scene.objects.append(procedural_object(
                identifier, builder, params, **common))
            return
        if kind == "assembly":
            scene.objects.append(group_object(
                identifier, parent,
                transform, operation.get("name")))
            for child_index, child in enumerate(
                    operation.get("children") or []):
                self._operation(child, index * 1000 + child_index, scene,
                                ctx, units, axis, identifier)
            return
        if kind in ("extrusion", "extrude"):
            builder = self._extrude(operation, path, ctx)
        elif kind == "revolve":
            builder = self._revolve(operation, path, ctx)
        elif kind == "loft":
            builder = self._loft(operation, path, ctx)
        elif kind == "sweep":
            builder = self._sweep(operation, path, ctx)
        elif kind in ("section_cut", "section"):
            ctx.warning("section_cut_not_rendered", path,
                        "KHSE has no clip plane; the operation was recorded "
                        "but not faked with geometry")
            return
        elif kind == "lod":
            ctx.warning("lod_requires_explicit_level", path,
                        "LOD selection is delegated to the caller's level")
            return
        elif kind == "annotation":
            self._annotation(operation, path, scene, identifier)
            return
        elif kind == "camera":
            self._camera(operation, path, scene)
            return
        else:
            raise ConversionError(
                "unknown parametric operation {}".format(kind or "<empty>"),
                [diagnostic("unknown_operation", path + "/op",
                            "unknown operation")])
        # Generated geometry is authored in source axes, then converted once.
        converted = MeshBuilder()
        for point in builder.positions:
            converted.add(apply_axis(apply_scale(point, units), axis))
        converted.faces = list(builder.faces)
        converted.edges = list(builder.edges)
        if not converted.faces and not converted.edges:
            raise ConversionError(
                "operation {} produced no geometry".format(identifier),
                [diagnostic("empty_mesh", path,
                            "operation produced no faces or edges")])
        object_entry = mesh_object(identifier, converted, **common)
        bounds = bounds_of_positions(converted.positions)
        object_entry["bounds"] = [round(value, 6)
                                  for value in bounds["min"] + bounds["max"]]
        scene.objects.append(object_entry)

    def _extrude(self, operation: dict, path: str,
                 ctx: ConversionContext) -> MeshBuilder:
        profile = _profile(operation.get("profile"),
                           path + "/profile")
        height = clean_number(operation.get("height"), 1.0)
        if abs(height) < 1.0e-9:
            raise ConversionError("extrusion height must be non-zero",
                                  [diagnostic("bad_height",
                                              path + "/height",
                                              "height must be non-zero")])
        closed = operation.get("closed", True) is not False
        caps = operation.get("caps", True) is not False
        builder = MeshBuilder()
        bottom = [builder.add([x, y, 0.0]) for x, y in profile]
        top = [builder.add([x, y, height]) for x, y in profile]
        builder.bridge(bottom, top, closed=closed)
        if closed:
            for index in range(len(profile)):
                builder.edge(bottom[index], bottom[(index + 1) % len(profile)])
                builder.edge(top[index], top[(index + 1) % len(profile)])
        if caps and closed and len(profile) >= 3:
            builder.fan(list(reversed(bottom)))
            builder.fan(top)
        return builder

    def _revolve(self, operation: dict, path: str,
                 ctx: ConversionContext) -> MeshBuilder:
        profile = _profile(operation.get("profile"), path + "/profile")
        segments = int(clean_number(operation.get("segments"), 32))
        segments = max(3, min(128, segments))
        angle = clean_number(operation.get("angle_deg"), 360.0)
        angle = max(-360.0, min(360.0, angle))
        closed = abs(abs(angle) - 360.0) < 1.0e-6
        caps = operation.get("caps", True) is not False
        builder = MeshBuilder()
        rows: List[List[int]] = []
        for radius, y in profile:
            row = []
            count = segments if closed else segments + 1
            for item in range(count):
                theta = math.radians(angle) * item / max(1, segments)
                row.append(builder.add([
                    radius * math.cos(theta), y,
                    radius * math.sin(theta),
                ]))
            rows.append(row)
        for index in range(len(rows) - 1):
            builder.bridge(rows[index], rows[index + 1], closed=closed)
        if caps and closed and profile:
            for row in (rows[0], rows[-1]):
                if len(row) >= 3:
                    builder.fan(row)
        return builder

    def _loft(self, operation: dict, path: str,
              ctx: ConversionContext) -> MeshBuilder:
        sections = operation.get("sections")
        if not isinstance(sections, list) or len(sections) < 2:
            raise ConversionError(
                "loft needs at least two sections",
                [diagnostic("bad_loft", path + "/sections",
                            "expected two or more sections")])
        rings: List[List[List[float]]] = []
        for index, section in enumerate(sections):
            if not isinstance(section, list) or len(section) < 3:
                raise ConversionError(
                    "loft section is invalid",
                    [diagnostic("bad_loft",
                                "{}/sections/{}".format(path, index),
                                "section needs at least three points")])
            rings.append([_vec3(point, "{}/sections/{}/{}".format(
                path, index, point_index))
                for point_index, point in enumerate(section)])
        count = len(rings[0])
        if any(len(ring) != count for ring in rings):
            raise ConversionError(
                "loft sections must have equal point counts",
                [diagnostic("bad_loft", path + "/sections",
                            "sections have different point counts")])
        builder = MeshBuilder()
        rows = [[builder.add(point) for point in ring] for ring in rings]
        for index in range(len(rows) - 1):
            builder.bridge(rows[index], rows[index + 1], closed=True)
        if operation.get("caps", True) is not False:
            builder.fan(list(reversed(rows[0])))
            builder.fan(rows[-1])
        return builder

    def _sweep(self, operation: dict, path: str,
               ctx: ConversionContext) -> MeshBuilder:
        profile = _profile(operation.get("profile"), path + "/profile")
        raw_path = operation.get("path")
        if not isinstance(raw_path, list) or len(raw_path) < 2:
            raise ConversionError(
                "sweep needs a path with at least two points",
                [diagnostic("bad_sweep", path + "/path",
                            "expected two or more points")])
        points = [_vec3(point, "{}/path/{}".format(path, index))
                  for index, point in enumerate(raw_path)]
        up = _vec3(operation.get("up") or [0.0, 1.0, 0.0], path + "/up")
        closed = operation.get("closed", False) is True
        caps = operation.get("caps", True) is not False
        builder = MeshBuilder()
        rows: List[List[int]] = []
        for index, point in enumerate(points):
            if index == 0:
                tangent = subtract(points[1], points[0])
            elif index == len(points) - 1:
                tangent = subtract(points[index], points[index - 1])
            else:
                tangent = subtract(points[index + 1], points[index - 1])
            tangent = normalize(tangent)
            normal = normalize(cross(tangent, up))
            if sum(abs(item) for item in normal) < 1.0e-9:
                normal = normalize(cross(tangent, [1.0, 0.0, 0.0]))
            binormal = normalize(cross(tangent, normal))
            row = []
            for u, v in profile:
                row.append(builder.add(add(point, add(
                    scale_vec(normal, u), scale_vec(binormal, v)))))
            rows.append(row)
        for index in range(len(rows) - 1):
            builder.bridge(rows[index], rows[index + 1], closed=True)
        if closed and len(rows) > 2:
            builder.bridge(rows[-1], rows[0], closed=True)
        if caps and not closed:
            builder.fan(list(reversed(rows[0])))
            builder.fan(rows[-1])
        return builder

    def _annotation(self, operation: dict, path: str,
                    scene: IntermediateScene, identifier: str) -> None:
        text = operation.get("text")
        if not isinstance(text, str) or not text:
            raise ConversionError(
                "annotation needs text",
                [diagnostic("required", path + "/text", "text is required")])
        entry: Dict[str, Any] = {
            "id": sanitize_id(operation.get("id"), identifier),
            "text": text[:2048],
            "size": clean_number(operation.get("size"), 16.0),
            "max_width": clean_number(operation.get("max_width"), 240.0),
            "start": clean_number(operation.get("start"), 0.0),
            "end": clean_number(operation.get("end"), 8.0),
            "avoid": operation.get("avoid", True) is not False,
        }
        if isinstance(operation.get("anchor"), dict):
            entry["anchor"] = operation["anchor"]
        elif isinstance(operation.get("point"), list):
            entry["anchor"] = {"point": operation["point"]}
        else:
            raise ConversionError(
                "annotation needs an anchor or point",
                [diagnostic("required", path + "/anchor",
                            "anchor or point is required")])
        if isinstance(operation.get("type"), str):
            entry["type"] = operation["type"]
        scene.annotations.append(entry)

    def _camera(self, operation: dict, path: str,
                scene: IntermediateScene) -> None:
        camera = operation.get("camera") or operation
        if not isinstance(camera, dict):
            return
        scene.camera.update({
            key: camera[key] for key in
            ("projection", "fov_degrees", "near", "far", "auto_frame",
             "frame_margin", "shots") if key in camera})
