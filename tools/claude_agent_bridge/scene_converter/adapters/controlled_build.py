"""Controlled build adapter.

There is no isolated worker in this repository, so this adapter deliberately
does not run model-authored code. It accepts only structured artifacts
(scene_graph or mesh) and reports the boundary instead of pretending a build
sandbox exists.
"""

from __future__ import annotations

from typing import Any, Dict

from ..types import (
    Adapter,
    AdapterDescriptor,
    ConversionContext,
    ConversionError,
    IntermediateScene,
)
from .common import diagnostic
from .scene_graph import FORBIDDEN_KEYS, SceneGraphAdapter
from .mesh import MeshAdapter


def _reject_code(value: Any, path: str) -> None:
    if isinstance(value, dict):
        for key, item in value.items():
            child = path + "/" + str(key)
            if str(key).lower() in FORBIDDEN_KEYS:
                raise ConversionError(
                    "controlled build refuses executable content",
                    [diagnostic("code_execution_blocked", child,
                                "no isolated worker is available; structured "
                                "artifacts only")])
            _reject_code(item, child)
    elif isinstance(value, list):
        for index, item in enumerate(value):
            _reject_code(item, "{}/{}".format(path, index))


class ControlledBuildAdapter(Adapter):
    descriptor = AdapterDescriptor(
        format="controlled_build",
        version="1.0",
        description="Structured-only build path; never executes host code",
        status="partially_implemented",
        capabilities=["structured_scene_graph", "structured_mesh",
                      "blocked_code_diagnostics", "provenance"],
        limitations=["no isolated code worker exists in this build",
                     "model-generated code is rejected, not sandboxed"],
    )

    def convert(self, payload: Any,
                ctx: ConversionContext) -> IntermediateScene:
        if not isinstance(payload, dict):
            raise ConversionError(
                "controlled build input must be an object",
                [diagnostic("bad_input", "/", "expected an object")])
        _reject_code(payload, "/")
        if isinstance(payload.get("scene_graph"), dict):
            nested = dict(payload["scene_graph"])
            for key in ("units", "axis", "scene", "visual_style",
                        "environment"):
                if key in payload and key not in nested:
                    nested[key] = payload[key]
            return SceneGraphAdapter().convert(nested, ctx)
        if isinstance(payload.get("mesh"), dict):
            nested = dict(payload["mesh"])
            for key in ("units", "axis", "scene", "visual_style"):
                if key in payload and key not in nested:
                    nested[key] = payload[key]
            return MeshAdapter().convert(nested, ctx)
        if isinstance(payload.get("nodes"), list):
            return SceneGraphAdapter().convert(payload, ctx)
        raise ConversionError(
            "controlled build needs a structured scene_graph or mesh",
            [diagnostic("missing_artifact", "/",
                        "provide scene_graph, mesh or nodes; code is not run")])
