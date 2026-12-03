"""Shared adapter helpers: IDs, transforms, materials and mesh assembly."""

from __future__ import annotations

import math
import re
from typing import Any, Dict, Iterable, List, Optional, Sequence

from ..geometry import (
    add,
    apply_axis,
    apply_scale,
    axis_scale,
    clean_number,
    convert_euler,
    cross,
    decompose_matrix,
    flatten_positions,
    is_finite_number,
    normalize,
    normalize_axis,
    scale_vec,
    subtract,
    unit_scale,
    vec3,
)
from ..types import ConversionContext, ConversionError, Diagnostic

ID_RE = re.compile(r"^[A-Za-z0-9_.\-/]{1,128}$")
COLOR_RE = re.compile(r"^#[0-9A-Fa-f]{6}$")
APPEARANCE_MODES = (
    "wireframe", "wireframe_with_glow", "transparent_surface",
    "surface_with_edges", "solid_visualization", "particle_representation",
    "hybrid",
)


def diagnostic(code: str, path: str, message: str,
               severity: str = "error", source: str = "adapter") -> dict:
    return Diagnostic(code=code, path=path, message=message,
                      severity=severity, source=source).to_dict()


def sanitize_id(value: Any, prefix: str = "obj") -> str:
    raw = str(value or "").strip()
    raw = re.sub(r"[^A-Za-z0-9_.\-/]+", "_", raw)
    raw = raw.strip("._-/")
    if not raw:
        raw = prefix
    if len(raw) > 128:
        raw = raw[:128]
    if not ID_RE.match(raw):
        raw = re.sub(r"[^A-Za-z0-9_.\-/]+", "_", prefix + "." + raw)[:128]
    return raw


def ensure_unique_ids(objects: List[dict], ctx: ConversionContext,
                      path: str = "/objects") -> None:
    seen = set()
    for index, obj in enumerate(objects):
        identifier = sanitize_id(obj.get("id"), "obj.{}".format(index))
        if identifier in seen:
            raise ConversionError(
                "duplicate object id: {}".format(identifier),
                [diagnostic("duplicate_id",
                            "{}/{}/id".format(path, index),
                            "object ids must be unique")])
        seen.add(identifier)
        obj["id"] = identifier


def parse_units(payload: dict, ctx: ConversionContext,
                path: str = "/units") -> float:
    value = payload.get("units", payload.get("unit", "m"))
    try:
        return unit_scale(value)
    except ValueError as error:
        raise ConversionError(str(error), [
            diagnostic("unsupported_unit", path, str(error))])


def parse_axis(payload: dict, ctx: ConversionContext,
               path: str = "/axis") -> str:
    value = payload.get("axis", "y_up")
    try:
        return normalize_axis(value)
    except ValueError as error:
        raise ConversionError(str(error), [
            diagnostic("unsupported_axis", path, str(error))])


def color_from(value: Any) -> Optional[str]:
    if isinstance(value, str):
        text = value.strip()
        if COLOR_RE.match(text):
            return text.upper().replace("#", "#")
        if re.match(r"^[0-9A-Fa-f]{6}$", text):
            return "#" + text.upper()
        return None
    if isinstance(value, (list, tuple)) and len(value) in (3, 4):
        if all(is_finite_number(item) for item in value):
            channels = [max(0, min(255, int(round(float(item) * 255.0))))
                        for item in value[:3]]
            return "#{:02X}{:02X}{:02X}".format(*channels)
    if isinstance(value, dict):
        channels = [value.get("r"), value.get("g"), value.get("b")]
        if all(is_finite_number(item) for item in channels):
            return "#{:02X}{:02X}{:02X}".format(*[
                max(0, min(255, int(round(float(item) * 255.0))))
                for item in channels])
    return None


def material_fields(material: Any, path: str,
                    ctx: ConversionContext) -> dict:
    """Map a generic material to the KHSE colour/appearance pair."""
    out: Dict[str, Any] = {}
    if material is None:
        return out
    if not isinstance(material, dict):
        ctx.warning("material_ignored", path,
                    "material is not an object; using the palette default")
        return out
    pbr = material.get("pbrMetallicRoughness")
    if not isinstance(pbr, dict):
        pbr = {}
    color_value = (material.get("color")
                   or material.get("base_color")
                   or material.get("baseColor")
                   or material.get("baseColorFactor")
                   or pbr.get("baseColorFactor"))
    color = color_from(color_value)
    if color:
        out["color"] = color
    elif color_value is not None:
        ctx.warning("color_ignored", path + "/color",
                    "colour is not #RRGGBB or an RGB array")
    alpha = material.get("opacity", material.get("alpha"))
    if alpha is None and isinstance(color_value, (list, tuple)) \
            and len(color_value) == 4:
        alpha = color_value[3]
    alpha = clean_number(alpha, 1.0) if alpha is not None else 1.0
    alpha = max(0.05, min(1.0, alpha))
    emissive_value = material.get("emissive")
    if emissive_value is None:
        emissive_factor = material.get("emissiveFactor")
        if isinstance(emissive_factor, (list, tuple)) and emissive_factor:
            emissive_value = max(
                clean_number(item, 0.0) for item in emissive_factor) * 2.0
    emissive = clean_number(emissive_value, 0.0)
    emissive = max(0.0, min(2.0, emissive))
    glow = clean_number(material.get("glow"), 0.0)
    glow = max(0.0, min(2.0, glow))
    mode = str(material.get("mode") or "").strip()
    if mode not in APPEARANCE_MODES:
        if alpha < 0.999:
            mode = "transparent_surface"
        elif mode:
            ctx.warning("appearance_mode_ignored", path + "/mode",
                        "unknown appearance mode; using surface_with_edges")
            mode = "surface_with_edges"
        else:
            mode = "surface_with_edges"
    appearance: Dict[str, Any] = {"mode": mode}
    if alpha < 0.999:
        appearance["opacity"] = round(alpha, 4)
    if emissive > 0.0:
        appearance["emissive"] = round(emissive, 4)
    if glow > 0.0:
        appearance["glow"] = round(glow, 4)
    out["appearance"] = appearance
    return out


def transform_from(value: Any, units: float, axis: str, ctx: ConversionContext,
                   path: str = "/transform") -> Dict[str, Any]:
    """Normalize a transform from common authoring spellings."""
    if value is None:
        return {}
    if not isinstance(value, dict):
        ctx.warning("transform_ignored", path,
                    "transform is not an object")
        return {}
    transform: Dict[str, Any] = {}
    if "matrix" in value:
        try:
            decomposed = decompose_matrix(value["matrix"])
        except (TypeError, ValueError) as error:
            raise ConversionError(
                "bad transform matrix: {}".format(error),
                [diagnostic("bad_matrix", path + "/matrix", str(error))])
        transform["translation"] = [
            float(item) * units for item in decomposed["translation"]]
        transform["rotation_euler_deg"] = convert_euler(
            decomposed["rotation_euler_deg"], axis)
        transform["scale"] = axis_scale(decomposed["scale"], axis)
        return transform

    translation_value = (value.get("translation")
                         or value.get("position")
                         or value.get("location"))
    if translation_value is not None:
        try:
            point = vec3(translation_value, path + "/translation")
        except ValueError as error:
            raise ConversionError(str(error), [
                diagnostic("bad_vec3", path + "/translation", str(error))])
        point = apply_axis(apply_scale(point, units), axis)
        transform["translation"] = point
    eps = value.get("rotation_euler_deg")
    if eps is None:
        eps = value.get("rotation_euler") or value.get("rotation_deg")
    if eps is not None:
        try:
            euler = vec3(eps, path + "/rotation_euler_deg")
        except ValueError as error:
            raise ConversionError(str(error), [
                diagnostic("bad_vec3", path + "/rotation_euler_deg",
                           str(error))])
        transform["rotation_euler_deg"] = convert_euler(euler, axis)
    elif value.get("rotation") is not None:
        rotation = value["rotation"]
        if isinstance(rotation, dict):
            quaternion = [
                clean_number(rotation.get("x"), 0.0),
                clean_number(rotation.get("y"), 0.0),
                clean_number(rotation.get("z"), 0.0),
                clean_number(rotation.get("w"), 1.0),
            ]
        elif isinstance(rotation, (list, tuple)) and len(rotation) == 4:
            quaternion = [clean_number(item) for item in rotation]
        else:
            quaternion = None
        if quaternion is not None:
            # Local import avoids a cycle at module import time.
            from ..geometry import quaternion_to_matrix, matrix_to_euler
            euler = matrix_to_euler(quaternion_to_matrix(quaternion))
            transform["rotation_euler_deg"] = convert_euler(euler, axis)
    scale_value = value.get("scale")
    if scale_value is not None:
        try:
            scale = vec3(scale_value, path + "/scale")
        except ValueError as error:
            raise ConversionError(str(error), [
                diagnostic("bad_vec3", path + "/scale", str(error))])
        scale = [max(1.0e-6, min(1000.0, abs(item))) for item in scale]
        transform["scale"] = axis_scale(scale, axis)
    return transform


def read_positions(value: Any, path: str, units: float, axis: str,
                   ctx: ConversionContext) -> List[float]:
    if not isinstance(value, list):
        raise ConversionError("positions must be an array",
                              [diagnostic("bad_positions", path,
                                          "positions must be an array")])
    if value and isinstance(value[0], (list, tuple)):
        points = []
        for index, point in enumerate(value):
            if not isinstance(point, (list, tuple)) or len(point) != 3:
                raise ConversionError(
                    "bad position {}".format(index),
                    [diagnostic("bad_position",
                                "{}/{}".format(path, index),
                                "each position needs xyz")])
            points.append(vec3(point, path))
        flat = flatten_positions(points)
    else:
        if len(value) % 3 != 0:
            raise ConversionError(
                "flat positions length must be a multiple of 3",
                [diagnostic("bad_positions", path,
                            "flat positions length must be a multiple of 3")])
        flat = []
        for index, item in enumerate(value):
            if not is_finite_number(item):
                raise ConversionError(
                    "bad position component {}".format(index),
                    [diagnostic("bad_position",
                                "{}/{}".format(path, index),
                                "position components must be finite")])
            flat.append(float(item))
    if not flat:
        raise ConversionError("mesh has no positions",
                              [diagnostic("empty_mesh", path,
                                          "mesh has no positions")])
    converted = []
    for index in range(0, len(flat), 3):
        point = apply_axis(apply_scale(flat[index:index + 3], units), axis)
        converted.extend(point)
    return converted


def read_index_array(value: Any, path: str, vertex_count: int,
                     stride: int, limit: int,
                     ctx: ConversionContext) -> List[int]:
    if value is None:
        return []
    if not isinstance(value, list):
        raise ConversionError("indices must be an array",
                              [diagnostic("bad_indices", path,
                                          "must be an array")])
    if len(value) % stride != 0:
        raise ConversionError(
            "index array length must be a multiple of {}".format(stride),
            [diagnostic("bad_indices", path,
                        "length must be a multiple of {}".format(stride))])
    if len(value) // stride > limit:
        raise ConversionError(
            "index budget exceeded",
            [diagnostic("budget", path,
                        "more than {} entries".format(limit * stride))])
    out = []
    for index, item in enumerate(value):
        if (not is_finite_number(item) or not float(item).is_integer()):
            raise ConversionError(
                "index {} is not an integer".format(index),
                [diagnostic("bad_index", "{}/{}".format(path, index),
                            "indices must be integers")])
        item = int(item)
        if item < 0 or item >= vertex_count:
            raise ConversionError(
                "index {} out of range".format(index),
                [diagnostic("index_range", "{}/{}".format(path, index),
                            "index out of range")])
        out.append(item)
    return out


class MeshBuilder:
    """Append-only triangle/edge accumulator with deterministic ordering."""

    def __init__(self) -> None:
        self.positions: List[List[float]] = []
        self.faces: List[int] = []
        self.edges: List[int] = []

    def add(self, point: Sequence[float]) -> int:
        self.positions.append([float(point[0]), float(point[1]),
                               float(point[2])])
        return len(self.positions) - 1

    def add_many(self, points: Iterable[Sequence[float]]) -> List[int]:
        return [self.add(point) for point in points]

    def triangle(self, a: int, b: int, c: int) -> None:
        if a == b or b == c or a == c:
            return
        self.faces.extend([a, b, c])

    def quad(self, a: int, b: int, c: int, d: int) -> None:
        self.triangle(a, b, c)
        self.triangle(a, c, d)

    def edge(self, a: int, b: int) -> None:
        if a != b:
            self.edges.extend([a, b])

    def fan(self, ring: Sequence[int], reverse: bool = False) -> None:
        if len(ring) < 3:
            return
        for index in range(1, len(ring) - 1):
            if reverse:
                self.triangle(ring[0], ring[index + 1], ring[index])
            else:
                self.triangle(ring[0], ring[index], ring[index + 1])

    def bridge(self, first: Sequence[int], second: Sequence[int],
               closed: bool = True) -> None:
        count = min(len(first), len(second))
        if count < 2:
            return
        limit = count if closed else count - 1
        for index in range(limit):
            nxt = (index + 1) % count
            self.quad(first[index], first[nxt], second[nxt], second[index])

    def geometry(self) -> dict:
        mesh: Dict[str, Any] = {
            "positions": flatten_positions(self.positions),
        }
        if self.faces:
            mesh["indices"] = self.faces
        if self.edges:
            mesh["edges"] = self.edges
        if not self.faces and not self.edges:
            raise ConversionError(
                "mesh has neither triangles nor edges",
                [diagnostic("empty_mesh", "/geometry/mesh",
                            "mesh has no faces or edges")])
        return {"mesh": mesh}

    def stats(self) -> dict:
        return {
            "vertices": len(self.positions),
            "triangles": len(self.faces) // 3,
            "edges": len(self.edges) // 2,
        }


def mesh_object(identifier: str, builder: MeshBuilder,
                role: str = "", color: Optional[str] = None,
                appearance: Optional[dict] = None,
                transform: Optional[dict] = None,
                parent: Optional[str] = None,
                visible: bool = True,
                name: Optional[str] = None,
                fidelity: Optional[str] = None,
                provenance: Optional[dict] = None,
                metadata: Optional[dict] = None) -> dict:
    obj: Dict[str, Any] = {
        "id": identifier,
        "type": "mesh",
        "geometry": builder.geometry(),
        "visible": bool(visible),
    }
    if parent:
        obj["parent"] = parent
    if transform:
        obj["transform"] = transform
    if role:
        obj["semantic_role"] = role
    if color:
        obj["color"] = color
    if appearance:
        obj["appearance"] = appearance
    if name:
        obj["name"] = str(name)[:128]
    if fidelity:
        obj["fidelity"] = str(fidelity)[:32]
    if provenance:
        obj["provenance"] = provenance
    if metadata:
        obj["metadata"] = metadata
    return obj


def primitive_object(identifier: str, kind: str, params: dict,
                     role: str = "", color: Optional[str] = None,
                     appearance: Optional[dict] = None,
                     transform: Optional[dict] = None,
                     parent: Optional[str] = None,
                     visible: bool = True,
                     name: Optional[str] = None,
                     fidelity: Optional[str] = None,
                     provenance: Optional[dict] = None,
                     metadata: Optional[dict] = None) -> dict:
    geometry: Dict[str, Any] = {"primitive": kind}
    if params:
        geometry["params"] = {
            str(key): float(value) for key, value in params.items()
            if is_finite_number(value)
        }
    obj: Dict[str, Any] = {
        "id": identifier,
        "type": "primitive",
        "geometry": geometry,
        "visible": bool(visible),
    }
    if parent:
        obj["parent"] = parent
    if transform:
        obj["transform"] = transform
    if role:
        obj["semantic_role"] = role
    if color:
        obj["color"] = color
    if appearance:
        obj["appearance"] = appearance
    if name:
        obj["name"] = str(name)[:128]
    if fidelity:
        obj["fidelity"] = str(fidelity)[:32]
    if provenance:
        obj["provenance"] = provenance
    if metadata:
        obj["metadata"] = metadata
    return obj


def procedural_object(identifier: str, builder: str, params: dict,
                      role: str = "", color: Optional[str] = None,
                      appearance: Optional[dict] = None,
                      transform: Optional[dict] = None,
                      parent: Optional[str] = None,
                      visible: bool = True,
                      name: Optional[str] = None,
                      fidelity: Optional[str] = None,
                      provenance: Optional[dict] = None,
                      metadata: Optional[dict] = None) -> dict:
    obj: Dict[str, Any] = {
        "id": identifier,
        "type": "mesh",
        "geometry": {"procedural": builder},
        "visible": bool(visible),
    }
    if params:
        obj["geometry"]["params"] = {
            str(key): float(value) for key, value in params.items()
            if is_finite_number(value)
        }
    if parent:
        obj["parent"] = parent
    if transform:
        obj["transform"] = transform
    if role:
        obj["semantic_role"] = role
    if color:
        obj["color"] = color
    if appearance:
        obj["appearance"] = appearance
    if name:
        obj["name"] = str(name)[:128]
    if fidelity:
        obj["fidelity"] = str(fidelity)[:32]
    if provenance:
        obj["provenance"] = provenance
    if metadata:
        obj["metadata"] = metadata
    return obj


def group_object(identifier: str, parent: Optional[str] = None,
                 transform: Optional[dict] = None,
                 name: Optional[str] = None) -> dict:
    obj: Dict[str, Any] = {"id": identifier, "type": "group"}
    if parent:
        obj["parent"] = parent
    if transform:
        obj["transform"] = transform
    if name:
        obj["name"] = str(name)[:128]
    return obj


def ring(center: Sequence[float], normal: Sequence[float],
         up: Sequence[float], radius: float, count: int) -> List[List[float]]:
    n = normalize(normal)
    reference = normalize(up)
    if abs(sum(n[i] * reference[i] for i in range(3))) > 0.99:
        reference = [1.0, 0.0, 0.0]
    u = normalize(cross(reference, n))
    v = normalize(cross(n, u))
    points = []
    for index in range(count):
        angle = 2.0 * math.pi * index / count
        points.append(add(center, add(
            scale_vec(u, math.cos(angle) * radius),
            scale_vec(v, math.sin(angle) * radius))))
    return points


def polyline_points(value: Any, path: str, units: float, axis: str,
                    ctx: ConversionContext) -> List[List[float]]:
    if not isinstance(value, list):
        raise ConversionError("polyline must be an array",
                              [diagnostic("bad_polyline", path,
                                          "must be an array")])
    points = []
    for index, point in enumerate(value):
        try:
            vec = vec3(point, "{}/{}".format(path, index))
        except ValueError as error:
            raise ConversionError(str(error), [
                diagnostic("bad_point", "{}/{}".format(path, index),
                           str(error))])
        points.append(apply_axis(apply_scale(vec, units), axis))
    return points
