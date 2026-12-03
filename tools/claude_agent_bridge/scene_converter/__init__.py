"""Klina unified scene converter.

Public entry points:

    from scene_converter import SceneConverter
    result = SceneConverter().convert("seg", payload)

Every adapter resolves to KHSE Scene Document 1.0 and passes the same
structural validator before a handle or render is produced.
"""

from .core import (
    CONVERTER_VERSION,
    ConversionTask,
    SceneConverter,
    default_registry,
    default_scene_document,
)
from .types import (
    Adapter,
    AdapterDescriptor,
    AdapterRegistry,
    ConversionCancelled,
    ConversionContext,
    ConversionError,
    ConversionResult,
    Diagnostic,
    IntermediateScene,
)

__all__ = [
    "CONVERTER_VERSION",
    "Adapter",
    "AdapterDescriptor",
    "AdapterRegistry",
    "ConversionCancelled",
    "ConversionContext",
    "ConversionError",
    "ConversionResult",
    "ConversionTask",
    "Diagnostic",
    "IntermediateScene",
    "SceneConverter",
    "default_registry",
    "default_scene_document",
]
