"""Scene Graph adapter: nodes, transforms, materials and cameras -> KHSE.

This is the structured interchange format for planners and multi-agent output.
It is data only: a node that carries code, a shell command or a shader source is
rejected before anything reaches the host.
"""

from __future__ import annotations

from typing import Any, Dict, List, Optional

from ..geometry import bounds_of_positions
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
    material_fields,
    mesh_object,
    parse_axis,
    parse_units,
    primitive_object,
    procedural_object,
    read_index_array,
    read_positions,
    sanitize_id,
    transform_from,
)

FORBIDDEN_KEYS = {
    "code", "script", "scripts", "exec", "execute", "shell", "command",
    "commands", "shader", "shader_source", "eval", "python",
}
PRIMITIVES = {"box", "sphere", "cylinder", "cone", "torus", "capsule"}


def _reject_code(value: Any, path: str) -> None:
    if isinstance(value, dict):
        for key, item in value.items():
            child = path + "/" + str(key)
            if str(key).lower() in FORBIDDEN_KEYS:
                raise ConversionError(
                    "scene graph contains executable content",
                    [diagnostic("code_execution_blocked", child,
                                "model-generated code is never executed on "
                                "the host", severity="error")])
            _reject_code(item, child)
    elif isinstance(value, list):
        for index, item in enumerate(value):
            _reject_code(item, "{}/{}".format(path, index))


class SceneGraphAdapter(Adapter):
    descriptor = AdapterDescriptor(
        format="scene_graph",
        version="1.0",
        description="Structured scene graph -> KHSE objects, camera and motion",
        capabilities=["groups", "transforms", "primitives", "procedural",
                      "inline_mesh", "materials", "camera", "animations",
                      "lighting", "stable_ids"],
        limitations=["no executable nodes", "no texture images",
                     "instancing is expanded, not GPU-instanced"],
    )

    def convert(self, payload: Any,
                ctx: ConversionContext) -> IntermediateScene:
        if not isinstance(payload, dict):
            raise ConversionError(
                "scene graph input must be an object",
                [diagnostic("bad_input", "/", "expected an object")])
        _reject_code(payload, "/")
        units = parse_units(payload, ctx)
        axis = parse_axis(payload, ctx)
        nodes = payload.get("nodes")
        if not isinstance(nodes, list) or not nodes:
            raise ConversionError(
                "scene graph needs a non-empty nodes array",
                [diagnostic("required", "/nodes",
                            "at least one node is required")])
        scene = IntermediateScene()
        scene.provenance = {
            "format": "scene_graph",
            "version": "1.0",
            "source_adapter": "scene_converter.scene_graph",
            "conversion_version": "1.0.0",
        }
        if isinstance(payload.get("scene"), dict):
            scene.scene.update(payload["scene"])
        if isinstance(payload.get("visual_style"), dict):
            scene.visual_style.update(payload["visual_style"])
        if isinstance(payload.get("environment"), dict):
            scene.environment.update(payload["environment"])
        self._lighting(payload.get("lights"), scene, ctx)
        self._camera(payload.get("camera"), scene, ctx)
        seen = set()
        for index, node in enumerate(nodes):
            self._node(node, index, scene, ctx, units, axis, None, seen)
        if not scene.objects:
            raise ConversionError(
                "scene graph produced no objects",
                [diagnostic("empty_scene", "/nodes",
                            "no drawable node was produced")])
        self._animations(payload.get("animations"), scene, ctx)
        return scene

    def _node(self, node: Any, index: int, scene: IntermediateScene,
              ctx: ConversionContext, units: float, axis: str,
              parent: Optional[str], seen: set) -> None:
        path = "/nodes/{}".format(index)
        if not isinstance(node, dict):
            raise ConversionError(
                "node must be an object",
                [diagnostic("type", path, "expected an object")])
        identifier = sanitize_id(node.get("id"), "node.{}".format(index))
        if identifier in seen:
            raise ConversionError(
                "duplicate node id: {}".format(identifier),
                [diagnostic("duplicate_id", path + "/id",
                            "node ids must be unique")])
        seen.add(identifier)
        kind = str(node.get("type") or "mesh")
        own_parent = node.get("parent") or parent
        own_parent = sanitize_id(own_parent, "group") if own_parent else None
        transform = transform_from(node.get("transform"), units, axis, ctx,
                                   path + "/transform")
        geometry = node.get("geometry")
        if kind == "group" or geometry is None:
            scene.objects.append(group_object(
                identifier, own_parent, transform, node.get("name")))
        elif not isinstance(geometry, dict):
            raise ConversionError(
                "node geometry must be an object",
                [diagnostic("type", path + "/geometry",
                            "expected an object")])
        else:
            self._geometry_node(identifier, node, geometry, path, scene, ctx,
                                units, axis, own_parent, transform)
        for child_index, child in enumerate(node.get("children") or []):
            self._node(child, index * 1000 + child_index, scene, ctx, units,
                       axis, identifier, seen)

    def _geometry_node(self, identifier: str, node: dict, geometry: dict,
                       path: str, scene: IntermediateScene,
                       ctx: ConversionContext, units: float, axis: str,
                       parent: Optional[str], transform: dict) -> None:
        material = node.get("material")
        fields = material_fields(material, path + "/material", ctx)
        color = color_from(node.get("color")) or fields.get("color")
        appearance = fields.get("appearance")
        role = str(node.get("semantic_role") or node.get("role")
                   or node.get("name") or identifier)[:64]
        common = dict(
            role=role, color=color, appearance=appearance,
            transform=transform, parent=parent,
            visible=node.get("visible", True) is not False,
            name=node.get("name"),
            fidelity=node.get("fidelity", "illustrative"),
            provenance=node.get("provenance") or {
                "source_adapter": "scene_converter.scene_graph",
                "adapter_version": "1.0.0",
            },
            metadata=node.get("metadata"))
        if isinstance(geometry.get("primitive"), str):
            kind = geometry["primitive"].strip().lower()
            if kind not in PRIMITIVES:
                raise ConversionError(
                    "unknown primitive {}".format(kind),
                    [diagnostic("unknown_primitive", path + "/geometry/primitive",
                                "unknown primitive")])
            params = geometry.get("params") or {}
            if not isinstance(params, dict):
                raise ConversionError(
                    "primitive params must be an object",
                    [diagnostic("bad_params", path + "/geometry/params",
                                "expected an object")])
            scene.objects.append(primitive_object(
                identifier, kind, params, **common))
            return
        if isinstance(geometry.get("procedural"), str):
            params = geometry.get("params") or {}
            scene.objects.append(procedural_object(
                identifier, geometry["procedural"], params, **common))
            return
        if isinstance(geometry.get("asset"), str):
            object_entry = primitive_object(
                identifier, "box", {}, **common)
            object_entry["type"] = "mesh"
            object_entry["geometry"] = {
                "asset": geometry["asset"],
            }
            if isinstance(geometry.get("params"), dict):
                object_entry["geometry"]["params"] = geometry["params"]
            scene.objects.append(object_entry)
            return
        mesh = geometry.get("mesh")
        if not isinstance(mesh, dict):
            raise ConversionError(
                "geometry has no known source",
                [diagnostic("bad_geometry", path + "/geometry",
                            "primitive, procedural, asset or mesh is required")])
        positions = read_positions(mesh.get("positions"),
                                   path + "/geometry/mesh/positions",
                                   units, axis, ctx)
        count = len(positions) // 3
        indices = read_index_array(mesh.get("indices"),
                                   path + "/geometry/mesh/indices", count, 3,
                                   24000, ctx)
        edges = read_index_array(mesh.get("edges"),
                                 path + "/geometry/mesh/edges", count, 2,
                                 36000, ctx)
        if not indices and not edges:
            raise ConversionError(
                "inline mesh needs indices or edges",
                [diagnostic("empty_mesh", path + "/geometry/mesh",
                            "indices or edges are required")])
        builder = MeshBuilder()
        for offset in range(0, len(positions), 3):
            builder.add(positions[offset:offset + 3])
        builder.faces.extend(indices)
        builder.edges.extend(edges)
        object_entry = mesh_object(identifier, builder, **common)
        bounds = bounds_of_positions(builder.positions)
        object_entry["bounds"] = [round(value, 6)
                                  for value in bounds["min"] + bounds["max"]]
        scene.objects.append(object_entry)

    def _lighting(self, lights: Any, scene: IntermediateScene,
                  ctx: ConversionContext) -> None:
        if not isinstance(lights, list) or not lights:
            return
        first = lights[0]
        if not isinstance(first, dict):
            ctx.warning("light_ignored", "/lights/0",
                        "light is not an object")
            return
        direction = first.get("direction") or first.get("key_direction")
        lighting = {}
        if isinstance(direction, list) and len(direction) == 3:
            lighting["key_direction"] = direction
        color = color_from(first.get("color"))
        if color:
            lighting["key_color"] = color
        for key in ("intensity", "ambient", "fill"):
            if isinstance(first.get(key), (int, float)):
                lighting[key] = float(first[key])
        if lighting:
            scene.lighting = lighting
        if len(lights) > 1:
            ctx.warning("multi_light_flattened", "/lights",
                        "KHSE has one key light; extra lights were not "
                        "silently invented")

    def _camera(self, camera: Any, scene: IntermediateScene,
                ctx: ConversionContext) -> None:
        if not isinstance(camera, dict):
            return
        if isinstance(camera.get("shots"), list) and camera["shots"]:
            scene.camera.update({
                key: camera[key] for key in
                ("projection", "fov_degrees", "near", "far", "auto_frame",
                 "frame_margin", "shots") if key in camera})
            return
        position = camera.get("position")
        target = camera.get("target")
        if isinstance(position, list) and isinstance(target, list):
            duration = float((scene.scene or {}).get("duration", 8.0))
            scene.camera.update({
                "projection": camera.get("projection", "perspective"),
                "fov_degrees": camera.get("fov_degrees", 42),
                "near": camera.get("near", 0.05),
                "far": camera.get("far", 500),
                "auto_frame": camera.get("auto_frame", True),
                "frame_margin": camera.get("frame_margin", 1.35),
                "shots": [{
                    "id": "graph.establishing",
                    "preset": "establishing",
                    "position": position,
                    "target": target,
                    "start": 0.0,
                    "end": duration,
                    "transition_seconds": 0.8,
                    "transition_easing": "ease_in_out",
                }],
            })

    def _animations(self, animations: Any, scene: IntermediateScene,
                    ctx: ConversionContext) -> None:
        if animations is None:
            return
        if not isinstance(animations, list):
            ctx.warning("animations_ignored", "/animations",
                        "animations must be an array")
            return
        for index, item in enumerate(animations):
            if not isinstance(item, dict):
                ctx.warning("animation_ignored",
                            "/animations/{}".format(index),
                            "animation is not an object")
                continue
            entry = dict(item)
            if "node" in entry and "target" not in entry:
                entry["target"] = entry.pop("node")
            if "property" not in entry or "keyframes" not in entry:
                ctx.warning("animation_ignored",
                            "/animations/{}".format(index),
                            "animation needs property and keyframes")
                continue
            scene.animations.append(entry)
