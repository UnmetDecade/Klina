"""GLB / glTF adapter: read a binary glTF 2.0 container into KHSE.

Only local bytes are accepted. External buffer/image URIs are rejected rather
than fetched, and no extension, shader or script is executed. The adapter keeps
the node hierarchy and stable per-node/per-primitive IDs, maps PBR base colour
to KHSE colour, and reports every unsupported feature as a warning.
"""

from __future__ import annotations

import base64
import hashlib
import json
import math
import struct
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

from ..geometry import (
    apply_axis,
    apply_scale,
    bounds_of_positions,
    quaternion_to_matrix,
    matrix_to_euler,
    convert_euler,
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
    sanitize_id,
    transform_from,
)

MAX_GLB_BYTES = 8 * 1024 * 1024
JSON_CHUNK = 0x4E4F534A
BIN_CHUNK = 0x004E4942
COMPONENTS = {
    5120: ("b", 1),
    5121: ("B", 1),
    5122: ("h", 2),
    5123: ("H", 2),
    5125: ("I", 4),
    5126: ("f", 4),
}
TYPE_COMPONENTS = {
    "SCALAR": 1,
    "VEC2": 2,
    "VEC3": 3,
    "VEC4": 4,
    "MAT2": 4,
    "MAT3": 9,
    "MAT4": 16,
}


def _decode_payload(payload: Any) -> bytes:
    if isinstance(payload, (bytes, bytearray)):
        return bytes(payload)
    if isinstance(payload, str):
        text = payload.strip()
        if text.startswith("{"):
            try:
                payload = json.loads(text)
            except ValueError as error:
                raise ConversionError(
                    "GLB input is neither base64 nor a JSON object: {}".format(
                        error))
        else:
            try:
                return base64.b64decode(text, validate=True)
            except Exception as error:  # noqa: BLE001
                raise ConversionError("GLB base64 is invalid: {}".format(error))
    if isinstance(payload, dict):
        for key in ("base64", "glb_base64", "glb", "data"):
            value = payload.get(key)
            if isinstance(value, str):
                try:
                    return base64.b64decode(value, validate=True)
                except Exception as error:  # noqa: BLE001
                    raise ConversionError(
                        "GLB base64 is invalid: {}".format(error))
        if isinstance(payload.get("bytes"), list):
            return bytes(payload["bytes"])
    raise ConversionError(
        "GLB input needs base64 bytes",
        [diagnostic("bad_input", "/base64",
                    "provide the .glb file as base64")])


def _linear_to_srgb(value: float) -> float:
    value = max(0.0, min(1.0, float(value)))
    if value <= 0.0031308:
        return value * 12.92
    return 1.055 * (value ** (1.0 / 2.4)) - 0.055


def _srgb_hex(color: Sequence[float]) -> str:
    channels = [max(0, min(255, int(round(
        _linear_to_srgb(item) * 255.0)))) for item in color[:3]]
    return "#{:02X}{:02X}{:02X}".format(*channels)


class GlbAdapter(Adapter):
    descriptor = AdapterDescriptor(
        format="glb",
        version="2.0",
        description="Binary glTF 2.0 -> KHSE meshes, hierarchy and materials",
        capabilities=["glb_container", "node_hierarchy", "trs_and_matrix",
                      "triangles", "triangle_strips", "triangle_fans",
                      "lines", "base_color", "stable_ids", "asset_hash"],
        limitations=["external URIs are rejected", "textures are not rendered",
                     "skinning, morph targets and glTF animations are not "
                     "converted", "only the embedded BIN chunk is read"],
    )

    def convert(self, payload: Any,
                ctx: ConversionContext) -> IntermediateScene:
        if isinstance(payload, dict):
            options = payload
        else:
            options = {}
        units = parse_units(options, ctx) if options else 1.0
        axis = parse_axis(options, ctx) if options else "y_up"
        raw = _decode_payload(payload)
        if len(raw) > MAX_GLB_BYTES:
            raise ConversionError(
                "GLB exceeds the 8 MB conversion limit",
                [diagnostic("budget", "/", "GLB is larger than 8 MB")])
        doc, binary = self._parse_container(raw)
        ctx.bump("glb_bytes", len(raw))
        asset = doc.get("asset") or {}
        if not str(asset.get("version", "")).startswith("2"):
            raise ConversionError(
                "only glTF 2.x is supported",
                [diagnostic("unsupported_version", "/asset/version",
                            "asset.version must be 2.x")])
        required = doc.get("extensionsRequired") or []
        if required:
            ctx.warning("extensions_not_applied", "/extensionsRequired",
                        "required extensions are not applied: "
                        + ", ".join(str(item) for item in required))
        buffers = doc.get("buffers") or []
        if not isinstance(buffers, list):
            raise ConversionError("buffers must be an array")
        if len(buffers) > 1:
            ctx.warning("multiple_buffers_unsupported", "/buffers",
                        "only the first embedded buffer is read")
        for index, buffer in enumerate(buffers):
            if isinstance(buffer, dict) and buffer.get("uri"):
                raise ConversionError(
                    "external GLB buffers are not allowed",
                    [diagnostic("external_uri",
                                "/buffers/{}/uri".format(index),
                                "local embedded BIN chunk only")])
        if buffers and binary is None:
            raise ConversionError("GLB has no BIN chunk")
        self.doc = doc
        self.binary = binary or b""
        self.units = units
        self.axis = axis
        self.ctx = ctx
        self.buffer_views = doc.get("bufferViews") or []
        self.accessors = doc.get("accessors") or []
        self.materials = doc.get("materials") or []
        self.texture_warning = False
        self.instancing_warning = False
        self._check_uris(doc)
        scene = IntermediateScene()
        scene.provenance = {
            "format": "glb",
            "version": "2.0",
            "source_adapter": "scene_converter.glb",
            "adapter_version": "1.0.0",
            "asset_hash": hashlib.sha256(raw).hexdigest(),
            "generator": str(asset.get("generator", ""))[:128],
        }
        gltf_scene = self._scene_entry()
        if isinstance(gltf_scene, dict):
            name = gltf_scene.get("name")
            scene.scene.update({
                "title": str(name or "Imported glTF scene")[:512],
                "domain": "imported.gltf",
                "duration": 8.0,
            })
        if "animations" in doc:
            ctx.warning("gltf_animations_not_converted", "/animations",
                        "glTF animation channels are not mapped to KHSE")
        if "skins" in doc:
            ctx.warning("gltf_skins_not_converted", "/skins",
                        "skinned meshes are imported as their bind pose")
        nodes = doc.get("nodes") or []
        if not isinstance(nodes, list):
            raise ConversionError("nodes must be an array")
        roots = self._roots(gltf_scene, nodes)
        for index in roots:
            if not isinstance(index, int) or index < 0 or index >= len(nodes):
                ctx.warning("bad_scene_root", "/scenes",
                            "scene root index is out of range; skipped")
                continue
            self._node(index, nodes, scene, parent=None, depth=0)
        if not scene.objects:
            raise ConversionError(
                "GLB produced no drawable nodes",
                [diagnostic("empty_scene", "/", "no mesh or line node")])
        if self.instancing_warning:
            ctx.warning("instancing_expanded", "/nodes",
                        "instanced meshes are expanded as independent objects")
        return scene

    # --- container / accessors ------------------------------------------
    def _parse_container(self, raw: bytes) -> Tuple[dict, Optional[bytes]]:
        if len(raw) < 20:
            raise ConversionError("GLB is too short")
        magic, version, length = struct.unpack_from("<4sII", raw, 0)
        if magic != b"glTF":
            raise ConversionError(
                "not a GLB container",
                [diagnostic("bad_magic", "/", "expected glTF magic")])
        if version != 2:
            raise ConversionError(
                "only GLB version 2 is supported",
                [diagnostic("unsupported_version", "/", str(version))])
        if length > len(raw) or length < 20:
            raise ConversionError("GLB length header is invalid")
        offset = 12
        doc = None
        binary = None
        while offset + 8 <= length:
            chunk_length, chunk_type = struct.unpack_from(
                "<II", raw, offset)
            offset += 8
            if offset + chunk_length > length:
                raise ConversionError("GLB chunk exceeds container length")
            chunk = raw[offset:offset + chunk_length]
            offset += chunk_length
            if chunk_type == JSON_CHUNK and doc is None:
                try:
                    doc = json.loads(chunk.rstrip(b" \t\r\n\x00").decode(
                        "utf-8"))
                except (UnicodeDecodeError, ValueError) as error:
                    raise ConversionError(
                        "GLB JSON chunk is invalid: {}".format(error))
            elif chunk_type == BIN_CHUNK and binary is None:
                binary = chunk
        if not isinstance(doc, dict):
            raise ConversionError("GLB has no JSON chunk")
        return doc, binary

    def _read_accessor(self, index: int) -> List[Any]:
        if not isinstance(index, int) or index < 0 or index >= len(
                self.accessors):
            raise ConversionError("accessor index out of range")
        accessor = self.accessors[index]
        if not isinstance(accessor, dict):
            raise ConversionError("accessor is not an object")
        if accessor.get("sparse"):
            raise ConversionError(
                "sparse accessors are not supported",
                [diagnostic("sparse_accessor", "/accessors/{}".format(index),
                            "sparse accessors are not converted")])
        component = accessor.get("componentType")
        if component not in COMPONENTS:
            raise ConversionError("unsupported accessor componentType")
        type_name = accessor.get("type")
        if type_name not in TYPE_COMPONENTS:
            raise ConversionError("unsupported accessor type")
        components = TYPE_COMPONENTS[type_name]
        code, size = COMPONENTS[component]
        count = int(accessor.get("count", 0))
        if count < 0 or count > 1_000_000:
            raise ConversionError("accessor count out of range")
        view_index = accessor.get("bufferView")
        if view_index is None:
            raise ConversionError("accessor has no bufferView")
        if (not isinstance(view_index, int) or view_index < 0
                or view_index >= len(self.buffer_views)):
            raise ConversionError("bufferView index out of range")
        view = self.buffer_views[view_index]
        if not isinstance(view, dict):
            raise ConversionError("bufferView is not an object")
        if int(view.get("buffer", 0)) != 0:
            raise ConversionError("only buffer 0 is available")
        base = int(view.get("byteOffset", 0)) + int(
            accessor.get("byteOffset", 0))
        stride = int(view.get("byteStride") or (components * size))
        if stride < components * size:
            raise ConversionError("bufferView stride is too small")
        end = base + stride * max(0, count - 1) + components * size
        if base < 0 or end > len(self.binary):
            raise ConversionError("accessor reads past the BIN chunk")
        fmt = "<" + code * components
        out = []
        for item in range(count):
            values = struct.unpack_from(fmt, self.binary, base + item * stride)
            out.append(values[0] if components == 1 else values)
        return out

    def _check_uris(self, value: Any) -> None:
        if isinstance(value, dict):
            if isinstance(value.get("uri"), str):
                ctx = self.ctx
                ctx.warning("external_uri_ignored", "/",
                            "external texture URI is not fetched")
            for item in value.values():
                self._check_uris(item)
        elif isinstance(value, list):
            for item in value:
                self._check_uris(item)

    def _scene_entry(self) -> Optional[dict]:
        scenes = self.doc.get("scenes") or []
        index = self.doc.get("scene", 0)
        if isinstance(scenes, list) and 0 <= int(index) < len(scenes):
            entry = scenes[int(index)]
            return entry if isinstance(entry, dict) else None
        return None

    def _roots(self, gltf_scene: Optional[dict], nodes: List[Any]) -> List[int]:
        if gltf_scene and isinstance(gltf_scene.get("nodes"), list):
            return [item for item in gltf_scene["nodes"]
                    if isinstance(item, int)]
        child_set = set()
        for node in nodes:
            if isinstance(node, dict):
                child_set.update(
                    item for item in (node.get("children") or [])
                    if isinstance(item, int))
        return [index for index in range(len(nodes)) if index not in child_set]

    # --- node traversal -------------------------------------------------
    def _node(self, index: int, nodes: List[Any], scene: IntermediateScene,
              parent: Optional[str], depth: int) -> None:
        if depth > 128:
            raise ConversionError(
                "GLB node hierarchy is too deep",
                [diagnostic("cycle", "/nodes", "node depth exceeds 128")])
        if index < 0 or index >= len(nodes):
            self.ctx.warning("bad_node", "/nodes",
                             "node index is out of range; skipped")
            return
        node = nodes[index]
        if not isinstance(node, dict):
            self.ctx.warning("bad_node", "/nodes/{}".format(index),
                             "node is not an object; skipped")
            return
        identifier = "node.{}".format(index)
        name = node.get("name")
        if isinstance(name, str) and name:
            identifier = sanitize_id(
                "node.{}.{}".format(index, name), identifier)
        transform = self._node_transform(node, index)
        mesh_index = node.get("mesh")
        children = [item for item in (node.get("children") or [])
                    if isinstance(item, int)]
        group_id = identifier
        if mesh_index is not None or children:
            scene.objects.append(group_object(
                group_id, parent, transform,
                str(name)[:128] if isinstance(name, str) else None))
        if mesh_index is not None:
            self._mesh(mesh_index, group_id, node, index, scene)
        for child in children:
            self._node(child, nodes, scene, group_id, depth + 1)

    def _node_transform(self, node: dict, index: int) -> dict:
        if "matrix" in node:
            value = {"matrix": node["matrix"]}
        else:
            value = {
                key: node[key] for key in
                ("translation", "rotation", "scale") if key in node
            }
        return transform_from(value, self.units, self.axis, self.ctx,
                              "/nodes/{}/transform".format(index))

    def _mesh(self, mesh_index: int, parent: str, node: dict,
              node_index: int, scene: IntermediateScene) -> None:
        meshes = self.doc.get("meshes") or []
        if (not isinstance(mesh_index, int) or mesh_index < 0
                or mesh_index >= len(meshes)):
            self.ctx.warning("bad_mesh", "/nodes/{}/mesh".format(node_index),
                             "mesh index is out of range; skipped")
            return
        mesh = meshes[mesh_index]
        if not isinstance(mesh, dict):
            return
        primitives = mesh.get("primitives") or []
        if "weights" in mesh or "targets" in mesh:
            self.ctx.warning("morph_targets_not_converted",
                             "/meshes/{}".format(mesh_index),
                             "morph targets are ignored")
        for primitive_index, primitive in enumerate(primitives):
            if not isinstance(primitive, dict):
                continue
            self._primitive(primitive, mesh_index, primitive_index,
                            node_index, parent, scene)

    def _primitive(self, primitive: dict, mesh_index: int,
                   primitive_index: int, node_index: int, parent: str,
                   scene: IntermediateScene) -> None:
        attributes = primitive.get("attributes") or {}
        position_index = attributes.get("POSITION")
        if not isinstance(position_index, int):
            self.ctx.warning(
                "primitive_without_position",
                "/meshes/{}/primitives/{}".format(mesh_index,
                                                  primitive_index),
                "primitive has no POSITION attribute; skipped")
            return
        positions_raw = self._read_accessor(position_index)
        positions: List[float] = []
        for item in positions_raw:
            if not isinstance(item, (tuple, list)) or len(item) < 3:
                raise ConversionError("POSITION accessor is not VEC3")
            point = apply_axis(apply_scale(
                [float(item[0]), float(item[1]), float(item[2])],
                self.units), self.axis)
            positions.extend(point)
        vertex_count = len(positions) // 3
        raw_indices = None
        if isinstance(primitive.get("indices"), int):
            raw_indices = [int(item) for item in
                           self._read_accessor(primitive["indices"])]
        mode = int(primitive.get("mode", 4))
        builder = MeshBuilder()
        for offset in range(0, len(positions), 3):
            builder.add(positions[offset:offset + 3])
        if mode == 4:
            indices = raw_indices or list(range(vertex_count))
            if len(indices) % 3:
                self.ctx.warning(
                    "odd_triangle_count",
                    "/meshes/{}/primitives/{}".format(mesh_index,
                                                      primitive_index),
                    "triangle list length is not a multiple of 3")
            builder.faces.extend(indices[:len(indices) - len(indices) % 3])
        elif mode == 5:
            indices = raw_indices or list(range(vertex_count))
            for item in range(len(indices) - 2):
                if item % 2 == 0:
                    builder.triangle(indices[item], indices[item + 1],
                                     indices[item + 2])
                else:
                    builder.triangle(indices[item + 1], indices[item],
                                     indices[item + 2])
        elif mode == 6:
            indices = raw_indices or list(range(vertex_count))
            for item in range(1, len(indices) - 1):
                builder.triangle(indices[0], indices[item],
                                 indices[item + 1])
        elif mode in (1, 2, 3):
            indices = raw_indices or list(range(vertex_count))
            if mode == 1:
                pairs = zip(indices[0::2], indices[1::2])
            elif mode == 2:
                pairs = zip(indices, indices[1:] + indices[:1])
            else:
                pairs = zip(indices, indices[1:])
            for first, second in pairs:
                builder.edge(first, second)
        else:
            self.ctx.warning(
                "primitive_mode_unsupported",
                "/meshes/{}/primitives/{}".format(mesh_index,
                                                  primitive_index),
                "glTF primitive mode {} is not drawable; skipped".format(mode))
            return
        material = None
        if isinstance(primitive.get("material"), int):
            material_index = primitive["material"]
            if 0 <= material_index < len(self.materials):
                material = self.materials[material_index]
                self._texture_warning(material)
        material_for_khse = material
        if isinstance(material, dict):
            material_for_khse = dict(material)
            pbr = material.get("pbrMetallicRoughness") or {}
            factor = pbr.get("baseColorFactor") if isinstance(pbr, dict) else None
            if isinstance(factor, (list, tuple)) and len(factor) >= 3:
                material_for_khse["color"] = _srgb_hex(factor)
                if len(factor) == 4:
                    material_for_khse["opacity"] = factor[3]
        fields = material_fields(material_for_khse, "/materials", self.ctx)
        color = fields.get("color")
        appearance = fields.get("appearance")
        node = (self.doc.get("nodes") or [])
        node_name = ""
        if 0 <= node_index < len(node) and isinstance(node[node_index], dict):
            node_name = str(node[node_index].get("name") or "")
        primitive_name = "{}.{}".format(
            node_name or "node{}".format(node_index), primitive_index)
        object_entry = mesh_object(
            sanitize_id("{}.p{}".format(parent, primitive_index)),
            builder, role=primitive_name[:64], color=color,
            appearance=appearance, transform={}, parent=parent,
            visible=True, name=primitive_name[:128], fidelity="imported",
            provenance={
                "source_adapter": "scene_converter.glb",
                "asset_hash": hashlib.sha256(
                    self.binary).hexdigest()[:32],
                "node_index": node_index,
                "mesh_index": mesh_index,
                "primitive_index": primitive_index,
            },
            metadata={"gltf_mode": mode})
        bounds = bounds_of_positions(builder.positions)
        object_entry["bounds"] = [round(value, 6)
                                  for value in bounds["min"] + bounds["max"]]
        scene.objects.append(object_entry)

    def _texture_warning(self, material: Any) -> None:
        if self.texture_warning or not isinstance(material, dict):
            return
        pbr = material.get("pbrMetallicRoughness") or {}
        if any(key in pbr for key in (
                "baseColorTexture", "metallicRoughnessTexture")) \
                or "normalTexture" in material \
                or "emissiveTexture" in material \
                or "occlusionTexture" in material:
            self.ctx.warning("gltf_textures_not_rendered", "/materials",
                            "GLB textures are referenced but KHSE has no "
                            "texture stage; base colours are used")
            self.texture_warning = True
