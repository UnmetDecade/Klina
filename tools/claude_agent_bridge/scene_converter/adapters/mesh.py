"""Mesh / surface adapter: positions + indices/edges -> inline KHSE meshes."""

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
    read_index_array,
    read_positions,
    sanitize_id,
    transform_from,
)


class MeshAdapter(Adapter):
    descriptor = AdapterDescriptor(
        format="mesh",
        version="1.0",
        description="Indexed triangle/edge mesh bundles -> KHSE inline meshes",
        capabilities=["positions", "triangle_indices", "structural_edges",
                      "groups", "material_to_colour", "bounds",
                      "stable_ids"],
        limitations=["no textures", "no skinning", "no morph targets"],
    )

    def convert(self, payload: Any,
                ctx: ConversionContext) -> IntermediateScene:
        if not isinstance(payload, dict):
            raise ConversionError(
                "mesh input must be an object",
                [diagnostic("bad_input", "/", "expected an object")])
        units = parse_units(payload, ctx)
        axis = parse_axis(payload, ctx)
        entries = payload.get("objects")
        if entries is None:
            if "positions" in payload:
                entries = [payload]
            elif isinstance(payload.get("mesh"), dict):
                entry = dict(payload["mesh"])
                entry.setdefault("id", "mesh.main")
                entries = [entry]
            else:
                entries = []
        if not isinstance(entries, list) or not entries:
            raise ConversionError(
                "mesh input needs a non-empty objects array",
                [diagnostic("required", "/objects",
                            "at least one mesh object is required")])
        scene = IntermediateScene()
        scene.provenance = {
            "format": "mesh",
            "version": "1.0",
            "source_adapter": "scene_converter.mesh",
            "conversion_version": "1.0.0",
        }
        if isinstance(payload.get("scene"), dict):
            scene.scene.update(payload["scene"])
        if isinstance(payload.get("visual_style"), dict):
            scene.visual_style.update(payload["visual_style"])
        if isinstance(payload.get("camera"), dict):
            scene.camera.update(payload["camera"])
        for index, entry in enumerate(entries):
            self._add_entry(entry, index, scene, ctx, units, axis,
                            parent=None)
        if not scene.objects:
            raise ConversionError(
                "mesh input produced no objects",
                [diagnostic("empty_scene", "/objects",
                            "no drawable mesh object was produced")])
        return scene

    def _add_entry(self, entry: Any, index: int, scene: IntermediateScene,
                   ctx: ConversionContext, units: float, axis: str,
                   parent: Optional[str]) -> None:
        path = "/objects/{}".format(index)
        if not isinstance(entry, dict):
            raise ConversionError(
                "mesh object must be an object",
                [diagnostic("type", path, "expected an object")])
        identifier = sanitize_id(entry.get("id"), "mesh.{}".format(index))
        kind = str(entry.get("type") or "mesh")
        own_parent = entry.get("parent") or parent
        own_parent = sanitize_id(own_parent, "group") if own_parent else None
        transform = transform_from(entry.get("transform"), units, axis, ctx,
                                   path + "/transform")
        if kind == "group":
            scene.objects.append(group_object(
                identifier, own_parent, transform, entry.get("name")))
            for child_index, child in enumerate(entry.get("children") or []):
                self._add_entry(child, index * 1000 + child_index, scene, ctx,
                                units, axis, identifier)
            return

        geometry = entry.get("geometry")
        mesh_source: Any = entry
        if isinstance(geometry, dict) and isinstance(geometry.get("mesh"), dict):
            mesh_source = geometry["mesh"]
        elif isinstance(entry.get("mesh"), dict):
            mesh_source = entry["mesh"]
        positions_value = mesh_source.get("positions")
        if positions_value is None:
            raise ConversionError(
                "mesh object {} has no positions".format(identifier),
                [diagnostic("required", path + "/positions",
                            "positions are required")])
        positions = read_positions(positions_value, path + "/positions",
                                   units, axis, ctx)
        vertex_count = len(positions) // 3
        indices = read_index_array(mesh_source.get("indices"),
                                   path + "/indices", vertex_count, 3,
                                   24000, ctx)
        edges = read_index_array(mesh_source.get("edges"),
                                 path + "/edges", vertex_count, 2, 36000, ctx)
        if not indices and not edges:
            raise ConversionError(
                "mesh object {} has neither indices nor edges".format(
                    identifier),
                [diagnostic("required", path,
                            "indices or edges are required")])
        builder = MeshBuilder()
        for offset in range(0, len(positions), 3):
            builder.add(positions[offset:offset + 3])
        builder.faces.extend(indices)
        builder.edges.extend(edges)
        geometry_out = builder.geometry()
        bounds = bounds_of_positions(builder.positions)
        flat_bounds = bounds["min"] + bounds["max"]
        material = entry.get("material")
        fields = material_fields(material, path + "/material", ctx)
        direct_color = color_from(entry.get("color"))
        color = direct_color or fields.get("color")
        appearance = fields.get("appearance")
        if isinstance(entry.get("appearance"), dict):
            appearance = dict(entry["appearance"])
        role = str(entry.get("semantic_role")
                   or entry.get("role")
                   or entry.get("name")
                   or identifier)[:64]
        object_entry = mesh_object(
            identifier, builder, role=role, color=color,
            appearance=appearance, transform=transform, parent=own_parent,
            visible=entry.get("visible", True) is not False,
            name=entry.get("name"),
            fidelity=entry.get("fidelity", "imported"),
            provenance=entry.get("provenance") or {
                "source_adapter": "scene_converter.mesh",
                "adapter_version": "1.0.0",
            },
            metadata=entry.get("metadata"))
        object_entry["geometry"] = geometry_out
        object_entry["bounds"] = [round(value, 6) for value in flat_bounds]
        scene.objects.append(object_entry)
