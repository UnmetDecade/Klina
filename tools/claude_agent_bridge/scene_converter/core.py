"""Scene Converter core: registry, normalization, compilation, diagnostics.

The pipeline is fixed for every format:

    payload -> Adapter -> IntermediateScene -> Normalize -> KHSE document
            -> scene_plan structural validation -> handle / render

Adapters never write to the desktop and never execute model code. The core
adds budgets, stable-ID checks, cache and stage metrics so an adapter cannot
quietly diverge from the one scene protocol.
"""

from __future__ import annotations

import copy
import hashlib
import json
import threading
import time
from collections import OrderedDict
from typing import Any, Dict, List, Optional

import scene_plan

from .types import (
    Adapter,
    AdapterRegistry,
    ConversionCancelled,
    ConversionContext,
    ConversionError,
    ConversionResult,
    Diagnostic,
    IntermediateScene,
)

CONVERTER_VERSION = "1.0.0"
MAX_OBJECTS = 256
MAX_INLINE_VERTICES = 12000
MAX_INLINE_TRIANGLES = 24000
MAX_INLINE_EDGES = 36000
CACHE_LIMIT = 32

SCHEMA_NAME = "khse.scene"
SCHEMA_VERSION = "1.0"

DEFAULT_STYLE = {
    "mode": "holographic_wireframe",
    "preset": "custom",
    "primary_color": "#39D8FF",
    "secondary_color": "#1688B8",
    "accent_color": "#B7F3FF",
    "line_width": 1.2,
    "glow_intensity": 0.22,
    "bloom": 0.0,
    "exposure": 1.0,
    "dof": 0.0,
}


def default_scene_document(fmt: str, scene_id: str = "",
                           title: str = "", domain: str = "",
                           duration: float = 8.0) -> dict:
    """A complete, valid KHSE skeleton around converted content."""
    safe_format = "".join(
        ch if ch.isalnum() or ch in "._-" else "_" for ch in (fmt or "scene"))
    identifier = scene_id or "converted." + safe_format
    identifier = scene_plan_safe_id(identifier)
    scene_title = title or "Converted {} scene".format(safe_format)
    scene_domain = domain or "converted." + safe_format
    return {
        "schema": SCHEMA_NAME,
        "version": SCHEMA_VERSION,
        "scene": {
            "id": identifier,
            "title": scene_title,
            "domain": scene_domain,
            "duration": max(0.1, min(600.0, float(duration))),
        },
        "environment": {"background": "black"},
        "visual_style": copy.deepcopy(DEFAULT_STYLE),
        "camera": {
            "projection": "perspective",
            "fov_degrees": 42,
            "near": 0.05,
            "far": 500,
            "auto_frame": True,
            "frame_margin": 1.35,
            "shots": [{
                "id": "establishing",
                "preset": "establishing",
                "position": [3.2, 2.2, 7.2],
                "target": [0.0, 0.0, 0.0],
                "start": 0.0,
                "end": max(0.1, min(600.0, float(duration))),
                "transition_seconds": 0.8,
                "transition_easing": "ease_in_out",
            }],
        },
        "objects": [],
        "animations": [],
        "annotations": [],
        "effects": [],
    }


def scene_plan_safe_id(value: Any) -> str:
    text = "".join(
        ch if (ch.isalnum() or ch in "_.-/") else "_" for ch in str(value))
    text = text.strip("._-/")
    if not text:
        text = "converted.scene"
    return text[:128]


def _canonical(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":"), default=str)


def _cache_key(adapter: Adapter, payload: Any, options: dict) -> str:
    digest = hashlib.sha256()
    digest.update(CONVERTER_VERSION.encode("utf-8"))
    digest.update(b"\x00")
    digest.update(adapter.descriptor.format.encode("utf-8"))
    digest.update(b"\x00")
    digest.update(adapter.descriptor.version.encode("utf-8"))
    digest.update(b"\x00")
    digest.update(_canonical(payload).encode("utf-8"))
    digest.update(b"\x00")
    digest.update(_canonical(options).encode("utf-8"))
    return digest.hexdigest()


def default_registry() -> AdapterRegistry:
    """Build the registry without import cycles at module load."""
    from .adapters.seg import SegAdapter
    from .adapters.mesh import MeshAdapter
    from .adapters.scene_graph import SceneGraphAdapter
    from .adapters.gltf import GlbAdapter
    from .adapters.parametric import ParametricAdapter
    from .adapters.scientific import ScientificAdapter
    from .adapters.controlled_build import ControlledBuildAdapter

    registry = AdapterRegistry()
    for adapter in (SegAdapter(), MeshAdapter(), SceneGraphAdapter(),
                    GlbAdapter(), ParametricAdapter(), ScientificAdapter(),
                    ControlledBuildAdapter()):
        registry.register(adapter)
    return registry


class SceneConverter:
    def __init__(self, registry: Optional[AdapterRegistry] = None) -> None:
        self.registry = registry or default_registry()
        self._cache: "OrderedDict[str, ConversionResult]" = OrderedDict()
        self._cache_lock = threading.Lock()

    def capabilities(self) -> dict:
        return {
            "converter_version": CONVERTER_VERSION,
            "schema": SCHEMA_NAME,
            "schema_version": SCHEMA_VERSION,
            "adapters": self.registry.describe(),
            "limits": {
                "objects": MAX_OBJECTS,
                "inline_vertices": MAX_INLINE_VERTICES,
                "inline_triangles": MAX_INLINE_TRIANGLES,
                "inline_edges": MAX_INLINE_EDGES,
                "cache_entries": CACHE_LIMIT,
            },
        }

    def convert(self, fmt: str, payload: Any,
                version: Optional[str] = None,
                options: Optional[dict] = None,
                request_id: str = "",
                cancel_event: Optional[threading.Event] = None
                ) -> ConversionResult:
        options = copy.deepcopy(options or {})
        ctx = ConversionContext(request_id=request_id,
                                scope=scene_plan.current_scope(),
                                options=options, cancel_event=cancel_event)
        started = time.perf_counter()
        adapter: Optional[Adapter] = None
        try:
            with ctx.stage("registry"):
                adapter = self.registry.resolve(fmt, version)
            payload_bytes = len(_canonical(payload).encode("utf-8"))
            key = _cache_key(adapter, payload, options)
            with self._cache_lock:
                cached = self._cache.get(key)
                if cached is not None:
                    self._cache.move_to_end(key)
            if cached is not None and not options.get("no_cache"):
                result = copy.deepcopy(cached)
                result.cached = True
                result.metrics = copy.deepcopy(result.metrics)
                result.metrics["cache"] = {"hit": True}
                result.metrics["total_ms"] = round(
                    (time.perf_counter() - started) * 1000.0, 3)
                result.metrics["input_bytes"] = payload_bytes
                return result

            ctx.check_cancelled()
            with ctx.stage("adapter"):
                intermediate = adapter.convert(payload, ctx)
            if not isinstance(intermediate, IntermediateScene):
                raise ConversionError(
                    "adapter did not return an IntermediateScene")

            with ctx.stage("normalize"):
                self._normalize(intermediate, ctx)
            with ctx.stage("compile"):
                document = self._compile(intermediate, ctx, options)
            with ctx.stage("validate"):
                validation = scene_plan.validate_document(
                    document,
                    budget=int(options.get("transport_budget")
                               or scene_plan.TRANSPORT_BUDGET))
            diagnostics = list(ctx.diagnostics)
            for item in validation:
                item = dict(item)
                item.setdefault("severity", "error")
                item.setdefault("source", "khse")
                diagnostics.append(item)
            metrics = self._metrics(document, payload_bytes, ctx, started)
            result = ConversionResult(
                ok=not diagnostics,
                document=document if not diagnostics else document,
                diagnostics=diagnostics,
                warnings=ctx.warnings + list(intermediate.warnings),
                metrics=metrics,
                adapter=adapter.descriptor.format,
                version=adapter.descriptor.version,
                intermediate=intermediate,
            )
            if not diagnostics and not options.get("no_cache"):
                with self._cache_lock:
                    self._cache[key] = copy.deepcopy(result)
                    self._cache.move_to_end(key)
                    while len(self._cache) > CACHE_LIMIT:
                        self._cache.popitem(last=False)
            return result
        except ConversionCancelled as error:
            diagnostics = [Diagnostic(
                "cancelled", "/", str(error), source="converter").to_dict()]
            return ConversionResult(
                ok=False, document=None, diagnostics=diagnostics,
                metrics={"total_ms": round(
                    (time.perf_counter() - started) * 1000.0, 3)},
                adapter=adapter.descriptor.format if adapter else fmt,
                version=adapter.descriptor.version if adapter else "")
        except ConversionError as error:
            diagnostics = list(error.diagnostics)
            if not diagnostics:
                diagnostics.append(error.to_diagnostic())
            diagnostics.extend(ctx.diagnostics)
            return ConversionResult(
                ok=False, document=None,
                diagnostics=diagnostics, warnings=ctx.warnings,
                metrics=self._metrics(None, 0, ctx, started),
                adapter=adapter.descriptor.format if adapter else fmt,
                version=adapter.descriptor.version if adapter else "")
        except Exception as error:  # noqa: BLE001 - convert to a field error
            diagnostics = list(ctx.diagnostics)
            diagnostics.append(Diagnostic(
                "converter_exception", "/",
                "{}: {}".format(type(error).__name__, error),
                source="converter").to_dict())
            return ConversionResult(
                ok=False, document=None,
                diagnostics=diagnostics, warnings=ctx.warnings,
                metrics=self._metrics(None, 0, ctx, started),
                adapter=adapter.descriptor.format if adapter else fmt,
                version=adapter.descriptor.version if adapter else "")

    def patch(self, document: dict, ops: Any,
              options: Optional[dict] = None) -> ConversionResult:
        """Apply a whitelisted patch and revalidate without an adapter."""
        options = copy.deepcopy(options or {})
        ctx = ConversionContext(options=options,
                                scope=scene_plan.current_scope())
        started = time.perf_counter()
        try:
            if not isinstance(document, dict):
                raise ConversionError("base document must be an object")
            with ctx.stage("patch"):
                patched = scene_plan.apply_ops(document, ops)
            with ctx.stage("validate"):
                diagnostics = scene_plan.validate_document(
                    patched,
                    budget=int(options.get("transport_budget")
                               or scene_plan.TRANSPORT_BUDGET))
            metrics = self._metrics(patched, 0, ctx, started)
            metrics["patch_ops"] = len(ops) if isinstance(ops, list) else 0
            return ConversionResult(
                ok=not diagnostics, document=patched,
                diagnostics=diagnostics, warnings=ctx.warnings,
                metrics=metrics, adapter="patch",
                version=CONVERTER_VERSION)
        except (ConversionError, scene_plan.ScenePlanError) as error:
            diagnostics = [Diagnostic(
                "patch_error", "/ops", str(error), source="converter").to_dict()]
            return ConversionResult(
                ok=False, document=None, diagnostics=diagnostics,
                metrics=self._metrics(None, 0, ctx, started),
                adapter="patch", version=CONVERTER_VERSION)

    def _normalize(self, scene: IntermediateScene,
                   ctx: ConversionContext) -> None:
        if not isinstance(scene.objects, list):
            raise ConversionError("adapter objects must be an array")
        if len(scene.objects) > MAX_OBJECTS:
            raise ConversionError(
                "scene object budget exceeded",
                [Diagnostic("budget", "/objects",
                            "more than {} objects".format(MAX_OBJECTS),
                            source="converter").to_dict()])
        seen = set()
        for index, obj in enumerate(scene.objects):
            path = "/objects/{}".format(index)
            if not isinstance(obj, dict):
                raise ConversionError(
                    "object {} is not an object".format(index),
                    [Diagnostic("type", path, "object must be an object",
                                source="converter").to_dict()])
            identifier = str(obj.get("id") or "obj.{}".format(index))
            identifier = scene_plan_safe_id(identifier)
            if identifier in seen:
                raise ConversionError(
                    "duplicate object id: {}".format(identifier),
                    [Diagnostic("duplicate_id", path + "/id",
                                "object ids must be unique",
                                source="converter").to_dict()])
            seen.add(identifier)
            obj["id"] = identifier
            if not isinstance(obj.get("type"), str):
                raise ConversionError(
                    "object {} has no type".format(identifier),
                    [Diagnostic("missing_type", path + "/type",
                                "object type is required",
                                source="converter").to_dict()])
            transform = obj.get("transform")
            if transform is not None:
                if not isinstance(transform, dict):
                    raise ConversionError(
                        "object {} transform is not an object".format(
                            identifier),
                        [Diagnostic("bad_transform", path + "/transform",
                                    "must be an object",
                                    source="converter").to_dict()])
                for key, value in list(transform.items()):
                    if key not in ("translation", "rotation_euler_deg",
                                   "scale"):
                        continue
                    if (not isinstance(value, list) or len(value) != 3
                            or not all(
                                isinstance(item, (int, float))
                                and not isinstance(item, bool)
                                and abs(float(item)) < 1.0e9
                                for item in value)):
                        raise ConversionError(
                            "bad {} on {}".format(key, identifier),
                            [Diagnostic("bad_transform",
                                        path + "/transform/" + key,
                                        "expected three finite numbers",
                                        source="converter").to_dict()])
            geometry = obj.get("geometry")
            if isinstance(geometry, dict) and "mesh" in geometry:
                mesh = geometry.get("mesh")
                if not isinstance(mesh, dict):
                    raise ConversionError(
                        "bad inline mesh on {}".format(identifier),
                        [Diagnostic("bad_mesh", path + "/geometry/mesh",
                                    "mesh must be an object",
                                    source="converter").to_dict()])
                positions = mesh.get("positions")
                if not isinstance(positions, list) or not positions:
                    raise ConversionError(
                        "inline mesh on {} has no positions".format(
                            identifier),
                        [Diagnostic("empty_mesh",
                                    path + "/geometry/mesh/positions",
                                    "positions are required",
                                    source="converter").to_dict()])
                if len(positions) % 3 != 0:
                    raise ConversionError(
                        "inline mesh positions on {} are not xyz triples".format(
                            identifier),
                        [Diagnostic("bad_mesh",
                                    path + "/geometry/mesh/positions",
                                    "positions need xyz triples",
                                    source="converter").to_dict()])
                vertex_count = len(positions) // 3
                if vertex_count > MAX_INLINE_VERTICES:
                    raise ConversionError(
                        "inline mesh vertex budget exceeded",
                        [Diagnostic("budget",
                                    path + "/geometry/mesh/positions",
                                    "more than {} vertices".format(
                                        MAX_INLINE_VERTICES),
                                    source="converter").to_dict()])
                indices = mesh.get("indices")
                if indices is not None:
                    if not isinstance(indices, list) or len(indices) % 3:
                        raise ConversionError(
                            "inline mesh indices invalid",
                            [Diagnostic("bad_mesh",
                                        path + "/geometry/mesh/indices",
                                        "indices need triangle triples",
                                        source="converter").to_dict()])
                    if len(indices) // 3 > MAX_INLINE_TRIANGLES:
                        raise ConversionError(
                            "inline mesh triangle budget exceeded",
                            [Diagnostic(
                                "budget", path + "/geometry/mesh/indices",
                                "more than {} triangles".format(
                                    MAX_INLINE_TRIANGLES),
                                source="converter").to_dict()])
                edges = mesh.get("edges")
                if edges is not None:
                    if not isinstance(edges, list) or len(edges) % 2:
                        raise ConversionError(
                            "inline mesh edges invalid",
                            [Diagnostic("bad_mesh",
                                        path + "/geometry/mesh/edges",
                                        "edges need index pairs",
                                        source="converter").to_dict()])
                    if len(edges) // 2 > MAX_INLINE_EDGES:
                        raise ConversionError(
                            "inline mesh edge budget exceeded",
                            [Diagnostic(
                                "budget", path + "/geometry/mesh/edges",
                                "more than {} edges".format(MAX_INLINE_EDGES),
                                source="converter").to_dict()])
            if obj.get("color") is not None:
                color = str(obj["color"]).upper()
                if not color.startswith("#"):
                    color = "#" + color
                obj["color"] = color
        for collection, name in ((scene.animations, "animations"),
                                 (scene.annotations, "annotations"),
                                 (scene.effects, "effects")):
            ids = set()
            for index, item in enumerate(collection):
                if not isinstance(item, dict):
                    raise ConversionError(
                        "{}[{}] is not an object".format(name, index),
                        [Diagnostic("type", "/{}/{}".format(name, index),
                                    "must be an object",
                                    source="converter").to_dict()])
                identifier = str(item.get("id") or "{}.{}".format(name, index))
                identifier = scene_plan_safe_id(identifier)
                if identifier in ids:
                    raise ConversionError(
                        "duplicate {} id: {}".format(name, identifier),
                        [Diagnostic("duplicate_id",
                                    "/{}/{}/id".format(name, index),
                                    "ids must be unique",
                                    source="converter").to_dict()])
                ids.add(identifier)
                item["id"] = identifier

    def _compile(self, scene: IntermediateScene, ctx: ConversionContext,
                 options: dict) -> dict:
        duration = options.get("duration", 8.0)
        if isinstance(scene.scene, dict):
            duration = scene.scene.get("duration", duration)
        try:
            duration = max(0.1, min(600.0, float(duration)))
        except (TypeError, ValueError):
            duration = 8.0
        document = default_scene_document(
            scene.provenance.get("format", "scene")
            if isinstance(scene.provenance, dict) else "scene",
            scene_id=str(options.get("scene_id")
                         or (scene.scene or {}).get("id") or ""),
            title=str(options.get("title")
                      or (scene.scene or {}).get("title") or ""),
            domain=str(options.get("domain")
                       or (scene.scene or {}).get("domain") or ""),
            duration=duration)
        scene_fields = scene.scene if isinstance(scene.scene, dict) else {}
        for key in ("id", "title", "domain", "duration", "loop"):
            if key in scene_fields:
                document["scene"][key] = copy.deepcopy(scene_fields[key])
        document["scene"]["id"] = scene_plan_safe_id(document["scene"]["id"])
        document["scene"]["duration"] = duration
        if isinstance(scene.environment, dict):
            document["environment"].update(copy.deepcopy(scene.environment))
        if isinstance(scene.visual_style, dict):
            document["visual_style"].update(copy.deepcopy(scene.visual_style))
        if isinstance(scene.lighting, dict) and scene.lighting:
            document["lighting"] = copy.deepcopy(scene.lighting)
        if isinstance(scene.camera, dict) and scene.camera:
            camera = copy.deepcopy(scene.camera)
            if isinstance(camera.get("shots"), list) and camera["shots"]:
                document["camera"] = camera
            else:
                document["camera"].update(camera)
        document["objects"] = copy.deepcopy(scene.objects)
        if scene.animations:
            document["animations"] = copy.deepcopy(scene.animations)
        if scene.annotations:
            document["annotations"] = copy.deepcopy(scene.annotations)
        if scene.effects:
            document["effects"] = copy.deepcopy(scene.effects)
        if scene.timeline:
            document["timeline"] = copy.deepcopy(scene.timeline)
        if not document["objects"]:
            ctx.error("empty_scene", "/objects",
                      "adapter produced no objects")
        return document

    def _metrics(self, document: Optional[dict], payload_bytes: int,
                 ctx: ConversionContext, started: float) -> dict:
        stats = {"objects": 0, "vertices": 0, "triangles": 0, "edges": 0,
                 "primitives": 0, "procedural": 0, "assets": 0}
        document_bytes = 0
        if isinstance(document, dict):
            document_bytes = scene_plan.document_bytes(document)
            for obj in document.get("objects") or []:
                stats["objects"] += 1
                geometry = obj.get("geometry") or {}
                if geometry.get("primitive"):
                    stats["primitives"] += 1
                if geometry.get("procedural"):
                    stats["procedural"] += 1
                if geometry.get("asset"):
                    stats["assets"] += 1
                mesh = geometry.get("mesh") or {}
                if isinstance(mesh, dict):
                    stats["vertices"] += len(mesh.get("positions") or []) // 3
                    stats["triangles"] += len(mesh.get("indices") or []) // 3
                    stats["edges"] += len(mesh.get("edges") or []) // 2
        metrics = ctx.to_metrics()
        metrics.update(stats)
        metrics.update({
            "converter_version": CONVERTER_VERSION,
            "input_bytes": payload_bytes,
            "document_bytes": document_bytes,
            "total_ms": round((time.perf_counter() - started) * 1000.0, 3),
            "diagnostic_count": len(ctx.diagnostics),
            "warning_count": len(ctx.warnings),
            "cache": {"hit": False},
        })
        return metrics


class ConversionTask:
    """Small bounded async wrapper around SceneConverter.convert.

    The MCP server is synchronous, but preview and batch tools can queue a
    conversion and cancel it without touching renderer state.
    """

    def __init__(self, converter: SceneConverter, fmt: str, payload: Any,
                 version: Optional[str] = None,
                 options: Optional[dict] = None) -> None:
        self.converter = converter
        self.fmt = fmt
        self.payload = payload
        self.version = version
        self.options = options or {}
        self.cancel_event = threading.Event()
        self._thread: Optional[threading.Thread] = None
        self._result: Optional[ConversionResult] = None
        self._error: Optional[BaseException] = None

    def start(self) -> "ConversionTask":
        if self._thread is not None:
            return self

        def run() -> None:
            try:
                self._result = self.converter.convert(
                    self.fmt, self.payload, self.version, self.options,
                    cancel_event=self.cancel_event)
            except BaseException as error:  # noqa: BLE001
                self._error = error

        self._thread = threading.Thread(target=run, name="klina-convert",
                                        daemon=True)
        self._thread.start()
        return self

    def cancel(self) -> None:
        self.cancel_event.set()

    def result(self, timeout: Optional[float] = None) -> ConversionResult:
        if self._thread is None:
            self.start()
        if self._thread is not None:
            self._thread.join(timeout)
        if self._thread is not None and self._thread.is_alive():
            raise TimeoutError("conversion still running")
        if self._error is not None:
            raise self._error
        if self._result is None:
            raise RuntimeError("conversion produced no result")
        return self._result
