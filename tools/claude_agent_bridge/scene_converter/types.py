"""Typed contracts for Klina's scene converter.

The converter is deliberately separate from the KHSE schema: an adapter turns
an external authoring format into an *intermediate* KHSE-shaped scene, and the
compiler normalizes that intermediate into the one renderer protocol. No
adapter can emit arbitrary renderer commands, GPU state or executable code.

Keep this module stdlib-only. The bridge and the desktop preview tools import
it without a third-party dependency.
"""

from __future__ import annotations

import contextlib
import copy
import threading
import time
from dataclasses import dataclass, field
from typing import Any, Callable, Dict, Iterable, List, Optional


DIAGNOSTIC_LEVELS = ("error", "warning", "info")
ADAPTER_STATUS = ("implemented", "partially_implemented", "not_implemented",
                  "blocked")


class ConversionError(Exception):
    """A conversion cannot produce a document.

    The exception carries structured diagnostics so the MCP tool can return a
    field path instead of a traceback. Adapters should prefer this over bare
    ValueError for anything a model can repair.
    """

    def __init__(self, message: str, diagnostics: Optional[Iterable[dict]] = None):
        super().__init__(message)
        self.message = str(message)
        self.diagnostics = list(diagnostics or [])

    def to_diagnostic(self) -> dict:
        return {
            "code": "conversion_error",
            "path": "/",
            "message": self.message,
            "severity": "error",
            "source": "converter",
        }


class ConversionCancelled(ConversionError):
    """The request was cancelled before it produced a document."""


@dataclass
class Diagnostic:
    code: str
    path: str
    message: str
    severity: str = "error"
    source: str = "converter"

    def to_dict(self) -> dict:
        return {
            "code": self.code,
            "path": self.path,
            "message": self.message,
            "severity": self.severity,
            "source": self.source,
        }


@dataclass
class AdapterDescriptor:
    """Capability metadata exposed through scene_capabilities and metrics."""

    format: str
    version: str
    description: str
    status: str = "implemented"
    capabilities: List[str] = field(default_factory=list)
    limitations: List[str] = field(default_factory=list)

    def to_dict(self) -> dict:
        return {
            "format": self.format,
            "version": self.version,
            "description": self.description,
            "status": self.status,
            "capabilities": list(self.capabilities),
            "limitations": list(self.limitations),
        }


@dataclass
class IntermediateScene:
    """A KHSE-shaped scene before the converter fills defaults.

    Adapters only fill the keys they understand. The compiler owns defaults,
    object-id normalization and the final validation, so every adapter gets
    the same budget, security and diagnostic behaviour.
    """

    scene: Dict[str, Any] = field(default_factory=dict)
    environment: Dict[str, Any] = field(default_factory=dict)
    visual_style: Dict[str, Any] = field(default_factory=dict)
    lighting: Dict[str, Any] = field(default_factory=dict)
    camera: Dict[str, Any] = field(default_factory=dict)
    objects: List[dict] = field(default_factory=list)
    animations: List[dict] = field(default_factory=list)
    annotations: List[dict] = field(default_factory=list)
    effects: List[dict] = field(default_factory=list)
    timeline: List[dict] = field(default_factory=list)
    provenance: Dict[str, Any] = field(default_factory=dict)
    warnings: List[dict] = field(default_factory=list)

    def add_warning(self, code: str, path: str, message: str,
                    source: str = "adapter") -> None:
        self.warnings.append(Diagnostic(
            code=code, path=path, message=message, severity="warning",
            source=source).to_dict())

    def extend(self, other: "IntermediateScene") -> None:
        """Merge another partial scene, preserving deterministic order."""
        for key in ("scene", "environment", "visual_style", "lighting",
                    "camera", "provenance"):
            source = getattr(other, key)
            if source:
                target = getattr(self, key)
                target.update(copy.deepcopy(source))
        for key in ("objects", "animations", "annotations", "effects",
                    "timeline", "warnings"):
            getattr(self, key).extend(copy.deepcopy(getattr(other, key)))

    def to_dict(self) -> dict:
        return {
            "scene": self.scene,
            "environment": self.environment,
            "visual_style": self.visual_style,
            "lighting": self.lighting,
            "camera": self.camera,
            "objects": self.objects,
            "animations": self.animations,
            "annotations": self.annotations,
            "effects": self.effects,
            "timeline": self.timeline,
            "provenance": self.provenance,
            "warnings": self.warnings,
        }


@dataclass
class ConversionContext:
    """Per-request state shared by adapter and compiler."""

    request_id: str = ""
    scope: str = ""
    options: Dict[str, Any] = field(default_factory=dict)
    cancel_event: Optional[threading.Event] = None
    metrics: Dict[str, Any] = field(default_factory=dict)
    diagnostics: List[dict] = field(default_factory=list)
    warnings: List[dict] = field(default_factory=list)
    stage_timings: Dict[str, float] = field(default_factory=dict)

    def check_cancelled(self) -> None:
        if self.cancel_event is not None and self.cancel_event.is_set():
            raise ConversionCancelled("conversion cancelled")

    def warning(self, code: str, path: str, message: str,
                source: str = "adapter") -> None:
        self.warnings.append(Diagnostic(
            code=code, path=path, message=message, severity="warning",
            source=source).to_dict())

    def error(self, code: str, path: str, message: str,
              source: str = "adapter") -> None:
        self.diagnostics.append(Diagnostic(
            code=code, path=path, message=message, severity="error",
            source=source).to_dict())

    @contextlib.contextmanager
    def stage(self, name: str):
        started = time.perf_counter()
        try:
            yield
        finally:
            elapsed = (time.perf_counter() - started) * 1000.0
            self.stage_timings[name] = round(
                self.stage_timings.get(name, 0.0) + elapsed, 3)

    def bump(self, name: str, amount: float = 1.0) -> None:
        self.metrics[name] = self.metrics.get(name, 0) + amount

    def to_metrics(self) -> dict:
        return {
            "stage_ms": dict(sorted(self.stage_timings.items())),
            "context": copy.deepcopy(self.metrics),
        }


@dataclass
class ConversionResult:
    ok: bool
    document: Optional[dict]
    diagnostics: List[dict] = field(default_factory=list)
    warnings: List[dict] = field(default_factory=list)
    metrics: Dict[str, Any] = field(default_factory=dict)
    adapter: str = ""
    version: str = ""
    cached: bool = False
    intermediate: Optional[IntermediateScene] = None

    def to_summary(self) -> dict:
        return {
            "ok": self.ok,
            "adapter": self.adapter,
            "version": self.version,
            "cached": self.cached,
            "diagnostics": self.diagnostics,
            "warnings": self.warnings,
            "metrics": self.metrics,
        }


AdapterFunction = Callable[[Any, ConversionContext], IntermediateScene]


class Adapter:
    """Base adapter contract; every format implements convert()."""

    descriptor: AdapterDescriptor

    def convert(self, payload: Any, ctx: ConversionContext) -> IntermediateScene:
        raise NotImplementedError

    def to_dict(self) -> dict:
        return self.descriptor.to_dict()


class AdapterRegistry:
    """Deterministic format/version resolution with no network lookup."""

    def __init__(self) -> None:
        self._adapters: Dict[str, Dict[str, Adapter]] = {}

    def register(self, adapter: Adapter) -> None:
        descriptor = adapter.descriptor
        key = descriptor.format.strip().lower()
        version = descriptor.version.strip() or "1.0"
        if not key:
            raise ValueError("adapter format must be non-empty")
        self._adapters.setdefault(key, {})[version] = adapter

    def resolve(self, fmt: str,
                version: Optional[str] = None) -> Adapter:
        key = str(fmt or "").strip().lower()
        versions = self._adapters.get(key)
        if not versions:
            raise ConversionError(
                "unsupported scene format: {}".format(fmt or "<empty>"),
                [Diagnostic(
                    "unsupported_format", "/format",
                    "supported formats: " + ", ".join(self.formats()),
                    source="registry").to_dict()])
        wanted = str(version or "").strip()
        if wanted in ("", "latest", "*"):
            wanted = sorted(versions)[-1]
        adapter = versions.get(wanted)
        if adapter is None:
            raise ConversionError(
                "unsupported {} version: {}".format(key, wanted),
                [Diagnostic(
                    "unsupported_version", "/version",
                    "{} versions: {}".format(key, ", ".join(sorted(versions))),
                    source="registry").to_dict()])
        return adapter

    def formats(self) -> List[str]:
        return sorted(self._adapters)

    def describe(self) -> List[dict]:
        out = []
        for key in sorted(self._adapters):
            for version in sorted(self._adapters[key]):
                out.append(self._adapters[key][version].to_dict())
        return out


def ensure_list(value: Any, path: str,
                diagnostics: Optional[List[dict]] = None) -> List[Any]:
    if isinstance(value, list):
        return value
    if diagnostics is not None:
        diagnostics.append(Diagnostic(
            "type", path, "expected an array", source="adapter").to_dict())
    return []
