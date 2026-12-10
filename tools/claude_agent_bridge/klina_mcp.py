#!/usr/bin/env python3
"""Klina device MCP server for the full-permission agent executor.

The bridge starts this process as a stdio MCP server. It exposes only the
audited Klina device tools; every call goes to the daemon's device-only Unix
socket and through ToolExecutor + Policy + WriteGate. It never talks to Home
Assistant directly and never reads a credential beyond the daemon access
token passed by the bridge.

Transport: newline-delimited JSON-RPC 2.0 on stdin/stdout.
Env:
  KLINA_DEVICE_SOCKET      daemon device-only socket path
  KLINA_DAEMON_TOKEN       daemon access token (local-only)
  KLINA_MCP_CALL_TIMEOUT   seconds per daemon request (default 10)
  KLINA_MCP_AUDIT_FILE     private JSONL tool-audit side channel
"""

import atexit
import base64
import hashlib
import hmac
import json
import math
import os
import re
import shutil
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid

import scene_plan
import scene_quality
import visual_handles
import visual_library

PROTOCOL_VERSION = "2024-11-05"
# Matches protocol::kMaxIpcPayload. A Visual Project file response may carry
# the base64 of a 4 MiB artifact file plus JSON framing.
MAX_FRAME = 8 * 1024 * 1024 + 4096
CLIENT_NAME = "klina-mcp"
DEVICE_SOCKET = os.environ.get("KLINA_DEVICE_SOCKET", "")
DAEMON_TOKEN = os.environ.get("KLINA_DAEMON_TOKEN", "")
CALL_TIMEOUT = float(os.environ.get("KLINA_MCP_CALL_TIMEOUT", "10"))
AUDIT_FILE = os.environ.get("KLINA_MCP_AUDIT_FILE", "")

# Display publishing. The agent's own web content (HTML/Three.js/Canvas/SVG)
# is written as a bounded, hash-listed artifact; the desktop's Display Host
# verifies every file and renders it in an isolated backend. It never enters
# the native scene path. Same root resolution as the C++ ArtifactStore.
MAX_DISPLAY_FILES = 48
MAX_DISPLAY_FILE_BYTES = 4 * 1024 * 1024
MAX_DISPLAY_TOTAL_BYTES = 8 * 1024 * 1024
MAX_DISPLAY_MANIFEST_BYTES = 32 * 1024
DISPLAY_PUBLISH_LIMIT = 2
DISPLAY_FILE_EXTENSIONS = {
    ".html", ".htm", ".js", ".mjs", ".css", ".json", ".svg", ".png",
    ".jpg", ".jpeg", ".webp", ".gif", ".glb", ".gltf", ".bin", ".woff",
    ".woff2", ".ttf", ".wasm", ".txt", ".csv",
}
_REMOTE_REFERENCE = re.compile(
    r"""(?:src|href)\s*=\s*["']\s*https?:|url\s*\(\s*["']?\s*https?:""",
    re.IGNORECASE,
)
# A 3D claim is checked against generic rendering capability, not a library's
# class names. A WebGL/WebGPU context or a vendored 3D runtime is evidence that
# the artifact can render depth; canvas alone is 2D. This is a static check:
# it cannot prove the camera framing, depth or first frame are correct.
_WEBGL_EVIDENCE = re.compile(
    r"""getContext\s*\(\s*["'](?:webgl2?|experimental-webgl|webgpu)["']""",
    re.IGNORECASE,
)
_VENDOR_3D_EVIDENCE = re.compile(
    r"klina-display://vendor/three/", re.IGNORECASE)
_CANVAS_EVIDENCE = re.compile(
    r"""<canvas\b|createElement\s*\(\s*["']canvas["']""", re.IGNORECASE)
# The whole Three.js examples/jsm tree is vendored, including the Draco and
# Basis decoders. A page that references a vendor path Klina does not ship will
# fail to load that module, so the publish-time check is a capability alarm:
# it records the gap for Klina to close and reports it, without telling the
# model which addons it is allowed to imagine.
_VENDOR_REFERENCE = re.compile(
    r"(?:three/addons/|klina-display://vendor/three/examples/jsm/)"
    r"([A-Za-z0-9_./-]+)")
_VENDOR_ROOT = os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__)))),
    "assistant", "assets", "display", "three", "examples", "jsm")
_DISPLAY_PUBLISHES = [0]
# A failed 3D structure check does not spend a publish slot, but it does spend
# the turn's one correction. This keeps a broken renderer from looping while
# still letting the agent fix a real mistake.
_DISPLAY_VISUAL_FAILURES = [0]

# Last-seen device metadata from list_devices, keyed by device_id. Control calls
# only carry a device_id; the presentation scene needs name/area/kind. This is a
# tool-result-derived cache, never a model declaration.
_DEVICE_META = {}

# One MCP server process serves one agent turn, so this counter is the turn's
# validation budget. Each validate_scene call is a full model round trip; the
# contract allows two (draft + confirm), and a third only adds latency.
_VALIDATE_CALLS = 0
_VALIDATE_BUDGET = 2
# Conversion is deterministic local work, but an optional screenshot still
# costs a render. Keep a small per-turn allowance and reuse the converter cache.
_CONVERT_CALLS = 0
_CONVERT_BUDGET = 3
_CONVERTER = None
# scene_patch is a creation aid, not a delivery step: the bridge merges and
# validates the plan locally, so a patch preview is optional. Two calls are
# enough to check a draft and one revision without turning the turn into a
# render loop.
_PATCH_CALLS = 0
_PATCH_BUDGET = 2
# Keyframes per validate call: an animation is judged from its poses, and
# three samples (start / action / end) catch a bad pose without turning one
# call into a video render.
_KEYFRAME_LIMIT = 3


class IpcError(Exception):
    pass


def _recv_exact(sock, size):
    chunks = []
    remaining = size
    while remaining > 0:
        chunk = sock.recv(remaining)
        if not chunk:
            raise IpcError("daemon closed the device socket")
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)


class DeviceClient:
    """One authenticated connection to the daemon's device-only socket."""

    def __init__(self, path, token):
        self.path = path
        self.token = token
        self.sock = None

    def close(self):
        if self.sock is not None:
            try:
                self.sock.close()
            finally:
                self.sock = None

    def connect(self):
        if not self.path:
            raise IpcError("KLINA_DEVICE_SOCKET is not configured")
        if not self.token:
            raise IpcError("KLINA_DAEMON_TOKEN is not configured")
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(CALL_TIMEOUT)
        try:
            sock.connect(self.path)
        except OSError as error:
            sock.close()
            raise IpcError("cannot connect to the device socket: " + str(error))
        self.sock = sock
        welcome = self.request(
            "hello", {"client": CLIENT_NAME, "token": self.token}
        )
        if welcome.get("_kind") != "welcome":
            self.close()
            raise IpcError("daemon did not welcome the MCP client")

    def _send(self, kind, payload):
        envelope = {
            "version": 1,
            "request_id": str(uuid.uuid4()),
            "kind": kind,
            "payload": payload,
        }
        body = json.dumps(envelope, ensure_ascii=False).encode("utf-8")
        if len(body) > MAX_FRAME:
            raise IpcError("request is too large")
        self.sock.sendall(struct.pack(">I", len(body)) + body)
        return envelope["request_id"]

    def _receive(self):
        header = _recv_exact(self.sock, 4)
        (length,) = struct.unpack(">I", header)
        if length == 0 or length > MAX_FRAME:
            raise IpcError("daemon frame size is invalid")
        body = _recv_exact(self.sock, length)
        try:
            envelope = json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            raise IpcError("daemon returned malformed JSON")
        if not isinstance(envelope, dict):
            raise IpcError("daemon returned a non-object envelope")
        payload = envelope.get("payload")
        if not isinstance(payload, dict):
            payload = {}
        payload["_kind"] = envelope.get("kind", "")
        return envelope, payload

    def request(self, kind, payload):
        if self.sock is None:
            self.connect()
        request_id = self._send(kind, payload)
        while True:
            envelope, response = self._receive()
            if envelope.get("request_id") != request_id:
                # The daemon answers one request at a time on this connection;
                # a stray response means the stream is out of sync.
                raise IpcError("daemon response id does not match")
            if response.get("_kind") == "error":
                message = response.get("message") or "daemon request failed"
                raise IpcError(str(message))
            return response


_CLIENT = None


def _client():
    global _CLIENT
    if _CLIENT is None:
        _CLIENT = DeviceClient(DEVICE_SOCKET, DAEMON_TOKEN)
    return _CLIENT


def _call(kind, payload):
    global _CLIENT
    client = _client()
    try:
        return client.request(kind, payload)
    except (IpcError, OSError):
        # A dead connection is not retried here: a write must not be replayed
        # silently. The next tool call reconnects and re-authenticates.
        _CLIENT = None
        client.close()
        raise


def _infer_kind(meta):
    caps = meta.get("capabilities")
    if not isinstance(caps, list):
        caps = []
    if "target_temperature" in caps:
        return "ac"
    if "brightness" in caps:
        return "light"
    name = str(meta.get("name", ""))
    if "窗帘" in name or "curtain" in name.lower():
        return "curtain"
    if "加湿器" in name:
        return "humidifier"
    if "电视" in name or "tv" in name.lower():
        return "tv"
    if "音箱" in name or "speaker" in name.lower():
        return "speaker"
    return "other"


def _record_audit(record):
    """Append one tool-audit line. Never fails the tool path."""
    if not AUDIT_FILE:
        return
    try:
        line = json.dumps(record, ensure_ascii=False, separators=(",", ":"))
        with open(AUDIT_FILE, "a", encoding="utf-8") as handle:
            handle.write(line + "\n")
    except OSError as error:
        sys.stderr.write("klina-mcp: audit write failed: {}\n".format(error))


def _device_meta(device_id):
    meta = _DEVICE_META.get(device_id)
    if isinstance(meta, dict):
        return meta
    return {"device_id": device_id, "name": device_id}


def _record_control(device_id, tool, result, state, value=None, unit=None):
    if device_id not in _DEVICE_META:
        # The model is told to call list_devices first, but it does not always
        # do so. Without the cached metadata the audit fell back to the raw id
        # ("sim.living_room_light", area empty), and the scene showed that id
        # instead of the device's Chinese name. One read-only refresh after a
        # confirmed control fixes the name and area; failure keeps the id.
        try:
            _devices(False)
        except (IpcError, OSError):
            pass
    meta = _device_meta(device_id)
    record = {
        "event": "device",
        "device_id": device_id,
        "name": str(meta.get("name") or device_id),
        "kind": _infer_kind(meta),
        "area": str(meta.get("area") or ""),
        "status": str(result.get("status", "unknown")),
        "state": bool(state),
        "tool": tool,
        "accepted": bool(result.get("accepted", False)),
        "verified": bool(result.get("verified", False)),
    }
    if value is not None:
        record["value"] = value
    if unit is not None:
        record["unit"] = unit
    _record_audit(record)


def _record_control_failure(device_id, tool, message):
    meta = _device_meta(device_id)
    _record_audit(
        {
            "event": "device",
            "device_id": device_id,
            "name": str(meta.get("name") or device_id),
            "kind": _infer_kind(meta),
            "area": str(meta.get("area") or ""),
            "status": "failed",
            "state": False,
            "tool": tool,
            "accepted": False,
            "verified": False,
            "message": str(message)[:160],
        }
    )


def _devices(refresh):
    payload = _call("list_devices", {"refresh": bool(refresh)})
    devices = payload.get("devices")
    if not isinstance(devices, list):
        raise IpcError("daemon returned a malformed device list")
    for device in devices:
        if not isinstance(device, dict):
            continue
        device_id = device.get("device_id")
        if isinstance(device_id, str) and device_id:
            _DEVICE_META[device_id] = dict(device)
    return devices


def _entities(refresh):
    payload = _call("list_entities", {"refresh": bool(refresh)})
    entities = payload.get("entities")
    if not isinstance(entities, list):
        raise IpcError("daemon returned a malformed entity list")
    return entities


def _format_devices(devices):
    if not devices:
        return "没有发现可控设备。"
    lines = []
    for device in devices:
        if not isinstance(device, dict):
            continue
        capabilities = device.get("capabilities") or []
        if not isinstance(capabilities, list):
            capabilities = []
        extras = []
        if "brightness" in capabilities:
            extras.append("亮度: {}".format(device.get("brightness", 0)))
        if "target_temperature" in capabilities:
            extras.append(
                "设定温度: {}°C".format(device.get("target_temperature", 0))
            )
        lines.append(
            "{} | {} | 区域: {} | 在线: {} | 可用: {} | 状态: {} | 能力: {}{}".format(
                device.get("device_id", "?"),
                device.get("name", ""),
                device.get("area", ""),
                device.get("online", False),
                device.get("available", False),
                "开" if device.get("power") else "关",
                ",".join(capabilities) if capabilities else "-",
                (" | " + " | ".join(extras)) if extras else "",
            )
        )
    return "\n".join(lines) if lines else "没有发现可控设备。"


def _format_entities(entities):
    if not entities:
        return "没有 Home Assistant 实体（守护进程可能未连接 Home Assistant）。"
    lines = []
    for entity in entities:
        if not isinstance(entity, dict):
            continue
        lines.append(
            "{} | {} | 域: {} | 区域: {} | 状态: {}".format(
                entity.get("entity_id", "?"),
                entity.get("name", ""),
                entity.get("domain", ""),
                entity.get("area", ""),
                entity.get("state", ""),
            )
        )
    return "\n".join(lines)


def tool_list_devices(arguments):
    refresh = arguments.get("refresh", False)
    if not isinstance(refresh, bool):
        raise IpcError("refresh must be a boolean")
    return _format_devices(_devices(refresh))


def tool_list_entities(arguments):
    refresh = arguments.get("refresh", False)
    if not isinstance(refresh, bool):
        raise IpcError("refresh must be a boolean")
    return _format_entities(_entities(refresh))


def tool_set_power(arguments):
    device_id = arguments.get("device_id")
    on = arguments.get("on")
    if not isinstance(device_id, str) or not device_id:
        raise IpcError("device_id must be a non-empty string")
    if not isinstance(on, bool):
        raise IpcError("on must be a boolean")
    try:
        result = _call("set_device_power", {"device_id": device_id, "on": on})
    except (IpcError, OSError) as error:
        _record_control_failure(device_id, "set_power", error)
        raise
    _record_control(device_id, "set_power", result, state=on)
    return _format_control(result)


def tool_set_brightness(arguments):
    device_id = arguments.get("device_id")
    brightness = arguments.get("brightness")
    if not isinstance(device_id, str) or not device_id:
        raise IpcError("device_id must be a non-empty string")
    if isinstance(brightness, bool) or not isinstance(brightness, int):
        raise IpcError("brightness must be an integer 0..100")
    if brightness < 0 or brightness > 100:
        raise IpcError("brightness must be an integer 0..100")
    try:
        result = _call(
            "set_device_brightness",
            {"device_id": device_id, "brightness": brightness},
        )
    except (IpcError, OSError) as error:
        _record_control_failure(device_id, "set_brightness", error)
        raise
    _record_control(
        device_id,
        "set_brightness",
        result,
        state=brightness > 0,
        value=brightness,
        unit="%",
    )
    return _format_control(result)


def tool_set_temperature(arguments):
    device_id = arguments.get("device_id")
    temperature = arguments.get("temperature")
    if not isinstance(device_id, str) or not device_id:
        raise IpcError("device_id must be a non-empty string")
    if isinstance(temperature, bool) or not isinstance(temperature, int):
        raise IpcError("temperature must be an integer 16..30")
    if temperature < 16 or temperature > 30:
        raise IpcError("temperature must be an integer 16..30")
    try:
        result = _call(
            "set_device_temperature",
            {"device_id": device_id, "temperature": temperature},
        )
    except (IpcError, OSError) as error:
        _record_control_failure(device_id, "set_temperature", error)
        raise
    meta = _device_meta(device_id)
    _record_control(
        device_id,
        "set_temperature",
        result,
        state=bool(meta.get("power", True)),
        value=temperature,
        unit="°C",
    )
    return _format_control(result)


def _format_control(result):
    status = str(result.get("status", "unknown"))
    message = str(result.get("message", ""))
    accepted = bool(result.get("accepted", False))
    verified = bool(result.get("verified", False))
    return "status={} accepted={} verified={} {}".format(
        status, accepted, verified, message
    ).strip()


def _repo_root():
    return os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))))


def _scene_preview_binary():
    root = _repo_root()
    for relative in ("build-super/assistant/scene_preview",
                     "build/assistant/scene_preview"):
        path = os.path.join(root, relative)
        if os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    return ""


# The frame the brain is allowed to see. Long edge <= 1280 keeps CJK labels
# legible after JPEG at q72, and real KHSE frames land around 30-120 KB,
# well under the 256 KB block budget.
_FRAME_MAX_EDGE = 1280
_FRAME_QUALITY = 72
_FRAME_FALLBACK_QUALITY = 52
_FRAME_BYTES_TARGET = 256 * 1024
_FRAME_TIMEOUT = 30

# The daemon drops a presentation larger than this before it reaches the
# desktop (client::kMaxClientEventPayloadBytes). A document can pass the
# scene validator and still never render, so the tool reports both sizes.
_TRANSPORT_BYTES = 64 * 1024

_SCENE_LINE = re.compile(
    r"khse: scene=(\S+) duration=([0-9.]+)s parts=(\d+) vertices=(\d+) "
    r"triangles=(\d+) edges=(\d+)")
_ANNOTATION_LINE = re.compile(
    r"khse: annotations visible=(\d+) on_screen=(\d+) clipped=(\d+) "
    r"overlapping=(\d+) subject_overlap=(\d+) missing_glyphs=(\d+)")
_METRICS_LINE = re.compile(
    r"khse: metrics coverage=([0-9.]+) offscreen=(\d) min_part_px=([0-9.]+) "
    r"visible_parts=(\d+) line_density=([0-9.]+) near_far=(\w+) crop=(\w+)")
_DIAGNOSTIC_LINE = re.compile(r"^\s+([a-z_]+) (\S*): (.*)$")
# Advisory audits (unreadable colour, still scene, dangling label). Printed by
# scene_preview on stdout; never a rejection, always a mechanical fix.
_AUDIT_LINE = re.compile(r"^khse: audit ([a-z_]+) (\S*): (.*)$")


class ToolReply:
    """MCP tool result with optional image blocks.

    Handlers normally return a string (one text block). validate_scene may also
    return the rendered frame; MCP carries that as an image content block so
    the model sees the actual pixels without a base64 blob in the text.
    """

    def __init__(self, text, images=()):
        self.content = [{"type": "text", "text": text}]
        for data, mime_type in images:
            self.content.append(
                {"type": "image", "data": data, "mimeType": mime_type})


def _render_scene_frame(document, time_value):
    """Render a KHSE document and keep what the frame proves.

    The render goes through scene_preview, i.e. the same Validate -> Compile ->
    Prepare -> Submit path the desktop runs, and the JPEG is the final
    post-processed framebuffer. The annotation counters are printed by that
    same run, so "ok" here means the document compiled AND the labels were laid
    out without overlap, clipping or missing glyphs at the requested second —
    a claim no reading of the JSON can make.

    Never raises for a render failure: the structural diagnostics are the more
    important half of the answer and must survive a missing GL context.
    """
    binary = _scene_preview_binary()
    if not binary:
        return None, {"ok": False,
                      "error": "scene renderer not built; expected "
                               "build-super/assistant/scene_preview"}, {}
    started = time.monotonic()
    # Unique per call: concurrent validations cannot share or overwrite files,
    # and the whole directory is removed on every exit path.
    workdir = tempfile.mkdtemp(prefix="klina-khse-")
    doc_path = os.path.join(workdir, "scene.json")
    bmp_path = os.path.join(workdir, "frame.bmp")
    jpg_path = os.path.join(workdir, "frame.jpg")
    meta = {"ok": False}
    report = {}
    try:
        with open(doc_path, "w", encoding="utf-8") as handle:
            json.dump(document, handle, ensure_ascii=False)
        for quality in (_FRAME_QUALITY, _FRAME_FALLBACK_QUALITY):
            try:
                completed = subprocess.run(
                    [binary, doc_path, bmp_path,
                     "--time={:.3f}".format(time_value),
                     "--width=1280", "--height=720",
                     "--frame=" + jpg_path,
                     "--frame-max=" + str(_FRAME_MAX_EDGE),
                     "--frame-quality=" + str(quality)],
                    capture_output=True, text=True, timeout=_FRAME_TIMEOUT,
                    check=False)
            except subprocess.TimeoutExpired:
                meta = {"ok": False, "error": "scene_preview timed out"}
                break
            elapsed_ms = (time.monotonic() - started) * 1000.0
            stdout = completed.stdout or ""
            stderr = completed.stderr or ""
            scene_match = _SCENE_LINE.search(stdout)
            if scene_match:
                report["scene"] = {
                    "id": scene_match.group(1),
                    "duration": float(scene_match.group(2)),
                    "parts": int(scene_match.group(3)),
                    "vertices": int(scene_match.group(4)),
                    "triangles": int(scene_match.group(5)),
                    "edges": int(scene_match.group(6)),
                }
            annotation_match = _ANNOTATION_LINE.search(stdout)
            if annotation_match:
                report["annotations"] = {
                    "visible": int(annotation_match.group(1)),
                    "on_screen": int(annotation_match.group(2)),
                    "clipped": int(annotation_match.group(3)),
                    "overlapping": int(annotation_match.group(4)),
                    "subject_overlap": int(annotation_match.group(5)),
                    "missing_glyphs": int(annotation_match.group(6)),
                }
            metrics_match = _METRICS_LINE.search(stdout)
            if metrics_match:
                report["metrics"] = {
                    "subject_coverage": float(metrics_match.group(1)),
                    "subject_offscreen": metrics_match.group(2) == "1",
                    "min_part_px": float(metrics_match.group(3)),
                    "visible_parts": int(metrics_match.group(4)),
                    "line_density": float(metrics_match.group(5)),
                    "near_far_valid": metrics_match.group(6) == "ok",
                    "authored_crop": metrics_match.group(7) == "authored",
                }
            audit = []
            for line in stdout.splitlines():
                audit_match = _AUDIT_LINE.match(line)
                if audit_match:
                    audit.append({"code": audit_match.group(1),
                                  "path": audit_match.group(2),
                                  "message": audit_match.group(3)})
            if audit:
                report["audit"] = audit
            diagnostics = _khse_diagnostics(stderr)
            if diagnostics:
                # The validator rejected the document: no frame exists, and
                # the exact field paths are the whole answer.
                report["diagnostics"] = diagnostics
                meta = {"ok": False,
                        "error": "document rejected ({} diagnostic(s))"
                                 .format(len(diagnostics)),
                        "render_ms": round(elapsed_ms, 1)}
                break
            if completed.returncode != 0:
                meta = {"ok": False,
                        "error": "render failed: "
                                 + (stderr or stdout).strip()[-800:],
                        "render_ms": round(elapsed_ms, 1)}
                break
            if not os.path.isfile(jpg_path):
                meta = {"ok": False, "error": "scene_preview wrote no frame",
                        "render_ms": round(elapsed_ms, 1)}
                break
            with open(jpg_path, "rb") as handle:
                data = handle.read()
            if not data:
                meta = {"ok": False, "error": "scene_preview wrote no frame"}
                break
            if len(data) > _FRAME_BYTES_TARGET:
                # One lower-quality retry rather than shipping an oversized
                # block; if it still does not fit, report the failure.
                meta = {"ok": False,
                        "error": "frame {} bytes exceeds {} byte budget at q{}"
                                 .format(len(data), _FRAME_BYTES_TARGET,
                                         quality)}
                continue
            match = re.search(r"encode_ms=([0-9.]+)", stdout)
            meta = {
                "ok": True,
                "mime": "image/jpeg",
                "bytes": len(data),
                "width": _FRAME_MAX_EDGE,
                "height": 720,
                "jpeg_quality": quality,
                "max_edge": _FRAME_MAX_EDGE,
                "render_ms": round(elapsed_ms, 1),
                "scene_time": round(time_value, 3),
            }
            if match:
                meta["encode_ms"] = float(match.group(1))
            quality = _measure_quality(bmp_path, report, document.get("domain"))
            if quality is not None:
                report["quality"] = quality
            return base64.b64encode(data).decode("ascii"), meta, report
        return None, meta, report
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


def _measure_quality(bmp_path, report, domain):
    """Level-1 gate over the rendered BMP (spec 8.1). Never raises: a missing
    or undecodable frame must not turn a successful render into a failure."""
    if not os.path.isfile(bmp_path):
        return None
    try:
        with open(bmp_path, "rb") as handle:
            data = handle.read()
        return scene_quality.analyze_bmp(data, report, domain)
    except (OSError, ValueError):
        return None


def _khse_diagnostics(stderr):
    """Extract validator diagnostics from scene_preview's rejection block.

    scene_preview prints one line per code as `  <code> <path>: <message>`, so
    the model gets the exact field to fix instead of "rejected".
    """
    diagnostics = []
    collecting = False
    for line in (stderr or "").splitlines():
        if ("khse document rejected" in line
                or "khse compile failed" in line):
            collecting = True
            continue
        if collecting:
            match = _DIAGNOSTIC_LINE.match(line)
            if match:
                diagnostics.append({"code": match.group(1),
                                    "path": match.group(2),
                                    "message": match.group(3)})
            elif line.strip():
                break
    return diagnostics


def _khse_advice(report, document, document_bytes, screenshot):
    """Turn frame counters into the one or two fixes that matter.

    The counters are the renderer's own audit of the frame it drew, so each
    piece of advice names a measured defect and a mechanical fix. Taste is not
    guessed at here.
    """
    advice = []
    # Advisory audits are measured document facts (still scene, dangling
    # anchor, unreadable colour). The message already names the fix.
    for item in report.get("audit") or []:
        advice.append("{} ({}): {}".format(item["code"], item["path"],
                                           item["message"]))
    # The daemon bounds the whole completed payload (reply + status + the
    # nested document), so the document's own ceiling is a little lower than
    # the transport budget.
    if document_bytes > _TRANSPORT_BYTES:
        advice.append(
            "transport_budget: the document is {} bytes but the daemon drops "
            "any presentation over {} bytes before it reaches the stage, so "
            "this scene would never render. Cut objects/annotations (the "
            "templates measure 9.9-21.8 KB).".format(
                document_bytes, _TRANSPORT_BYTES))
    elif document_bytes > _TRANSPORT_BYTES - 1024:
        advice.append(
            "transport_margin: the document is {} bytes; the {} byte cap also "
            "carries the reply text and status, so only about 1 KB is left. "
            "Trim a few annotations or parts.".format(
                document_bytes, _TRANSPORT_BYTES))
    annotations = report.get("annotations")
    if annotations:
        if annotations["overlapping"]:
            advice.append(
                "labels_overlap: {} label(s) were moved off their preferred "
                "spot because they collided. Shorten the text, raise the "
                "anchor offset clear of the part (roughly body radius + 0.5), "
                "or give crowded labels different [start, end) windows."
                .format(annotations["overlapping"]))
        if annotations.get("subject_overlap"):
            advice.append(
                "labels_on_subject: {} label box(es) sit on the subject keep-out "
                "area. Move the anchor outward (body radius + 0.5) or shorten "
                "the text so the box clears the object it names.".format(
                    annotations["subject_overlap"]))
        if annotations["clipped"]:
            advice.append(
                "labels_clipped: {} label(s) do not fit inside the frame. "
                "Shorten the text or pull the camera back / re-target the shot "
                "so the labelled part sits near the centre.".format(
                    annotations["clipped"]))
        if annotations["missing_glyphs"]:
            advice.append(
                "missing_glyphs: {} character(s) are not in the bundled CJK "
                "atlas and render as replacement boxes. Use common Chinese or "
                "ASCII; avoid rare symbols.".format(
                    annotations["missing_glyphs"]))
        off_screen = annotations["visible"] - annotations["on_screen"]
        if off_screen > 0:
            advice.append(
                "labels_off_screen: {} of {} labels are hidden or outside the "
                "frame at this second. Either the labelled part is out of the "
                "shot, or the label window does not cover this time.".format(
                    off_screen, annotations["visible"]))
    quality = report.get("quality") or {}
    for violation in quality.get("violations") or []:
        advice.append(
            "quality_{}: {}".format(violation["code"], violation["message"]))
    if not screenshot.get("ok"):
        advice.append(
            "screenshot_unavailable: the frame could not be rendered, so only "
            "the structural result is known. Do not claim to have seen it.")
    else:
        annotations = report.get("annotations") or {}
        if not annotations.get("visible"):
            advice.append(
                "no_labels: this document declares no label visible at this "
                "second. If the reply names parts, anchor annotations to them "
                "so the picture is readable without the speech.")
    return advice


def _khse_summary(document, document_bytes):
    scene = document.get("scene") if isinstance(document, dict) else None
    scene = scene if isinstance(scene, dict) else {}
    objects = document.get("objects")
    return {
        "id": scene.get("id", ""),
        "title": scene.get("title", ""),
        "duration": scene.get("duration"),
        "loop": scene.get("loop", False),
        "objects": len(objects) if isinstance(objects, list) else 0,
        "bytes": document_bytes,
        "transport_budget": _TRANSPORT_BYTES,
    }


def _scene_document(arguments):
    """Read the document argument, which may be an object or JSON text.

    The model writes JSON, and some clients stringify nested objects to keep
    the call small. Accepting both means a correct document is never rejected
    over the transport shape.
    """
    document = arguments.get("document")
    if isinstance(document, str):
        try:
            document = json.loads(document)
        except ValueError as error:
            return None, "document is not valid JSON: {}".format(error)
    if not isinstance(document, dict):
        return None, "document must be one khse.scene object"
    return document, None


def tool_validate_scene(arguments):
    """Run a scene document through the desktop's own render path.

    scene_preview is the same binary the preview runs use: it validates the
    document, compiles it to a Frame3D, prepares it into the KHSE scene and
    renders the frame at the requested second. The counters it prints are the
    renderer's own audit of that frame — labels placed, labels pushed off their
    anchor by collisions, labels clipped by the frame, glyphs missing from the
    atlas — so `ok` is a statement about pixels, not about JSON shape.

    With include_screenshot the real frame comes back as an image block. A
    render failure never erases the structural diagnostics: the model needs
    the field path to fix, whether or not a GPU was available.
    """
    global _VALIDATE_CALLS
    if _VALIDATE_CALLS >= _VALIDATE_BUDGET:
        raise IpcError(
            "validation budget exhausted ({} calls this turn); answer with "
            "the last confirmed document instead of re-checking".format(
                _VALIDATE_BUDGET))
    _VALIDATE_CALLS += 1

    document, error = _scene_document(arguments)
    if error:
        raise IpcError(error)
    include_screenshot = arguments.get("include_screenshot", False)
    if not isinstance(include_screenshot, bool):
        raise IpcError("include_screenshot must be a boolean")

    duration = 0.0
    scene = document.get("scene")
    if isinstance(scene, dict) and isinstance(scene.get("duration"), (int, float)):
        duration = float(scene["duration"])

    def clamp_time(value):
        value = max(0.0, float(value))
        if duration > 0.0:
            # Clamp instead of rejecting: a t just past the end is a typo, and
            # KHSE renders a non-looping scene's last pose there anyway.
            value = min(value, max(0.0, duration - 1e-3))
        return value

    raw_times = arguments.get("times")
    if raw_times is not None:
        if "time" in arguments:
            raise IpcError("pass either time or times, not both")
        if not isinstance(raw_times, list) or not 1 <= len(raw_times) <= _KEYFRAME_LIMIT:
            raise IpcError("times must be a list of 1-{} seconds".format(
                _KEYFRAME_LIMIT))
        for item in raw_times:
            if isinstance(item, bool) or not isinstance(item, (int, float)):
                raise IpcError("times must be numbers of seconds")
        sample_times = [clamp_time(item) for item in raw_times]
    else:
        time_value = arguments.get("time", 0.0)
        if isinstance(time_value, bool) or not isinstance(
                time_value, (int, float)):
            raise IpcError("time must be a number of seconds")
        sample_times = [clamp_time(time_value)]

    # Compact form: the transport counts the bytes the model actually writes,
    # and the daemon's own bound (bounded_presentation) is measured the same
    # way. Pretty-printing adds several KB of whitespace to a document of this
    # size, so the model must send it minified.
    document_bytes = len(json.dumps(document, ensure_ascii=False,
                                    separators=(",", ":")).encode("utf-8"))
    summary = _khse_summary(document, document_bytes)

    # Keyframe sampling: one render per requested second. A rejected document
    # is rejected identically at every time, so the first diagnostics stop the
    # loop and are the whole answer.
    frames = []
    images = []
    diagnostics = []
    advice_times = {}
    scene_report = None
    for sample in sample_times:
        data, screenshot, report = _render_scene_frame(document, sample)
        if scene_report is None:
            scene_report = report
        frame_diagnostics = report.get("diagnostics") or []
        if frame_diagnostics:
            diagnostics = frame_diagnostics
        frame_advice = _khse_advice(report, document, document_bytes, screenshot)
        frame_quality = report.get("quality") or {}
        frames.append({
            "time": round(sample, 3),
            "ok": bool(screenshot.get("ok")) and not frame_diagnostics
                  and frame_quality.get("ok", True),
            "scene": report.get("scene"),
            "annotations": report.get("annotations"),
            "metrics": report.get("metrics"),
            "quality": report.get("quality"),
            "audit": report.get("audit") or [],
            "screenshot": screenshot,
            "advice": frame_advice,
        })
        for line in frame_advice:
            advice_times.setdefault(line, []).append(round(sample, 3))
        if data and include_screenshot:
            images.append((data, "image/jpeg"))
        if diagnostics:
            break

    # A defect seen at every sample is the document's; one seen at a single
    # keyframe names that second, so the fix is aimed at the right pose.
    advice = []
    for line, times in advice_times.items():
        if len(frames) > 1 and len(times) < len(frames):
            advice.append("at {}s: {}".format(
                ",".join("{:g}".format(t) for t in times), line))
        else:
            advice.append(line)

    first = frames[0]
    result = {
        "ok": all(frame["ok"] for frame in frames) and not diagnostics,
        "document": summary,
        "scene": (scene_report or {}).get("scene"),
        "annotations": first.get("annotations"),
        "metrics": first.get("metrics"),
        "quality": first.get("quality"),
        "audit": first.get("audit") or [],
        "diagnostics": diagnostics,
        "findings": [],
        "advice": advice,
        "screenshot": first.get("screenshot"),
        "note": (
            "findings/advice are the renderer's audit of the frame it drew at "
            "t={:.2f}s through the same Validate -> Compile -> Prepare -> "
            "Submit path as the desktop. annotations.clipped, .overlapping and "
            ".missing_glyphs are hard layout defects; diagnostics are document "
            "errors with the exact field path; audit[] is advisory scene "
            "quality (still scene, short motion, dangling label, unreadable "
            "colour) with the fix. document.transport_budget is "
            "the whole completed payload's cap (reply and status included), "
            "so a document near it is dropped before it reaches the stage."
            .format(first["time"])),
    }
    if len(frames) > 1:
        result["frames"] = frames
        result["note"] += (
            " frames[] audits each sampled keyframe; advice merges the "
            "defects of all of them.")
    if diagnostics:
        result["findings"] = ["{} {}: {}".format(item["code"], item["path"],
                                                item["message"])
                              for item in diagnostics]
        result["note"] = ("The document was rejected before rendering. Fix "
                          "every finding, then validate again. " + result["note"])
    if include_screenshot:
        if images:
            order = ", ".join("{}s".format(frame["time"]) for frame in frames
                              if frame.get("screenshot", {}).get("ok"))
            result["note"] += (
                " The attached images are this document's real post-processed "
                "frames in sample order ({}), not sketches: judge composition, "
                "label placement and readability from the pixels.".format(order))
        else:
            result["note"] += (
                " include_screenshot was requested but no frame was produced; "
                "visual inspection did NOT happen.")
    text = json.dumps(result, ensure_ascii=False)
    # The frame is always rendered (the annotation counters come from that
    # run), but the image block is only paid for when the model asked for it.
    return ToolReply(text, images) if images else text


def tool_scene_capabilities(arguments):
    """Describe the renderer contract this build actually accepts.

    The list mirrors scene_plan/build validation and the KHSE adapters. It is
    deliberately data, not art direction: the brain chooses what to draw.
    """
    try:
        converter_caps = _scene_converter().capabilities()
        converter_ok = True
    except Exception as error:  # noqa: BLE001 - report, never fail capabilities
        converter_caps = {"error": str(error)}
        converter_ok = False
    payload = {
        "ok": True,
        "schema": {"name": scene_plan.SCHEMA_NAME,
                   "version": scene_plan.SCHEMA_VERSION},
        "transport_bytes": _TRANSPORT_BYTES,
        "document_bytes_max": 256 * 1024,
        "object_types": ["group", "mesh", "primitive", "joint",
                         "annotation_anchor"],
        "geometry_sources": ["primitive", "procedural", "asset", "mesh"],
        "inline_mesh": {
            "geometry_path": "objects[].geometry.mesh",
            "positions": "flat xyz triples",
            "indices": "triangle index triples (optional)",
            "edges": "index pairs (optional; indices or edges required)",
            "limits": {"vertices": 12000, "triangles": 24000, "edges": 36000},
        },
        "converters": converter_caps if converter_ok else {"error": converter_caps["error"]},
        "primitives": {
            "box": ["width", "height", "depth"],
            "sphere": ["radius", "segments", "rings"],
            "cylinder": ["radius", "height", "segments"],
            "cone": ["radius", "height", "segments"],
            "capsule": ["radius", "length", "segments", "cap_rings"],
            "torus": ["major_radius", "minor_radius", "major_segments",
                      "minor_segments"],
        },
        "procedural_builders": {
            "aircraft": ["aircraft.fuselage", "aircraft.wing",
                         "aircraft.stabilizer_v", "aircraft.nacelle",
                         "aircraft.landing_gear", "aircraft.wheel",
                         "aircraft.arrow", "aircraft.runway"],
            "engine": ["engine.crankcase", "engine.cylinder", "engine.head",
                       "engine.piston", "engine.rod", "engine.crankshaft",
                       "engine.valve", "engine.spark_plug"],
            "mechanical": ["machine.gear"],
            "astronomy": ["solar.sun", "solar.orbit", "atom.nucleus",
                          "atom.shell"],
            "generic": ["generic.core"],
        },
        "appearance_modes": ["wireframe", "wireframe_with_glow",
                             "transparent_surface", "surface_with_edges",
                             "solid_visualization", "particle_representation",
                             "hybrid"],
        "animation_properties": ["translation", "rotation_euler_deg", "scale",
                                 "joint_angle_deg", "joint_offset",
                                 "visibility"],
        "interpolations": ["step", "linear", "ease_in_out", "cubic"],
        "camera_presets": list(scene_plan.SHOT_PRESETS),
        "annotation_types": list(scene_plan.ANNOTATION_TYPES),
        "annotation_placements": list(scene_plan.ANNOTATION_PLACEMENTS),
        "effect_kinds": ["ambient_dust", "star_particles", "energy_particles",
                         "flow_particles", "exhaust_particles",
                         "spark_particles", "impact_particles",
                         "micro_particles", "trail_particles",
                         "field_particles"],
        "line_styles": ["silhouette", "structural", "technical", "motion_path",
                        "force_vector", "flow_line", "connection",
                        "scan_line", "beam", "leader"],
        "asset_formats": ["obj"],
        "2d": {
            "note": ("No raster canvas: build 2D explanatory layers inside the "
                     "same document with fixed_screen or "
                     "screen_anchored_with_leader annotations, line effects "
                     "with arrow/flow styles, and a grid backdrop."),
        },
        "display": {
            "note": ("A separate rendering path for agent-authored web "
                     "content. Publish with display_publish; its receipt is "
                     "authoritative and an envelope echo is optional. "
                     "HTML/Three.js/Canvas/SVG never pass through KHSE, and "
                     "the page runs isolated with no network access."),
            # Declared capabilities, mirroring the C++ backend registry. The
            # planner chooses from facts, not from backend names. A backend
            # only ever receives kinds it declares; the host never converts an
            # artifact to another kind to fit a backend.
            "backends": [
                {"id": "threejs",
                 "input_formats": ["web_bundle", "svg_document"],
                 "render_apis": ["webgl2", "webgl1"], "interactive": True,
                 "free_camera": True, "animation": True, "capture": True,
                 "screen_space_2d": False, "isolation": "wkwebview-content-process"},
                {"id": "web", "input_formats": ["web_bundle", "svg_document"],
                 "render_apis": ["webgl2", "webgl1", "canvas2d"],
                 "interactive": True, "free_camera": True, "animation": True,
                 "capture": True, "screen_space_2d": False,
                 "isolation": "wkwebview-content-process"},
                {"id": "canvas", "input_formats": ["web_bundle", "svg_document"],
                 "render_apis": ["canvas2d"], "interactive": True,
                 "free_camera": False, "animation": True, "capture": True,
                 "screen_space_2d": True,
                 "isolation": "wkwebview-content-process"},
                {"id": "glb", "input_formats": ["glb_asset"],
                 "render_apis": ["webgl2", "webgl1"], "interactive": True,
                 "free_camera": True, "animation": True, "capture": True,
                 "screen_space_2d": False,
                 "isolation": "wkwebview-content-process",
                 "viewer": "klina-display://vendor/glb/viewer.html"},
                {"id": "native_opengl", "input_formats": ["native_khse_scene"],
                 "render_apis": ["opengl"], "interactive": True,
                 "free_camera": True, "animation": True, "capture": True,
                 "screen_space_2d": False, "isolation": "in-process-native"},
            ],
            "kinds": ["web_bundle", "svg_document", "glb_asset"],
            "selection": ("Exact backend first; an unavailable backend falls "
                          "back only to one declaring the same kind. A "
                          "registered backend that does not declare the kind "
                          "is an error, not a reroute. Two publishes per turn "
                          "allow at most one revision after a local failure."),
            "vendor": [
                "klina-display://vendor/three/three.module.js (three@0.169.0)",
                ("klina-display://vendor/three/examples/jsm/ (the complete "
                 "official addons tree for the same version, including the "
                 "Draco and Basis decoders)"),
            ],
            "limits": {"manifest_bytes": MAX_DISPLAY_MANIFEST_BYTES,
                       "files": MAX_DISPLAY_FILES,
                       "file_bytes": MAX_DISPLAY_FILE_BYTES,
                       "total_bytes": MAX_DISPLAY_TOTAL_BYTES,
                       "publishes_per_turn": DISPLAY_PUBLISH_LIMIT},
        },
        "budgets": {"objects": 256, "animations": 128, "keyframes": 64,
                    "annotations": 32, "effects": 16, "shots": 16,
                    "particles_total": 2048, "line_points_total": 1024},
    }
    if CREATION_PATH == "khse":
        payload.pop("display", None)
    return json.dumps(payload, ensure_ascii=False)


def tool_scene_patch(arguments):
    """Merge a patch into a scene_edit handle and report diagnostics.

    This is an optional preview for composition experiments; it is not on the
    delivery path. Validate an authored document with ``validate_scene``.
    """
    global _PATCH_CALLS
    if _PATCH_CALLS >= _PATCH_BUDGET:
        raise IpcError(
            "scene_patch budget exhausted ({} calls this turn); send the "
            "plan and let the bridge merge it".format(_PATCH_BUDGET))
    _PATCH_CALLS += 1
    plan = {
        "scene_ref": arguments.get("scene_ref"),
        "patch": arguments.get("patch", {}),
    }
    if not plan["scene_ref"]:
        raise IpcError("pass scene_ref from scene_edit")
    if not isinstance(plan["patch"], dict):
        raise IpcError("patch must be an object")
    document, diagnostics, source = scene_plan.resolve_plan(
        plan, scene_plan.current_scope())
    result = {
        "ok": not diagnostics and document is not None,
        "source": source,
        "diagnostics": diagnostics,
    }
    if document is not None:
        result["outline"] = scene_plan.document_outline(document)
        result["document_bytes"] = scene_plan.document_bytes(document)
        result["transport_budget"] = _TRANSPORT_BYTES
        include_screenshot = arguments.get("include_screenshot", False)
        if include_screenshot:
            if not isinstance(include_screenshot, bool):
                raise IpcError("include_screenshot must be a boolean")
            data, screenshot, report = _render_scene_frame(document, 0.0)
            result["screenshot"] = screenshot
            if report.get("annotations"):
                result["annotations"] = report["annotations"]
            if report.get("metrics"):
                result["metrics"] = report["metrics"]
            if report.get("quality"):
                result["quality"] = report["quality"]
            if data:
                text = json.dumps(result, ensure_ascii=False)
                return ToolReply(text, [(data, "image/jpeg")])
    result["note"] = (
        "ok means the merged document passes the bridge's local structural "
        "check; the desktop still compiles and validates it. The scenes that "
        "matter for delivery are the ones in your final JSON.")
    return json.dumps(result, ensure_ascii=False)


def tool_scene_edit(arguments):
    """Apply generic scene-graph operations to a document or existing handle.

    This is the general editor for authored scenes: create/update/delete
    nodes, set camera and style, upsert animations and annotations. The
    result is validated on a copy and only stored when it passes, so a bad
    operation list never replaces a working scene. Passing the same
    `patch_id` twice returns the same scene_ref (idempotent retries).
    """
    global _PATCH_CALLS
    if _PATCH_CALLS >= _PATCH_BUDGET:
        raise IpcError(
            "scene_edit budget exhausted ({} calls this turn); put the full "
            "document in the final JSON instead".format(_PATCH_BUDGET))
    _PATCH_CALLS += 1
    ops = arguments.get("ops")
    patch_id = arguments.get("patch_id")
    if patch_id is not None and not isinstance(patch_id, str):
        raise IpcError("patch_id must be a string")
    if patch_id:
        replay = scene_plan.find_handle_by_patch(patch_id)
        if replay is not None:
            handle_id, document, _, revision = replay
            result = {
                "ok": True,
                "scene_ref": handle_id,
                "revision": revision,
                "replayed": True,
                "document_bytes": scene_plan.document_bytes(document),
                "transport_budget": _TRANSPORT_BYTES,
            }
            return json.dumps(result, ensure_ascii=False)
    scene_ref = arguments.get("scene_ref")
    document = arguments.get("document")
    if scene_ref:
        record = scene_plan.load_handle_record(scene_ref)
        document = record["document"]
        current_revision = int(record.get("revision") or 0)
        template_id = str(record.get("template_id") or "")
    elif isinstance(document, dict):
        if not isinstance(document.get("objects"), list):
            raise IpcError("document must be a full khse.scene with objects")
        diagnostics = scene_plan.validate_document(document)
        if diagnostics:
            first = diagnostics[0]
            raise IpcError("document 校验失败：{} {}".format(
                first.get("path"), first.get("message")))
        current_revision = int(arguments.get("base_revision") or 0)
        template_id = ""
    else:
        raise IpcError("pass scene_ref or document")
    base_revision = arguments.get("base_revision")
    if base_revision is not None and int(base_revision) != current_revision:
        raise IpcError("场景版本冲突：当前 revision {}，请求 base_revision {}"
                       .format(current_revision, int(base_revision)))
    try:
        patched = scene_plan.apply_ops(document, ops)
    except scene_plan.ScenePlanError as error:
        raise IpcError(str(error))
    handle_id = scene_plan.create_handle(
        patched, template_id, patch_id=patch_id,
        revision=current_revision + 1)
    result = {
        "ok": True,
        "scene_ref": handle_id,
        "revision": current_revision + 1,
        "document_bytes": scene_plan.document_bytes(patched),
        "transport_budget": _TRANSPORT_BYTES,
        "objects": len(patched.get("objects") or []),
        "outline": scene_plan.document_outline(patched),
    }
    include_screenshot = arguments.get("include_screenshot", False)
    if include_screenshot:
        if not isinstance(include_screenshot, bool):
            raise IpcError("include_screenshot must be a boolean")
        data, screenshot, report = _render_scene_frame(patched, 0.0)
        result["screenshot"] = screenshot
        for key in ("annotations", "metrics", "quality"):
            if report.get(key):
                result[key] = report[key]
        if data:
            text = json.dumps(result, ensure_ascii=False)
            return ToolReply(text, [(data, "image/jpeg")])
    result["note"] = (
        "Keep editing with the same ref while composing. For delivery, write "
        "your complete document in `presentation`; for same-turn incremental "
        "edits after scene_edit the bridge also accepts this scene_ref and "
        "resolves it to the full document. The desktop re-validates and "
        "compiles whatever arrives.")
    return json.dumps(result, ensure_ascii=False)


def _scene_converter():
    global _CONVERTER
    if _CONVERTER is None:
        try:
            import scene_converter
        except ImportError as error:
            raise IpcError(
                "scene converter is unavailable in this build: {}".format(
                    error))
        _CONVERTER = scene_converter.SceneConverter()
    return _CONVERTER


def tool_scene_convert(arguments):
    """Convert an authoring format into KHSE and return a scene_ref.

    Create mode takes ``format`` + ``input``. Patch mode takes ``scene_ref``
    + ``ops`` and applies the whitelisted scene-plan operations to the stored
    document. The converter never returns a document that failed local
    structural validation; the desktop still re-validates and compiles it.
    """
    global _CONVERT_CALLS
    if _CONVERT_CALLS >= _CONVERT_BUDGET:
        raise IpcError(
            "scene_convert budget exhausted ({} calls this turn)".format(
                _CONVERT_BUDGET))
    _CONVERT_CALLS += 1
    converter = _scene_converter()
    scene_ref = arguments.get("scene_ref")
    ops = arguments.get("ops")
    include_screenshot = arguments.get("include_screenshot", False)
    if not isinstance(include_screenshot, bool):
        raise IpcError("include_screenshot must be a boolean")
    if scene_ref:
        if ops is None:
            raise IpcError("scene_ref patch mode needs ops")
        record = scene_plan.load_handle_record(scene_ref)
        current_revision = int(record.get("revision") or 0)
        result = converter.patch(record["document"], ops)
        provenance = {
            "adapter": "patch",
            "version": "1.0.0",
            "source_ref": scene_ref,
        }
    else:
        fmt = arguments.get("format")
        if not isinstance(fmt, str) or not fmt.strip():
            raise IpcError("format must be a non-empty string")
        if "input" not in arguments:
            raise IpcError("input is required")
        payload = arguments.get("input")
        if isinstance(payload, str) and fmt.strip().lower() != "glb":
            try:
                payload = json.loads(payload)
            except ValueError as error:
                raise IpcError(
                    "input is not valid JSON: {}".format(error))
        version = arguments.get("version")
        if version is not None and not isinstance(version, str):
            raise IpcError("version must be a string")
        options = arguments.get("options") or {}
        if not isinstance(options, dict):
            raise IpcError("options must be an object")
        for key in ("scene_id", "title", "domain", "duration"):
            if key in arguments and key not in options:
                options[key] = arguments[key]
        result = converter.convert(fmt.strip().lower(), payload, version,
                                   options)
        current_revision = 0
        provenance = {
            "adapter": result.adapter,
            "version": result.version,
        }
    if not result.ok:
        return json.dumps({
            "ok": False,
            "diagnostics": result.diagnostics,
            "warnings": result.warnings,
            "metrics": result.metrics,
            "adapter": result.adapter,
            "version": result.version,
            "note": ("Conversion failed before a handle was created. Fix "
                     "every diagnostic path; no template or placeholder "
                     "scene was substituted."),
        }, ensure_ascii=False)
    document = result.document
    document_bytes = scene_plan.document_bytes(document)
    if document_bytes > _TRANSPORT_BYTES:
        raise IpcError(
            "converted document is {} bytes, over the {} byte transport "
            "budget".format(document_bytes, _TRANSPORT_BYTES))
    handle_id = scene_plan.create_handle(
        document, "converted:" + result.adapter,
        revision=current_revision + 1)
    output = {
        "ok": True,
        "scene_ref": handle_id,
        "revision": current_revision + 1,
        "adapter": result.adapter,
        "version": result.version,
        "cached": result.cached,
        "provenance": provenance,
        "document_bytes": document_bytes,
        "transport_budget": _TRANSPORT_BYTES,
        "outline": scene_plan.document_outline(document),
        "metrics": result.metrics,
        "diagnostics": result.diagnostics,
        "warnings": result.warnings,
    }
    if arguments.get("include_document") is True:
        output["document"] = document
    if include_screenshot:
        if _VALIDATE_CALLS >= _VALIDATE_BUDGET:
            raise IpcError(
                "validation budget exhausted ({} calls this turn)".format(
                    _VALIDATE_BUDGET))
        _VALIDATE_CALLS += 1
        duration = float((document.get("scene") or {}).get("duration") or 0.0)
        time_value = arguments.get("time", 0.0)
        if isinstance(time_value, bool) or not isinstance(
                time_value, (int, float)):
            raise IpcError("time must be a number of seconds")
        time_value = max(0.0, float(time_value))
        if duration > 0.0:
            time_value = min(time_value, max(0.0, duration - 1e-3))
        data, screenshot, report = _render_scene_frame(document, time_value)
        output["screenshot"] = screenshot
        for key in ("annotations", "metrics", "quality", "scene", "audit"):
            if report.get(key):
                output[key] = report[key]
        output["advice"] = _khse_advice(report, document, document_bytes,
                                        screenshot)
        if data:
            return ToolReply(json.dumps(output, ensure_ascii=False),
                             [(data, "image/jpeg")])
    output["note"] = (
        "The document behind scene_ref passed the converter and local "
        "structural validation. The desktop still performs Validate -> "
        "Compile -> render; do not claim pixels unless include_screenshot "
        "returned a frame.")
    return json.dumps(output, ensure_ascii=False)


# --- display publishing ----------------------------------------------------


def _display_root():
    explicit = os.environ.get("KLINA_DISPLAY_ROOT", "")
    if explicit:
        return explicit
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "")
    if runtime:
        return os.path.join(runtime, "display")
    home = os.path.expanduser("~")
    if home and home != "~":
        return os.path.join(home, "Library", "Application Support",
                            "Klina", "display")
    return "/tmp/klina-display"


def _display_path_error(path):
    """Mirror of display::IsSafeRelativePath. Returns "" when safe."""
    if not isinstance(path, str) or not path:
        return "path must be a non-empty string"
    if len(path.encode("utf-8")) > 256:
        return "path is longer than 256 bytes"
    if path.startswith("/") or path.endswith("/"):
        return "path must be relative and not end with '/'"
    if "\\" in path or ":" in path or "\x00" in path:
        return "path has an illegal character"
    for segment in path.split("/"):
        if not segment or segment in (".", ".."):
            return "path has an empty or dot segment"
        if any(ord(character) < 32 for character in segment):
            return "path has a control character"
    extension = os.path.splitext(path)[1].lower()
    if extension not in DISPLAY_FILE_EXTENSIONS:
        return "extension {} is not allowed".format(extension or "<none>")
    return ""


def _display_id_error(artifact_id):
    if not isinstance(artifact_id, str) or not artifact_id:
        return "artifact_id must be a non-empty string"
    if len(artifact_id) > 96 or artifact_id.startswith("."):
        return "artifact_id is too long or starts with '.'"
    for character in artifact_id:
        if not (character.isalnum() or character in "-_."):
            return "artifact_id may only contain letters, digits, '-', '_', '.'"
    return ""


def _display_write_file(directory, relative, data):
    """Writes one artifact file with private permissions, returning its hash."""
    target = os.path.join(directory, relative)
    parent = os.path.dirname(target)
    if parent:
        os.makedirs(parent, mode=0o700, exist_ok=True)
    descriptor = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    digest = hashlib.sha256()
    with os.fdopen(descriptor, "wb") as handle:
        handle.write(data)
        digest.update(data)
    return digest.hexdigest()


def _display_text(decoded):
    """Concatenates the textual artifact files for a static capability check."""
    parts = []
    for path, data in decoded:
        if os.path.splitext(path)[1].lower() not in (
                ".html", ".htm", ".js", ".mjs", ".css", ".json", ".svg",
                ".txt"):
            continue
        try:
            parts.append(data.decode("utf-8"))
        except UnicodeDecodeError:
            continue
    return "\n".join(parts)


def _display_control_names(interaction):
    """Collects control hints from the bounded interaction metadata."""
    names = []

    def visit(value):
        if isinstance(value, str):
            names.append(value.lower())
        elif isinstance(value, list):
            for item in value:
                visit(item)
        elif isinstance(value, dict):
            for key, item in value.items():
                names.append(str(key).lower())
                visit(item)

    visit(interaction)
    return names


def _glb_document(data):
    """Returns (glTF JSON, error) for a .glb or .gltf document.

    Only the JSON chunk is parsed. That is enough to reject an empty or broken
    model structure without pretending to validate every buffer or accessor.
    """
    if data[:4] != b"glTF":
        try:
            return json.loads(data.decode("utf-8")), ""
        except (UnicodeDecodeError, ValueError) as error:
            return None, "not a GLB/glTF document: {}".format(error)
    if len(data) < 20:
        return None, "GLB is shorter than its header"
    version, declared = struct.unpack_from("<II", data, 4)
    if version != 2:
        return None, "GLB version must be 2"
    if declared and declared > len(data):
        return None, "GLB length field exceeds the file"
    offset = 12
    while offset + 8 <= len(data):
        length, chunk_type = struct.unpack_from("<II", data, offset)
        start = offset + 8
        end = start + length
        if end > len(data):
            return None, "GLB chunk exceeds the file"
        if chunk_type == 0x4E4F534A:  # JSON
            try:
                text = data[start:end].decode("utf-8").rstrip(" \t\r\n\x00")
                return json.loads(text), ""
            except (UnicodeDecodeError, ValueError) as error:
                return None, "GLB JSON chunk is invalid: {}".format(error)
        offset = end
    return None, "GLB has no JSON chunk"


def _glb_structure_notes(document):
    """Checks that a glTF document has mesh nodes and usable POSITION data."""
    meshes = document.get("meshes")
    if not isinstance(meshes, list) or not meshes:
        return None, "GLB/glTF has no meshes"
    nodes = document.get("nodes")
    if not isinstance(nodes, list) or not nodes:
        return None, "GLB/glTF has no nodes"
    accessors = document.get("accessors")
    if not isinstance(accessors, list):
        accessors = []
    accessor_indices = set()
    for mesh in meshes:
        if not isinstance(mesh, dict):
            continue
        primitives = mesh.get("primitives")
        if not isinstance(primitives, list):
            continue
        for primitive in primitives:
            attributes = (primitive.get("attributes")
                          if isinstance(primitive, dict) else None)
            position = (attributes.get("POSITION")
                        if isinstance(attributes, dict) else None)
            if isinstance(position, int) and 0 <= position < len(accessors):
                accessor_indices.add(position)
    if not any(isinstance(node, dict) and isinstance(node.get("mesh"), int)
               for node in nodes):
        return None, "GLB/glTF nodes do not reference a mesh"

    notes = []
    minimum = [math.inf, math.inf, math.inf]
    maximum = [-math.inf, -math.inf, -math.inf]
    if not accessor_indices:
        notes.append("no POSITION accessor; geometry may be compressed or "
                     "empty")
    for index in accessor_indices:
        accessor = accessors[index]
        if not isinstance(accessor, dict):
            continue
        low = accessor.get("min")
        high = accessor.get("max")
        if (isinstance(low, list) and isinstance(high, list)
                and len(low) >= 3 and len(high) >= 3
                and all(isinstance(value, (int, float))
                        for value in low[:3] + high[:3])):
            for axis in range(3):
                minimum[axis] = min(minimum[axis], float(low[axis]))
                maximum[axis] = max(maximum[axis], float(high[axis]))
    if accessor_indices and any(value != math.inf for value in minimum):
        extent = [maximum[axis] - minimum[axis] for axis in range(3)]
        largest = max(extent)
        if largest <= 0:
            notes.append("geometry has zero extent")
        elif min(extent) <= largest * 1e-6:
            notes.append("geometry bounds are planar; verify it is not a "
                         "flat model presented as 3D")
    elif accessor_indices:
        notes.append("accessors carry no bounds; depth is unverified")
    notes.append("static check only; camera framing and the first frame "
                 "need visual confirmation")
    return notes, ""


def _capability_gap_log():
    """Where capability gaps are appended so Klina can close them."""
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "")
    if runtime:
        return os.path.join(runtime, "capability-gaps.jsonl")
    return os.path.join(_display_root(), "capability-gaps.jsonl")


def _record_capability_gap(kind, detail):
    """Appends one gap record; never raises into the publish path."""
    try:
        path = _capability_gap_log()
        os.makedirs(os.path.dirname(path), mode=0o700, exist_ok=True)
        record = {
            "event": "capability_gap",
            "kind": kind,
            "detail": detail,
            "at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        }
        with open(path, "a", encoding="utf-8") as handle:
            handle.write(json.dumps(record, ensure_ascii=False) + "\n")
    except OSError:
        pass


def _display_capability_error(decoded):
    """Reports vendor paths the display cannot serve, and records the gap.

    This is deliberately a capability alarm, not a creative rule: it only says
    that a file the page asked for is absent from this build. The model stays
    free to choose the technique; Klina's job is to close the gap. A missing
    module import aborts the entry script, so the static HTML would paint and
    the rendered half would stay blank, which is why the publish fails here
    instead of shipping a dead page.
    """
    references = set(_VENDOR_REFERENCE.findall(_display_text(decoded)))
    if not references:
        return ""
    missing = []
    for relative in sorted(references):
        target = os.path.normpath(os.path.join(_VENDOR_ROOT, relative))
        if not target.startswith(_VENDOR_ROOT + os.sep):
            missing.append(relative)
            continue
        if relative.endswith("/"):
            if not os.path.isdir(target):
                missing.append(relative)
        elif not os.path.isfile(target):
            missing.append(relative)
    if not missing:
        return ""
    _record_capability_gap("vendor_missing", ",".join(missing))
    return ("Klina's display vendor is missing files this page references: {}. "
            "Recorded as a capability gap. The modules cannot load until they "
            "are added; this is a runtime gap, not a limit on what the page "
            "may depict.").format(", ".join(missing))


def _display_visual_check(backend, kind, decoded, interaction, entry):
    """Returns (error, visual_check) for an artifact that claims 3D.

    The check is deliberately backend-capability based, not tied to Three.js
    class names. It never rejects a 2D artifact: canvas, SVG, and web pages
    that do not declare 3D are published as-is. It catches the cheap failure
    modes only: a 3D claim with no GPU surface, and an empty glTF model.
    """
    declared = (interaction.get("dimension")
                if isinstance(interaction, dict) else None)
    if declared not in ("2d", "3d", "mixed"):
        declared = None
    claimed = declared in ("3d", "mixed") or (
        declared is None and backend in ("threejs", "glb"))
    if backend == "canvas" and declared in ("3d", "mixed"):
        return ("backend 'canvas' renders canvas2d only and cannot satisfy a "
                "3D claim; use 'threejs', 'web' with WebGL, or 'glb', or "
                "declare the piece as 2D."), None
    if kind == "svg_document" or backend == "canvas" or not claimed:
        return "", {
            "claimed": "2d" if (kind == "svg_document" or backend == "canvas"
                                 or declared == "2d") else "unknown",
            "checks": "static",
            "status": "pass",
            "notes": [],
        }

    if kind == "glb_asset":
        entry_data = next((data for path, data in decoded if path == entry), b"")
        document, error = _glb_document(entry_data)
        if error:
            return error, None
        notes, error = _glb_structure_notes(document)
        if error:
            return error, None
        return "", {
            "claimed": "3d",
            "checks": "static",
            "status": "warn" if any("planar" in note or "zero extent" in note
                                    or "no bounds" in note for note in notes)
                      else "pass",
            "notes": notes,
        }

    text = _display_text(decoded)
    if not (_WEBGL_EVIDENCE.search(text) or _VENDOR_3D_EVIDENCE.search(text)):
        return ("backend '{}' claims 3D, but no WebGL/WebGPU context or "
                "vendored 3D runtime was found. Publish a 2D piece as 'web' "
                "or 'canvas', or add a real 3D renderer.").format(backend), None
    notes = []
    if not _CANVAS_EVIDENCE.search(text):
        notes.append("no <canvas> found; verify the renderer creates its own "
                     "surface")
    controls = _display_control_names(interaction)
    if not any(name in control for name in controls
               for control in ("rotate", "orbit", "zoom", "pan", "camera")):
        notes.append("interaction metadata does not list rotate/zoom/orbit "
                     "controls")
    notes.append("static check only; perspective, depth and the first frame "
                 "need visual confirmation")
    return "", {
        "claimed": "3d",
        "checks": "static",
        "status": "warn" if any("does not list" in note
                                or "no <canvas>" in note for note in notes)
                  else "pass",
        "notes": notes,
    }


def _display_error(message, suggestion=None):
    payload = {"ok": False, "error": message}
    if suggestion is not None:
        payload["suggestion"] = suggestion
    return payload


_METADATA_SCHEMA = "klina.visual-project.v1"
_MAX_SUMMARY = 400
_MAX_DESCRIPTION = 2000
_MAX_TAG_ITEMS = 12
_MAX_TAG_LENGTH = 48


def _clean_text(value, limit):
    """Model-supplied metadata is untrusted: strip controls and bound it."""
    if not isinstance(value, str):
        return ""
    cleaned = "".join(ch for ch in value
                      if ch >= " " and ch != "\x7f").strip()
    return cleaned[:limit]


def _clean_tags(value):
    if isinstance(value, str):
        value = [value]
    if not isinstance(value, list):
        return []
    tags = []
    for item in value:
        text = _clean_text(item, _MAX_TAG_LENGTH)
        if text and text not in tags:
            tags.append(text)
        if len(tags) >= _MAX_TAG_ITEMS:
            break
    return tags


_MAX_THIRD_PARTY_ASSETS = 32


def _clean_third_party_assets(value):
    """Validates the optional third-party inventory of a published project.

    Each record names one referenced or bundled resource. The model's license
    and version strings are kept as declarations; ``verification`` is always
    ``unverified`` because this layer performs no independent scan. A malformed
    entry is an error, not silently dropped: an incomplete inventory is worse
    than an explicit refusal.
    """
    if value is None:
        return [], None
    if not isinstance(value, list):
        return None, _display_error("third_party_assets must be an array")
    if len(value) > _MAX_THIRD_PARTY_ASSETS:
        return None, _display_error(
            "at most {} third_party_assets records".format(
                _MAX_THIRD_PARTY_ASSETS))
    records = []
    for index, item in enumerate(value):
        if not isinstance(item, dict):
            return None, _display_error(
                "third_party_assets[{}] must be an object".format(index))
        name = _clean_text(item.get("name"), 160)
        source = _clean_text(item.get("source"), 300)
        if not name and not source:
            return None, _display_error(
                "third_party_assets[{}] needs a name or source".format(index))
        digest = _clean_text(item.get("sha256"), 64).lower()
        if digest and (len(digest) != 64
                       or any(ch not in "0123456789abcdef" for ch in digest)):
            return None, _display_error(
                "third_party_assets[{}].sha256 must be a hex digest".format(
                    index))
        records.append({
            "name": name,
            "kind": _clean_text(item.get("kind"), 40),
            "source": source,
            "license": _clean_text(item.get("license"), 80),
            "version": _clean_text(item.get("version"), 80),
            "sha256": digest,
            "modified": _clean_text(item.get("modified"), 160),
            "usage": _clean_text(item.get("usage"), 200),
            "verification": "unverified",
        })
    return records, None


def _display_metadata(arguments):
    """Bounded optional project metadata for an immutable manifest.

    The model can describe the work but cannot claim facts the runtime knows
    better: prompt version/hash come from the bridge environment and license
    declarations stay ``unverified`` until an independent scan proves them.
    """
    third_party, third_party_error = _clean_third_party_assets(
        arguments.get("third_party_assets"))
    if third_party_error is not None:
        return None, third_party_error
    license_value = arguments.get("license_summary")
    license_summary = {"status": "unknown", "summary": "",
                       "source": "none"}
    if license_value is not None:
        license_summary["source"] = "agent-declared"
    if isinstance(license_value, str):
        license_summary["summary"] = _clean_text(license_value, 500)
        license_summary["status"] = "unverified"
    elif isinstance(license_value, dict):
        license_summary["summary"] = _clean_text(
            license_value.get("summary"), 500)
        declared = license_value.get("status")
        # "verified" is never accepted from the model; it requires an
        # independent source/hash check that this stage does not perform.
        license_summary["status"] = (
            "unverified" if declared == "verified"
            else declared if declared in ("unverified", "unknown")
            else "unknown")
    parent = arguments.get("parent_artifact_id")
    if parent is not None and (not isinstance(parent, str)
                               or _display_id_error(parent.strip())):
        return None, _display_error(
            "parent_artifact_id must be a safe artifact id")
    version = os.environ.get("KLINA_VISUAL_PROMPT_VERSION", "").strip()
    digest = os.environ.get("KLINA_VISUAL_PROMPT_HASH", "").strip().lower()
    if digest and (len(digest) != 64
                   or any(ch not in "0123456789abcdef" for ch in digest)):
        digest = ""
    metadata = {
        "metadata_schema": _METADATA_SCHEMA,
        "summary": _clean_text(arguments.get("summary"), _MAX_SUMMARY),
        "description": _clean_text(arguments.get("description"),
                                   _MAX_DESCRIPTION),
        "domain_tags": _clean_tags(arguments.get("domain_tags")),
        "keywords": _clean_tags(arguments.get("keywords")),
        "technology": _clean_text(arguments.get("technology"), 64),
        "task_id": _clean_text(arguments.get("task_id")
                               or os.environ.get("KLINA_TASK_ID", ""), 160),
        "original_request_ref": _clean_text(
            arguments.get("original_request_ref"), 300),
        "parent_artifact_id": parent.strip() if parent else "",
        "parent_version": _clean_text(arguments.get("parent_version"), 32),
        "license_summary": license_summary,
        "third_party_assets": third_party,
        "project_origin": {
            "declared_by": "agent",
            "project_source": "agent-generated",
            "includes_third_party_assets": bool(third_party),
            "distribution_review": "not-performed",
            "verification": "unverified",
        },
        "visual_prompt_version": _clean_text(version, 120),
        "visual_prompt_hash": digest,
        "source_executor": _clean_text(
            os.environ.get("KLINA_SOURCE_EXECUTOR", ""), 120)
        or "claude-code",
        "source_model": _clean_text(
            os.environ.get("KLINA_SOURCE_MODEL", ""), 120) or "unknown",
    }
    return metadata, None


def _display_prepare(arguments):
    """Parses and validates one publish request without touching the disk.

    Returns (request, None) on success or (None, error payload). Together with
    _display_validate and _display_commit this is the single publish path;
    display_publish is the only caller today and display_commit will be the
    second, so the checks cannot drift between the two tools.
    """
    backend = arguments.get("backend")
    if backend not in ("threejs", "web", "canvas", "glb"):
        return None, _display_error(
            "backend must be threejs, web, canvas or glb")
    files_arg = arguments.get("files")
    if not isinstance(files_arg, list) or not files_arg:
        return None, _display_error("files must be a non-empty array")
    if len(files_arg) > MAX_DISPLAY_FILES:
        return None, _display_error(
            "at most {} files per artifact".format(MAX_DISPLAY_FILES))

    decoded = []
    seen = set()
    total = 0
    for item in files_arg:
        if not isinstance(item, dict):
            return None, _display_error("each file must be an object")
        path = item.get("path")
        path_error = _display_path_error(path)
        if path_error:
            return None, _display_error(
                "{}: {}".format(path, path_error))
        if path in seen:
            return None, _display_error("duplicate file path: " + path)
        seen.add(path)
        text = item.get("text")
        encoded = item.get("base64")
        if (text is None) == (encoded is None):
            return None, _display_error(
                "{}: give exactly one of text or base64".format(path))
        if text is not None:
            if not isinstance(text, str):
                return None, _display_error(
                    path + ": text must be a string")
            if _REMOTE_REFERENCE.search(text):
                return None, _display_error(
                    "{}: remote URLs are not allowed; vendor libraries are "
                    "served from klina-display://vendor/".format(path))
            data = text.encode("utf-8")
        else:
            if not isinstance(encoded, str):
                return None, _display_error(
                    path + ": base64 must be a string")
            try:
                data = base64.b64decode(encoded, validate=True)
            except (ValueError, TypeError):
                return None, _display_error(
                    path + ": base64 is malformed")
        if not data:
            return None, _display_error(path + ": file is empty")
        if len(data) > MAX_DISPLAY_FILE_BYTES:
            return None, _display_error(
                "{}: over the {} byte file budget".format(
                    path, MAX_DISPLAY_FILE_BYTES))
        total += len(data)
        if total > MAX_DISPLAY_TOTAL_BYTES:
            return None, _display_error(
                "artifact exceeds the {} byte budget".format(
                    MAX_DISPLAY_TOTAL_BYTES))
        decoded.append((path, data))

    kind = arguments.get("kind")
    if kind is None:
        if backend == "glb" or (len(decoded) == 1
                                and decoded[0][0].lower().endswith(
                                    (".glb", ".gltf"))):
            kind = "glb_asset"
        elif any(path.lower().endswith(".svg") for path, _ in decoded) \
                and len(decoded) == 1:
            kind = "svg_document"
        else:
            kind = "web_bundle"
    if kind not in ("web_bundle", "svg_document", "glb_asset"):
        return None, _display_error(
            "kind must be web_bundle, svg_document or glb_asset")
    if backend == "glb" and kind != "glb_asset":
        return None, _display_error(
            "backend 'glb' requires kind glb_asset")
    if backend != "glb" and kind == "glb_asset":
        return None, _display_error(
            "kind glb_asset requires backend 'glb'")
    entry = arguments.get("entry")
    if entry is None:
        if kind == "glb_asset":
            entry = next((path for path, _ in decoded
                          if path.lower().endswith((".glb", ".gltf"))), "")
        elif kind == "svg_document":
            entry = next((path for path, _ in decoded
                          if path.lower().endswith(".svg")), "")
        else:
            entry = "index.html" if "index.html" in seen else decoded[0][0]
    entry_error = _display_path_error(entry)
    if entry_error:
        return None, _display_error("entry: " + entry_error)
    if entry not in seen:
        return None, _display_error(
            "entry is not listed in files: " + entry)
    if kind == "web_bundle" and not entry.lower().endswith((".html", ".htm")):
        return None, _display_error("web_bundle entry must be .html")
    if kind == "svg_document" and not entry.lower().endswith(".svg"):
        return None, _display_error("svg_document entry must be .svg")
    if kind == "glb_asset" and not entry.lower().endswith((".glb", ".gltf")):
        return None, _display_error(
            "glb_asset entry must be .glb or .gltf")

    metadata, metadata_error = _display_metadata(arguments)
    if metadata_error is not None:
        return None, metadata_error
    return {
        "backend": backend,
        "files": decoded,
        "seen": seen,
        "total": total,
        "kind": kind,
        "entry": entry,
        "title": arguments.get("title"),
        "interaction": arguments.get("interaction"),
        "artifact_id": arguments.get("artifact_id"),
        "metadata": metadata,
    }, None


def _display_validate(request):
    """Runs the capability and 3D-claim checks on a prepared request.

    Returns (visual_check, None) or (None, error payload). The one 3D
    correction per turn is spent here, before anything is written.
    """
    decoded = request["files"]
    backend = request["backend"]
    kind = request["kind"]
    entry = request["entry"]

    # A missing vendor file is a runtime capability gap, not the turn's one 3D
    # correction: the page was fine except for one dependency Klina has yet to
    # ship. It is recorded for the operator and reported without dictating a
    # different creative technique.
    capability_error = _display_capability_error(decoded)
    if capability_error:
        return None, _display_error(
            capability_error,
            suggestion=("Retry once the vendor is updated, or express the "
                        "same idea with modules this build already "
                        "provides."))

    visual_error, visual_check = _display_visual_check(
        backend, kind, decoded, request["interaction"], entry)
    if visual_error:
        if _DISPLAY_VISUAL_FAILURES[0] >= 1:
            return None, _display_error(
                "{} (this turn's one 3D correction is already "
                "spent)".format(visual_error),
                suggestion=("Publish the piece as a 2D 'web'/'canvas' "
                            "artifact, or fix the 3D renderer in the next "
                            "turn; 2D work is not blocked."))
        _DISPLAY_VISUAL_FAILURES[0] += 1
        return None, _display_error(
            visual_error,
            suggestion=("Fix the 3D renderer or publish the piece as a "
                        "2D 'web'/'canvas' artifact; 2D work is not "
                        "blocked."))
    return visual_check, None


def _display_commit(request, visual_check):
    """Writes one prepared request to the display root and returns the receipt.

    This is the only function that creates files, increments the publish
    counter or writes the display audit. Every failure before os.rename leaves
    no artifact directory and spends no publish slot.
    """
    decoded = request["files"]
    backend = request["backend"]
    kind = request["kind"]
    entry = request["entry"]
    total = request["total"]

    artifact_id = request["artifact_id"]
    if artifact_id is None:
        artifact_id = "d" + uuid.uuid4().hex[:16]
    identifier_error = _display_id_error(artifact_id)
    if identifier_error:
        return _display_error(identifier_error)

    root = _display_root()
    try:
        os.makedirs(root, mode=0o700, exist_ok=True)
    except OSError as error:
        return _display_error(
            "display root is unavailable: {}".format(
                error.strerror or "unknown"))
    destination = os.path.join(root, artifact_id)
    if os.path.exists(destination):
        return _display_error(
            "artifact_id already exists; omit artifact_id to get a "
            "fresh id")

    metadata = request.get("metadata") or {}
    parent_id = metadata.get("parent_artifact_id", "")
    if parent_id:
        parent_manifest, parent_error = _read_display_manifest(parent_id)
        if parent_error:
            return _display_error(
                "parent project is unavailable: " + parent_error)
        parent_version = metadata.get("parent_version", "")
        if parent_version and parent_version != parent_manifest["version"]:
            return _display_error(
                "parent project {} is at version {}, not {}".format(
                    parent_id, parent_manifest["version"], parent_version))

    temporary = tempfile.mkdtemp(prefix=".publish-", dir=root)
    try:
        os.chmod(temporary, 0o700)
        entries = []
        for path, data in decoded:
            digest = _display_write_file(temporary, path, data)
            entries.append({"path": path, "bytes": len(data),
                            "sha256": digest})
        # Versioned delivery (task book C2 §7.1): every commit is an immutable
        # version and versions rise within one turn. The digest covers the
        # exact bytes, so a republished page with the same id cannot be
        # mistaken for the old one.
        content_hasher = hashlib.sha256()
        for item in sorted(entries, key=lambda entry: entry["path"]):
            content_hasher.update(item["path"].encode("utf-8"))
            content_hasher.update(b"\0")
            content_hasher.update(item["sha256"].encode("ascii"))
            content_hasher.update(b"\n")
        manifest = {
            "kind": kind,
            "backend": backend,
            "version": "{}.0".format(_DISPLAY_PUBLISHES[0] + 1),
            "artifact_id": artifact_id,
            "entry": entry,
            "role": "artifact",
            "final": True,
            "content_hash": content_hasher.hexdigest(),
            "turn_id": os.environ.get("KLINA_TURN_ID", ""),
            "session_id": os.environ.get("KLINA_SESSION_ID", ""),
            "source_agent": "mcp-display-publish",
            "created_at": time.time(),
            "files": entries,
        }
        title = request["title"]
        title = _clean_text(title, 120)
        if title:
            manifest["title"] = title
        interaction = request["interaction"]
        if isinstance(interaction, dict):
            bounded = json.dumps(interaction, ensure_ascii=False)
            if len(bounded.encode("utf-8")) <= 2048:
                manifest["interaction"] = interaction
        manifest["visual_check"] = visual_check
        # Optional Visual Project metadata. Missing fields stay absent so old
        # readers and old manifests keep working; the metadata schema names the
        # shape when present.
        manifest["metadata_schema"] = metadata.get(
            "metadata_schema", _METADATA_SCHEMA)
        for key in ("summary", "description", "technology", "task_id",
                    "original_request_ref", "parent_artifact_id",
                    "parent_version", "visual_prompt_version",
                    "visual_prompt_hash", "source_executor", "source_model"):
            value = metadata.get(key, "")
            if value:
                manifest[key] = value
        for key in ("domain_tags", "keywords"):
            value = metadata.get(key) or []
            if value:
                manifest[key] = value
        license_summary = metadata.get("license_summary")
        if isinstance(license_summary, dict):
            manifest["license_summary"] = license_summary
        third_party = metadata.get("third_party_assets")
        if third_party:
            manifest["third_party_assets"] = third_party
        project_origin = metadata.get("project_origin")
        if isinstance(project_origin, dict):
            manifest["project_origin"] = project_origin
        encoded_manifest = json.dumps(manifest, ensure_ascii=False)
        if len(encoded_manifest.encode("utf-8")) > MAX_DISPLAY_MANIFEST_BYTES:
            raise ValueError("manifest exceeds the transport budget")
        descriptor = os.open(os.path.join(temporary, "display.manifest.json"),
                             os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            handle.write(encoded_manifest)
        os.rename(temporary, destination)
    except (OSError, ValueError) as error:
        shutil.rmtree(temporary, ignore_errors=True)
        return _display_error("publish failed: {}".format(error))

    _DISPLAY_PUBLISHES[0] += 1
    # The index is derived data written by the one library service, after the
    # artifact directory is already atomically in place. A failure here must
    # never roll back or delete the publication.
    library_indexed = False
    try:
        library_indexed = visual_library.VisualProjectLibrary().record_publication(
            manifest)
    except Exception as error:  # index is best-effort derived state
        sys.stderr.write(
            "klina-mcp: visual project index update failed: {}\n".format(
                error))
    # The audit line is the trust boundary: the bridge forwards a display only
    # when the manifest was produced by this tool in this very turn.
    if not AUDIT_FILE:
        sys.stderr.write(
            "klina-mcp: KLINA_MCP_AUDIT_FILE is empty; published display "
            "cannot be forwarded\n")
    _record_audit({"event": "display",
                   "artifact_id": artifact_id,
                   "manifest": manifest})
    return {
        "ok": True,
        "artifact_id": artifact_id,
        "entry": entry,
        "backend": backend,
        "kind": kind,
        "bytes": total,
        "files": len(entries),
        "publishes_left": DISPLAY_PUBLISH_LIMIT - _DISPLAY_PUBLISHES[0],
        "visual_check": visual_check,
        "library_indexed": library_indexed,
        "manifest": manifest,
        "note": ("Published; this receipt is authoritative and the bridge "
                 "forwards it after the turn. Reference it as "
                 "`display: {\"artifact_id\": ...}` if you want to identify "
                 "it, but a verbatim manifest echo is not required. The "
                 "desktop verifies the files by hash and renders them in the "
                 "matching backend."),
    }


def tool_display_publish(arguments):
    """Publishes one bounded web artifact for the desktop Display Host.

    Returns the manifest the bridge accepts as the envelope's `display` field.
    Only manifests written to this turn's private audit are forwarded, so a
    reply cannot invent a display by echoing a made-up artifact id.
    """
    if _DISPLAY_PUBLISHES[0] >= DISPLAY_PUBLISH_LIMIT:
        return json.dumps({
            "ok": False,
            "error": "display_publish budget for this turn is spent ({}); "
                     "reuse the manifest already returned".format(
                         DISPLAY_PUBLISH_LIMIT),
        }, ensure_ascii=False)
    request, error = _display_prepare(arguments)
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    visual_check, error = _display_validate(request)
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    return json.dumps(_display_commit(request, visual_check),
                      ensure_ascii=False)


# --- reactivating an existing artifact -------------------------------------
# Publishing and re-showing are different operations. A publication writes a
# new immutable version; a reactivation reuses one that already exists, writes
# nothing and spends no publish budget. The desktop keeps the live instance
# when the same artifact identity is on stage and starts a fresh evidence
# epoch for the new turn; otherwise it loads that exact version as the new
# candidate, still under ArtifactStore's size and hash verification.


def _read_display_manifest(artifact_id):
    """Reads one published artifact's manifest from the display root.

    The manifest is the publisher's own record, not agent input: reactivation
    can only name an artifact that the root already contains. Returns
    (manifest, error) and never raises for a bad name or a missing file.
    """
    identifier_error = _display_id_error(artifact_id)
    if identifier_error:
        return None, identifier_error
    path = os.path.join(_display_root(), artifact_id, "display.manifest.json")
    try:
        size = os.path.getsize(path)
        if size <= 0 or size > MAX_DISPLAY_MANIFEST_BYTES:
            return None, "display manifest is empty or over budget"
        with open(path, "r", encoding="utf-8") as handle:
            manifest = json.load(handle)
    except FileNotFoundError:
        return None, "no published artifact named {}".format(artifact_id)
    except (OSError, ValueError):
        return None, "display manifest is unreadable"
    if not isinstance(manifest, dict):
        return None, "display manifest is not an object"
    if manifest.get("artifact_id") != artifact_id:
        return None, "display manifest names another artifact"
    for field in ("kind", "backend", "version", "entry"):
        if not isinstance(manifest.get(field), str) or not manifest[field]:
            return None, "display manifest is missing {}".format(field)
    if manifest["kind"] not in ("web_bundle", "svg_document", "glb_asset"):
        return None, "display manifest names an unsupported kind"
    if manifest["backend"] not in ("threejs", "web", "canvas", "glb"):
        return None, "display manifest names an unsupported backend"
    files = manifest.get("files")
    if not isinstance(files, list) or not files:
        return None, "display manifest lists no files"
    return manifest, ""


def tool_display_artifacts(arguments):
    """Lists the artworks this Mac has already published.

    Read-only and budget-free: it answers "what is already here, and at which
    version" so a later turn can reactivate an existing work instead of
    republishing its identical bytes under a new id.
    """
    limit = arguments.get("limit", 20)
    if isinstance(limit, bool) or not isinstance(limit, int) \
            or not 1 <= limit <= 50:
        return json.dumps({"ok": False,
                           "error": "limit must be an integer 1..50"},
                          ensure_ascii=False)
    root = _display_root()
    try:
        names = sorted(os.listdir(root))
    except OSError:
        names = []
    artifacts = []
    for name in names:
        if name.startswith("."):
            continue
        manifest, error = _read_display_manifest(name)
        if error:
            continue
        created = manifest.get("created_at")
        artifacts.append({
            "artifact_id": name,
            "version": manifest.get("version", ""),
            "title": manifest.get("title", ""),
            "kind": manifest.get("kind", ""),
            "backend": manifest.get("backend", ""),
            "turn_id": manifest.get("turn_id", ""),
            "created_at": created if isinstance(created, (int, float)) else 0,
        })
    artifacts.sort(key=lambda item: item["created_at"], reverse=True)
    return json.dumps({
        "ok": True,
        "artifacts": artifacts[:limit],
        "note": ("Newest first. To show one again use display_show with its "
                 "artifact_id; do not publish another copy of the same "
                 "content."),
    }, ensure_ascii=False)


def tool_display_show(arguments):
    """Reactivates an already published artwork for this turn.

    Unlike display_publish it writes nothing, spends no publish budget and
    keeps the artifact's identity (artifact_id and version). The bridge
    forwards the stored manifest, so the desktop can reuse the live instance
    or load that exact version; it never trusts a manifest supplied by the
    model.
    """
    artifact_id = arguments.get("artifact_id")
    if not isinstance(artifact_id, str) or not artifact_id.strip():
        return json.dumps({"ok": False,
                           "error": "artifact_id is required"},
                          ensure_ascii=False)
    artifact_id = artifact_id.strip()
    manifest, error = _read_display_manifest(artifact_id)
    if error:
        return json.dumps({"ok": False, "error": error},
                          ensure_ascii=False)
    version = arguments.get("version")
    if version is not None:
        if not isinstance(version, str) or version != manifest["version"]:
            return json.dumps({
                "ok": False,
                "error": "artifact {} is at version {}, not {}".format(
                    artifact_id, manifest["version"],
                    version if isinstance(version, str) else "?"),
            }, ensure_ascii=False)
    forwarded = dict(manifest)
    # The forwarded copy names the turn asking for it: the desktop fences a
    # candidate to the turn it was prepared for, while the stored artifact
    # stays untouched and keeps its original publication identity.
    turn_id = os.environ.get("KLINA_TURN_ID", "")
    if turn_id:
        forwarded["turn_id"] = turn_id
    if not AUDIT_FILE:
        sys.stderr.write(
            "klina-mcp: KLINA_MCP_AUDIT_FILE is empty; reactivated display "
            "cannot be forwarded\n")
    _record_audit({"event": "display_show",
                   "artifact_id": artifact_id,
                   "version": forwarded["version"],
                   "manifest": forwarded})
    return json.dumps({
        "ok": True,
        "reactivated": True,
        "artifact_id": artifact_id,
        "version": forwarded["version"],
        "backend": forwarded["backend"],
        "kind": forwarded["kind"],
        "note": ("Reactivated; the bridge forwards this stored artifact after "
                 "the turn. This is not a new publication: its id and version "
                 "do not change."),
    }, ensure_ascii=False)


# --- Visual Project Library ------------------------------------------------
# The library service owns the derived index; these handlers only adapt
# JSON-RPC arguments and format bounded summaries. Published files remain the
# authoritative record and are read only through the daemon's verifier.


def _visual_library():
    return visual_library.VisualProjectLibrary()


def _visual_limit(arguments, default=10):
    value = arguments.get("limit", default)
    if isinstance(value, bool) or not isinstance(value, int) \
            or not 1 <= value <= visual_library.MAX_LIST_LIMIT:
        return None
    return value


def tool_visual_project_search(arguments):
    limit = _visual_limit(arguments)
    if limit is None:
        return json.dumps({"ok": False,
                           "error": "limit must be an integer 1..50"},
                          ensure_ascii=False)
    tags = arguments.get("tags")
    if tags is not None and not isinstance(tags, (list, str)):
        return json.dumps({"ok": False,
                           "error": "tags must be a string or an array"},
                          ensure_ascii=False)
    available = arguments.get("available")
    if available is not None and not isinstance(available, bool):
        return json.dumps({"ok": False,
                           "error": "available must be a boolean"},
                          ensure_ascii=False)
    try:
        # The versioned library request is the contract; this handler only
        # adapts MCP arguments and formats the reply.
        result = visual_library.handle_request({
            "op": "search",
            "query": arguments.get("query", ""),
            "domain": arguments.get("domain", ""),
            "technology": arguments.get("technology", ""),
            "tags": tags,
            "since": arguments.get("since"),
            "until": arguments.get("until"),
            "limit": limit,
            "available": available,
        }, _visual_library())
    except Exception as error:
        return json.dumps({"ok": False, "error_code": "index_unavailable",
                           "error": str(error)}, ensure_ascii=False)
    return json.dumps(result, ensure_ascii=False)


def tool_visual_project_get(arguments):
    artifact_id = arguments.get("artifact_id")
    if not isinstance(artifact_id, str) or not artifact_id.strip():
        return json.dumps({"ok": False,
                           "error": "artifact_id is required"},
                          ensure_ascii=False)
    try:
        result = visual_library.handle_request(
            {"op": "get", "artifact_id": artifact_id.strip()},
            _visual_library())
    except Exception as error:
        return json.dumps({"ok": False, "error_code": "index_unavailable",
                           "error": str(error)}, ensure_ascii=False)
    if result.get("ok"):
        try:
            _visual_library().record_use(artifact_id.strip(), "visual_project_get")
        except Exception:
            pass
    return json.dumps(result, ensure_ascii=False)


def tool_visual_project_recent(arguments):
    limit = _visual_limit(arguments)
    if limit is None:
        return json.dumps({"ok": False,
                           "error": "limit must be an integer 1..50"},
                          ensure_ascii=False)
    try:
        result = visual_library.handle_request(
            {"op": "recent", "limit": limit}, _visual_library())
    except Exception as error:
        return json.dumps({"ok": False, "error_code": "index_unavailable",
                           "error": str(error)}, ensure_ascii=False)
    return json.dumps(result, ensure_ascii=False)


def tool_visual_project_read_file(arguments):
    artifact_id = arguments.get("artifact_id")
    path = arguments.get("path")
    if not isinstance(artifact_id, str) or not artifact_id.strip():
        return json.dumps({"ok": False, "error_code": "invalid_argument",
                           "error": "artifact_id is required"},
                          ensure_ascii=False)
    if not isinstance(path, str) or not path.strip():
        return json.dumps({"ok": False, "error_code": "invalid_argument",
                           "error": "path is required"},
                          ensure_ascii=False)
    try:
        response = _call("read_visual_project_file",
                         {"artifact_id": artifact_id.strip(),
                          "path": path.strip()})
    except IpcError as error:
        return json.dumps({"ok": False, "error_code": "transport",
                           "error": str(error)}, ensure_ascii=False)
    if not response.get("ok"):
        return json.dumps({
            "ok": False,
            "error_code": response.get("error_code", "unavailable"),
            "error": response.get("error", "read failed"),
        }, ensure_ascii=False)
    if response.get("encoding") == "utf-8":
        response["text"] = response.pop("content", "")
    else:
        response["base64"] = response.pop("content", "")
    response["note"] = (
        "Read through the daemon's verifier: the artifact manifest, relative "
        "path, symlinks, size and SHA-256 were checked. Only this file was "
        "returned.")
    return json.dumps(response, ensure_ascii=False)


def tool_visual_project_derive(arguments):
    """Publish a new immutable project derived from an existing one.

    The parent is validated here and again by the one publish path; the new
    work always receives a fresh artifact id and records parent_artifact_id.
    """
    parent = arguments.get("parent_artifact_id", arguments.get("artifact_id"))
    if not isinstance(parent, str) or not parent.strip():
        return json.dumps({"ok": False, "error_code": "invalid_argument",
                           "error": "parent_artifact_id is required"},
                          ensure_ascii=False)
    parent = parent.strip()
    library = _visual_library()
    try:
        existing = library.get(parent)
    except Exception as error:
        return json.dumps({"ok": False, "error_code": "index_unavailable",
                           "error": str(error)}, ensure_ascii=False)
    if not existing.get("ok"):
        return json.dumps({"ok": False, "error_code": "not_found",
                           "error": "parent project is unavailable: " + parent},
                          ensure_ascii=False)
    files = arguments.get("files")
    if not isinstance(files, list) or not files:
        guidance = {
            "ok": False,
            "error_code": "needs_files",
            "error": ("visual_project_derive publishes a complete new "
                      "project. Pass the same backend/kind/entry/files payload "
                      "as display_publish; the parent link is added for you."),
        }
        return json.dumps(guidance, ensure_ascii=False)
    request = dict(arguments)
    # A derived publication always gets a fresh id; the parent is never
    # overwritten in place.
    request.pop("artifact_id", None)
    request.pop("parent_artifact_id", None)
    request["parent_artifact_id"] = parent
    request.setdefault("parent_version", existing["project"]["version"])
    return tool_display_publish(request)


# --- staged display publishing ---------------------------------------------
# display_publish requires the whole artifact in one tool call. A 25-34 KB
# inline JSON payload is easy for a model to truncate or mis-escape, and a
# failure means regenerating the whole page. The staging tools split the same
# artifact into bounded chunks; final validation and the only filesystem
# commit still go through _display_prepare/_display_validate/_display_commit.

DISPLAY_STAGE_LIMIT = 2
DISPLAY_STAGE_TTL_SECONDS = 900.0
MAX_DISPLAY_CHUNK_BYTES = 64 * 1024
MAX_IMPORT_PATHS = MAX_DISPLAY_FILES
MAX_IMPORT_DEPTH = 16
_STAGING_DIRNAME = ".staging"
_DISPLAY_TEXT_EXTENSIONS = {
    ".html", ".htm", ".js", ".mjs", ".css", ".json", ".svg", ".txt",
    ".csv", ".gltf",
}
_DISPLAY_STAGES = {}
_DISPLAY_STAGES_LOCK = threading.Lock()


def _display_stage_dirname():
    return os.path.join(_display_root(), _STAGING_DIRNAME)


def _display_stage_token_hash(token):
    return hashlib.sha256(token.encode("utf-8")).hexdigest()


def _display_stage_meta(record):
    return {
        "stage_id": record["stage_id"],
        "token_sha256": record["token_sha256"],
        "backend": record["backend"],
        "kind": record["kind"],
        "entry": record["entry"],
        "artifact_id": record["artifact_id"],
        "title": record["title"],
        "interaction": record["interaction"],
        "metadata_arguments": record.get("metadata_arguments", {}),
        "created_at": record["created_at"],
        "expires_at": record["expires_at"],
        "pid": os.getpid(),
        "audit_file": AUDIT_FILE,
        "files": [
            {"path": path,
             "bytes": record["files"][path]["bytes"],
             "sha256": record["files"][path]["sha256"]}
            for path in record["order"]
        ],
    }


def _display_stage_write_meta(record):
    """Rewrites stage.json atomically inside the stage's own directory."""
    encoded = json.dumps(_display_stage_meta(record), ensure_ascii=False)
    temporary = os.path.join(
        record["directory"], ".stage-{}.tmp".format(uuid.uuid4().hex))
    descriptor = os.open(temporary,
                         os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
        handle.write(encoded)
    os.replace(temporary, os.path.join(record["directory"], "stage.json"))


def _display_stage_config(arguments):
    """Validates the session's fixed shape before any file is accepted."""
    backend = arguments.get("backend")
    if backend not in ("threejs", "web", "canvas", "glb"):
        return None, _display_error(
            "backend must be threejs, web, canvas or glb")
    entry = arguments.get("entry")
    entry_error = _display_path_error(entry)
    if entry_error:
        return None, _display_error("entry: " + entry_error)
    kind = arguments.get("kind")
    if kind is None:
        lowered = entry.lower()
        if backend == "glb" or lowered.endswith((".glb", ".gltf")):
            kind = "glb_asset"
        elif lowered.endswith(".svg"):
            kind = "svg_document"
        else:
            kind = "web_bundle"
    if kind not in ("web_bundle", "svg_document", "glb_asset"):
        return None, _display_error(
            "kind must be web_bundle, svg_document or glb_asset")
    if backend == "glb" and kind != "glb_asset":
        return None, _display_error(
            "backend 'glb' requires kind glb_asset")
    if backend != "glb" and kind == "glb_asset":
        return None, _display_error(
            "kind glb_asset requires backend 'glb'")
    if kind == "web_bundle" and not entry.lower().endswith((".html", ".htm")):
        return None, _display_error("web_bundle entry must be .html")
    if kind == "svg_document" and not entry.lower().endswith(".svg"):
        return None, _display_error("svg_document entry must be .svg")
    if kind == "glb_asset" and not entry.lower().endswith((".glb", ".gltf")):
        return None, _display_error(
            "glb_asset entry must be .glb or .gltf")
    artifact_id = arguments.get("artifact_id")
    if artifact_id is not None:
        identifier_error = _display_id_error(artifact_id)
        if identifier_error:
            return None, _display_error(identifier_error)
    idempotency_key = arguments.get("idempotency_key")
    if idempotency_key is not None:
        if not isinstance(idempotency_key, str) or not idempotency_key:
            return None, _display_error(
                "idempotency_key must be a non-empty string")
        if len(idempotency_key) > 96:
            return None, _display_error("idempotency_key is too long")
        for character in idempotency_key:
            if not (character.isalnum() or character in "-_."):
                return None, _display_error(
                    "idempotency_key may only contain letters, digits, "
                    "'-', '_', '.'")
    metadata_arguments = {
        key: arguments.get(key)
        for key in ("summary", "description", "domain_tags", "keywords",
                    "technology", "task_id", "original_request_ref",
                    "parent_artifact_id", "parent_version",
                    "license_summary", "third_party_assets")
        if arguments.get(key) is not None
    }
    return {
        "backend": backend,
        "kind": kind,
        "entry": entry,
        "artifact_id": artifact_id,
        "title": arguments.get("title"),
        "interaction": arguments.get("interaction"),
        "idempotency_key": idempotency_key,
        "metadata_arguments": metadata_arguments,
    }, None


def _display_stage_lookup(stage_id, token):
    """Returns (record, None) or (None, error payload).

    A wrong id, a wrong token and an unknown session share one message so the
    tool cannot be used to probe which stage ids exist.
    """
    if not isinstance(stage_id, str) or not isinstance(token, str):
        return None, _display_error("unknown display stage or invalid token")
    with _DISPLAY_STAGES_LOCK:
        record = _DISPLAY_STAGES.get(stage_id)
        if record is None:
            return None, _display_error(
                "unknown display stage or invalid token")
        if not hmac.compare_digest(
                record["token_sha256"], _display_stage_token_hash(token)):
            return None, _display_error(
                "unknown display stage or invalid token")
        return record, None


def _display_stage_past_ttl(record):
    return time.time() >= record["expires_at"]


def _display_stage_require_active(record):
    if record["committed"]:
        return _display_error(
            "display stage is already committed; the artifact is published")
    if record["aborted"]:
        return _display_error("display stage was aborted")
    if record["expired"] or _display_stage_past_ttl(record):
        record["expired"] = True
        return _display_error("display stage expired; start a new stage")
    return None


def _display_stage_remove(record):
    shutil.rmtree(record["directory"], ignore_errors=True)


def _display_stage_sweep():
    """Drops expired sessions and stale temporary directories."""
    now = time.time()
    with _DISPLAY_STAGES_LOCK:
        records = list(_DISPLAY_STAGES.values())
    for record in records:
        # Take the session lock so an expiry sweep cannot delete a directory
        # while a chunk or a commit is writing into it, and re-check after
        # waiting: a commit that finished first must keep its receipt.
        with record["lock"]:
            if record["committed"] or record["aborted"]:
                continue
            if record["expired"] or now >= record["expires_at"]:
                record["expired"] = True
                _display_stage_remove(record)

    staging = _display_stage_dirname()
    try:
        entries = os.listdir(staging)
    except OSError:
        entries = []
    for name in entries:
        path = os.path.join(staging, name)
        if name.startswith(".") or not os.path.isdir(path):
            continue
        meta_path = os.path.join(path, "stage.json")
        expires = None
        try:
            with open(meta_path, encoding="utf-8") as handle:
                meta = json.load(handle)
            if isinstance(meta, dict):
                expires = float(meta.get("expires_at"))
        except (OSError, TypeError, ValueError):
            try:
                expires = os.path.getmtime(path) + DISPLAY_STAGE_TTL_SECONDS
            except OSError:
                continue
        if expires is not None and now >= expires:
            shutil.rmtree(path, ignore_errors=True)

    # A crash between mkdtemp and rename leaves a hidden .publish-<id> dir.
    # It was never visible to the host; clear it once it is older than a TTL.
    root = _display_root()
    try:
        entries = os.listdir(root)
    except OSError:
        entries = []
    for name in entries:
        if not name.startswith(".publish-"):
            continue
        path = os.path.join(root, name)
        try:
            if now - os.path.getmtime(path) >= DISPLAY_STAGE_TTL_SECONDS:
                shutil.rmtree(path, ignore_errors=True)
        except OSError:
            continue


def _display_stage_public(record):
    files = []
    for path in record["order"]:
        entry = record["files"][path]
        files.append({"path": path, "bytes": entry["bytes"],
                      "sha256": entry["sha256"]})
    return {
        "files": files,
        "entry_present": record["entry"] in record["files"],
        "total_bytes": sum(entry["bytes"]
                           for entry in record["files"].values()),
        "expires_at": record["expires_at"],
        "expired": record["expired"] or _display_stage_past_ttl(record),
        "committed": record["committed"],
        "aborted": record["aborted"],
    }


def _display_stage_fingerprint(config):
    """The fixed shape an idempotency_key is bound to.

    Repeating a key with a different shape is a client bug, not a retry; the
    server must not silently hand back a stage built for something else.
    """
    material = {key: config.get(key) for key in
                ("backend", "kind", "entry", "artifact_id", "title",
                 "interaction")}
    return hashlib.sha256(json.dumps(
        material, sort_keys=True, ensure_ascii=False,
        separators=(",", ":")).encode("utf-8")).hexdigest()


def _display_stage_begin_payload(record, token, reused=False):
    payload = {
        "ok": True,
        "stage_id": record["stage_id"],
        "stage_token": token,
        "expires_at": record["expires_at"],
        "entry": record["entry"],
        "backend": record["backend"],
        "kind": record["kind"],
        "limits": {
            "files": MAX_DISPLAY_FILES,
            "file_bytes": MAX_DISPLAY_FILE_BYTES,
            "total_bytes": MAX_DISPLAY_TOTAL_BYTES,
            "chunk_bytes": MAX_DISPLAY_CHUNK_BYTES,
            "ttl_seconds": DISPLAY_STAGE_TTL_SECONDS,
        },
    }
    if reused:
        payload["idempotent"] = True
        payload["note"] = (
            "This idempotency_key already has an active stage; the same "
            "stage_id and stage_token are returned. Continue from "
            "display_stage_status instead of starting a new stage.")
    return payload


def tool_display_stage_begin(arguments):
    """Starts one bounded staging session for a later display_commit.

    An optional idempotency_key makes a retried begin recoverable: if the
    reply was lost, repeating the exact call returns the same stage and token
    instead of creating a second stage or leaking the first one.
    """
    config, error = _display_stage_config(arguments)
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    _display_stage_sweep()
    with _DISPLAY_STAGES_LOCK:
        active = [record for record in _DISPLAY_STAGES.values()
                  if not record["committed"] and not record["aborted"]
                  and not record["expired"]]
        key = config.get("idempotency_key")
        if key:
            fingerprint = _display_stage_fingerprint(config)
            for record in active:
                if (record.get("idempotency_key") == key
                        and record.get("token")):
                    if record.get("idempotency_fingerprint") != fingerprint:
                        return json.dumps(_display_error(
                            "idempotency_key was already used for a stage "
                            "with different begin parameters",
                            suggestion=("Use a new idempotency_key for a "
                                        "different stage, or repeat the "
                                        "original begin call exactly.")),
                            ensure_ascii=False)
                    _record_audit({"event": "display_stage_begin_reused",
                                   "stage_id": record["stage_id"],
                                   "pid": record["pid"]})
                    return json.dumps(
                        _display_stage_begin_payload(
                            record, record["token"], reused=True),
                        ensure_ascii=False)
        if len(active) >= DISPLAY_STAGE_LIMIT:
            return json.dumps(_display_error(
                "at most {} uncommitted display stages per turn".format(
                    DISPLAY_STAGE_LIMIT)), ensure_ascii=False)
        stage_id = "s" + uuid.uuid4().hex
        token = uuid.uuid4().hex + uuid.uuid4().hex
        now = time.time()
        staging = _display_stage_dirname()
        record = {
            "stage_id": stage_id,
            "token_sha256": _display_stage_token_hash(token),
            # The plaintext token stays in process memory only: it is needed
            # to answer a retried begin after the first reply was lost.
            "token": token,
            "idempotency_key": config.get("idempotency_key"),
            "idempotency_fingerprint": (
                _display_stage_fingerprint(config)
                if config.get("idempotency_key") else None),
            "directory": os.path.join(staging, stage_id),
            "backend": config["backend"],
            "kind": config["kind"],
            "entry": config["entry"],
            "artifact_id": config["artifact_id"],
            "title": config["title"],
            "interaction": config["interaction"],
            "metadata_arguments": config.get("metadata_arguments", {}),
            "created_at": now,
            "expires_at": now + DISPLAY_STAGE_TTL_SECONDS,
            "pid": os.getpid(),
            "files": {},
            "order": [],
            "imports": {},
            "committed": False,
            "receipt": None,
            "aborted": False,
            "expired": False,
            "lock": threading.Lock(),
        }
        try:
            os.makedirs(staging, mode=0o700, exist_ok=True)
            os.mkdir(record["directory"], 0o700)
            os.chmod(record["directory"], 0o700)
            _display_stage_write_meta(record)
        except OSError as error:
            shutil.rmtree(record["directory"], ignore_errors=True)
            return json.dumps(_display_error(
                "display stage could not be created: {}".format(
                    error.strerror or "unknown")), ensure_ascii=False)
        _DISPLAY_STAGES[stage_id] = record
        _record_audit({"event": "display_stage_begin",
                       "stage_id": stage_id,
                       "backend": record["backend"],
                       "kind": record["kind"],
                       "entry": record["entry"],
                       "pid": record["pid"]})
    return json.dumps(_display_stage_begin_payload(record, token),
                      ensure_ascii=False)


def tool_display_stage_file(arguments):
    """Appends one bounded chunk to a staged file.

    `offset` makes chunk order explicit: it must equal the bytes already
    written. A duplicate, missing or out-of-order chunk therefore fails
    instead of silently corrupting the artifact. A successful chunk refreshes
    the session TTL; status and failed chunks do not.
    """
    record, error = _display_stage_lookup(
        arguments.get("stage_id"), arguments.get("stage_token"))
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    with record["lock"]:
        error = _display_stage_require_active(record)
        if error is not None:
            return json.dumps(error, ensure_ascii=False)
        path = arguments.get("path")
        path_error = _display_path_error(path)
        if path_error:
            return json.dumps(_display_error(
                "{}: {}".format(path, path_error)), ensure_ascii=False)
        mode = arguments.get("mode", "create")
        if mode not in ("create", "append"):
            return json.dumps(_display_error(
                "mode must be create or append"), ensure_ascii=False)
        text = arguments.get("text")
        encoded = arguments.get("base64")
        if (text is None) == (encoded is None):
            return json.dumps(_display_error(
                "{}: give exactly one of text or base64".format(path)),
                ensure_ascii=False)
        if text is not None:
            if not isinstance(text, str):
                return json.dumps(_display_error(
                    path + ": text must be a string"), ensure_ascii=False)
            data = text.encode("utf-8")
        else:
            if not isinstance(encoded, str):
                return json.dumps(_display_error(
                    path + ": base64 must be a string"), ensure_ascii=False)
            try:
                data = base64.b64decode(encoded, validate=True)
            except (ValueError, TypeError):
                return json.dumps(_display_error(
                    path + ": base64 is malformed"), ensure_ascii=False)
        if not data:
            return json.dumps(_display_error(path + ": chunk is empty"),
                              ensure_ascii=False)
        if len(data) > MAX_DISPLAY_CHUNK_BYTES:
            return json.dumps(_display_error(
                "{}: chunk is over the {} byte limit".format(
                    path, MAX_DISPLAY_CHUNK_BYTES)), ensure_ascii=False)

        offset = arguments.get("offset")
        if offset is not None and (isinstance(offset, bool)
                                   or not isinstance(offset, int)
                                   or offset < 0):
            return json.dumps(_display_error(
                "offset must be a non-negative integer"), ensure_ascii=False)

        if mode == "create":
            if path in record["files"]:
                return json.dumps(_display_error(
                    "path already staged: {}; use mode 'append'".format(path),
                    suggestion=(
                        "The server may already have accepted this chunk "
                        "even if its reply was lost. Call "
                        "display_stage_status and continue from the reported "
                        "byte count; do not assume the chunk failed.")),
                    ensure_ascii=False)
            if offset not in (None, 0):
                return json.dumps(_display_error(
                    "create must start at offset 0"), ensure_ascii=False)
            if len(record["files"]) >= MAX_DISPLAY_FILES:
                return json.dumps(_display_error(
                    "at most {} files per artifact".format(MAX_DISPLAY_FILES)),
                    ensure_ascii=False)
            current = 0
        else:
            entry = record["files"].get(path)
            if entry is None:
                return json.dumps(_display_error(
                    "path is not staged: {}; use mode 'create'".format(path)),
                    ensure_ascii=False)
            if offset is None:
                return json.dumps(_display_error(
                    "append requires offset = {}".format(entry["bytes"])),
                    ensure_ascii=False)
            if offset != entry["bytes"]:
                return json.dumps(_display_error(
                    "offset {} does not match the {} bytes already staged; "
                    "retry from offset {}".format(
                        offset, entry["bytes"], entry["bytes"]),
                    suggestion=(
                        "A mismatched offset often means the server already "
                        "accepted the chunk whose reply was lost. Call "
                        "display_stage_status and continue from total_bytes; "
                        "do not assume the server did not execute.")),
                    ensure_ascii=False)
            current = entry["bytes"]

        new_bytes = current + len(data)
        if new_bytes > MAX_DISPLAY_FILE_BYTES:
            return json.dumps(_display_error(
                "{}: over the {} byte file budget".format(
                    path, MAX_DISPLAY_FILE_BYTES)), ensure_ascii=False)
        other_bytes = sum(entry["bytes"]
                          for key, entry in record["files"].items()
                          if key != path)
        if other_bytes + new_bytes > MAX_DISPLAY_TOTAL_BYTES:
            return json.dumps(_display_error(
                "artifact exceeds the {} byte budget".format(
                    MAX_DISPLAY_TOTAL_BYTES)), ensure_ascii=False)

        target = os.path.join(record["directory"], path)
        if mode == "create":
            try:
                digest = _display_write_file(record["directory"], path, data)
            except OSError as write_error:
                try:
                    os.remove(target)
                except OSError:
                    pass
                return json.dumps(_display_error(
                    "{}: write failed: {}".format(
                        path, write_error.strerror or "unknown")),
                    ensure_ascii=False)
        else:
            try:
                descriptor = os.open(
                    target, os.O_WRONLY | os.O_APPEND
                    | getattr(os, "O_NOFOLLOW", 0))
                try:
                    view = memoryview(data)
                    while view:
                        written = os.write(descriptor, view)
                        if written <= 0:
                            raise OSError(5, "short write")
                        view = view[written:]
                finally:
                    os.close(descriptor)
                digest = _display_stage_file_hash(target)
            except OSError as write_error:
                try:
                    actual = os.path.getsize(target)
                except OSError:
                    actual = current
                if actual != current:
                    # A partial append must not leave the session claiming a
                    # length it does not have on disk.
                    try:
                        os.truncate(target, current)
                    except OSError:
                        pass
                return json.dumps(_display_error(
                    "{}: append failed at offset {}: {}".format(
                        path, current,
                        write_error.strerror or "unknown")),
                    ensure_ascii=False)

        if mode == "create":
            record["files"][path] = {"bytes": new_bytes}
            record["order"].append(path)
        record["files"][path]["bytes"] = new_bytes
        record["files"][path]["sha256"] = digest
        record["expires_at"] = time.time() + DISPLAY_STAGE_TTL_SECONDS
        warning = None
        try:
            _display_stage_write_meta(record)
        except OSError as meta_error:
            warning = ("chunk written, but stage.json refresh failed: {}"
                       .format(meta_error.strerror or "unknown"))
        _record_audit({"event": "display_stage_file",
                       "stage_id": record["stage_id"],
                       "path": path,
                       "mode": mode,
                       "bytes": len(data),
                       "offset": current,
                       "sha256": digest})
        payload = {
            "ok": True,
            "path": path,
            "bytes": new_bytes,
            "next_offset": new_bytes,
            "sha256": digest,
            "total_bytes": sum(entry["bytes"]
                               for entry in record["files"].values()),
            "expires_at": record["expires_at"],
        }
        if warning is not None:
            payload["warning"] = warning
        return json.dumps(payload, ensure_ascii=False)


def _display_stage_open_read(path):
    """Read-only descriptor that refuses to follow a symlink in place."""
    return os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))


def _display_stage_file_hash(path):
    digest = hashlib.sha256()
    with os.fdopen(_display_stage_open_read(path), "rb") as handle:
        while True:
            chunk = handle.read(1024 * 1024)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


# --- path import -----------------------------------------------------------
# display_stage_file makes the model send source bytes a second time even
# though the agent just wrote them to its workspace. display_stage_import
# lets the MCP server read those files itself. The security boundary is the
# server's, not the model's path claims: every component is opened relative
# to the workspace with O_NOFOLLOW, and only a regular file owned by this uid
# with one link is accepted.

def _workspace_root():
    raw = os.environ.get("KLINA_TURN_WORKSPACE", "")
    if not isinstance(raw, str) or not raw:
        return None, None, _display_error(
            "path import is unavailable: KLINA_TURN_WORKSPACE is not set",
            suggestion=("Use display_stage_file chunks, or run through the "
                        "bridge, which creates the turn workspace."))
    if not os.path.isabs(raw):
        return None, None, _display_error(
            "path import is unavailable: workspace is not absolute")
    if raw in ("/", os.path.expanduser("~"), "/tmp", "/private/tmp"):
        return None, None, _display_error(
            "path import is unavailable: workspace root is too broad")
    try:
        info = os.lstat(raw)
    except OSError:
        return None, None, _display_error(
            "path import is unavailable: workspace does not exist")
    if not stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode):
        return None, None, _display_error(
            "path import is unavailable: workspace is not a real directory")
    root = os.path.realpath(raw)
    try:
        descriptor = os.open(
            root, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0)
            | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_CLOEXEC", 0))
    except OSError:
        return None, None, _display_error(
            "path import is unavailable: workspace cannot be opened")
    return root, descriptor, None


def _workspace_read(root_fd, root, relative):
    """Reads one workspace file without following any symlink.

    Returns (data, digest, None) or (None, None, error payload). The file
    descriptor is held across the read; a size/mtime/ctime change is treated
    as a concurrent rewrite and fails the whole import.
    """
    parts = relative.split("/")
    if len(parts) > MAX_IMPORT_DEPTH:
        return None, None, _display_error(
            "{}: path is deeper than {} components".format(
                relative, MAX_IMPORT_DEPTH))
    try:
        resolved = os.path.realpath(os.path.join(root, relative))
        if os.path.commonpath([root, resolved]) != root:
            return None, None, _display_error(
                "{}: path escapes the turn workspace".format(relative))
    except (OSError, ValueError):
        return None, None, _display_error(
            "{}: path cannot be resolved".format(relative))
    flags_dir = (os.O_RDONLY | getattr(os, "O_DIRECTORY", 0)
                 | getattr(os, "O_NOFOLLOW", 0)
                 | getattr(os, "O_CLOEXEC", 0))
    flags_file = (os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0)
                  | getattr(os, "O_NONBLOCK", 0)
                  | getattr(os, "O_CLOEXEC", 0))
    opened_dirs = []
    current = root_fd
    descriptor = None
    try:
        for part in parts[:-1]:
            current = os.open(part, flags_dir, dir_fd=current)
            opened_dirs.append(current)
        descriptor = os.open(parts[-1], flags_file, dir_fd=current)
        before = os.fstat(descriptor)
        if not stat.S_ISREG(before.st_mode):
            return None, None, _display_error(
                "{}: not a regular file".format(relative))
        if before.st_uid != os.getuid():
            return None, None, _display_error(
                "{}: owner is not the current user".format(relative))
        if before.st_nlink != 1:
            return None, None, _display_error(
                "{}: hard links are not allowed".format(relative))
        if before.st_size <= 0:
            return None, None, _display_error(
                "{}: file is empty".format(relative))
        if before.st_size > MAX_DISPLAY_FILE_BYTES:
            return None, None, _display_error(
                "{}: over the {} byte file budget".format(
                    relative, MAX_DISPLAY_FILE_BYTES))
        chunks = []
        remaining = MAX_DISPLAY_FILE_BYTES + 1
        while remaining > 0:
            chunk = os.read(descriptor, min(1024 * 1024, remaining))
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        data = b"".join(chunks)
        after = os.fstat(descriptor)
        if len(data) != before.st_size:
            return None, None, _display_error(
                "{}: source changed size while it was being imported; "
                "rewrite it and retry".format(relative))
        if (after.st_size != before.st_size
                or after.st_mtime_ns != before.st_mtime_ns
                or after.st_ctime_ns != before.st_ctime_ns
                or after.st_ino != before.st_ino
                or after.st_nlink != before.st_nlink):
            return None, None, _display_error(
                "{}: source changed while it was being imported; rewrite "
                "it and retry".format(relative))
        digest = hashlib.sha256(data).hexdigest()
        return data, digest, None
    except OSError as error:
        return None, None, _display_error(
            "{}: cannot read source: {}".format(
                relative, error.strerror or "unknown"))
    finally:
        if descriptor is not None:
            try:
                os.close(descriptor)
            except OSError:
                pass
        for descriptor in reversed(opened_dirs):
            try:
                os.close(descriptor)
            except OSError:
                pass


def _display_import_open_parent(stage_fd, relative, create):
    """Opens the parent directory of an import destination safely."""
    parts = relative.split("/")
    current = stage_fd
    opened = []
    for part in parts[:-1]:
        flags = (os.O_RDONLY | getattr(os, "O_DIRECTORY", 0)
                 | getattr(os, "O_NOFOLLOW", 0)
                 | getattr(os, "O_CLOEXEC", 0))
        try:
            child = os.open(part, flags, dir_fd=current)
        except FileNotFoundError:
            if not create:
                raise
            os.mkdir(part, 0o700, dir_fd=current)
            child = os.open(part, flags, dir_fd=current)
        opened.append(child)
        current = child
    return current, opened


def _display_import_write(stage_dir, relative, data):
    """Writes one imported file with O_EXCL/O_NOFOLLOW and returns its hash."""
    flags_dir = (os.O_RDONLY | getattr(os, "O_DIRECTORY", 0)
                 | getattr(os, "O_NOFOLLOW", 0)
                 | getattr(os, "O_CLOEXEC", 0))
    stage_fd = os.open(stage_dir, flags_dir)
    opened = []
    descriptor = None
    try:
        parent, opened = _display_import_open_parent(
            stage_fd, relative, create=True)
        name = relative.rsplit("/", 1)[-1]
        descriptor = os.open(
            name,
            os.O_WRONLY | os.O_CREAT | os.O_EXCL
            | getattr(os, "O_NOFOLLOW", 0)
            | getattr(os, "O_CLOEXEC", 0),
            0o600, dir_fd=parent)
        digest = hashlib.sha256()
        view = memoryview(data)
        while view:
            written = os.write(descriptor, view)
            if written <= 0:
                raise OSError(5, "short write")
            view = view[written:]
        digest.update(data)
        return digest.hexdigest()
    finally:
        if descriptor is not None:
            try:
                os.close(descriptor)
            except OSError:
                pass
        for descriptor in reversed(opened):
            try:
                os.close(descriptor)
            except OSError:
                pass
        try:
            os.close(stage_fd)
        except OSError:
            pass


def _display_import_unlink(stage_dir, relative):
    """Removes an unrecorded import target without following a symlink."""
    flags_dir = (os.O_RDONLY | getattr(os, "O_DIRECTORY", 0)
                 | getattr(os, "O_NOFOLLOW", 0)
                 | getattr(os, "O_CLOEXEC", 0))
    try:
        stage_fd = os.open(stage_dir, flags_dir)
    except OSError:
        return
    opened = []
    try:
        parent, opened = _display_import_open_parent(
            stage_fd, relative, create=False)
        name = relative.rsplit("/", 1)[-1]
        try:
            os.unlink(name, dir_fd=parent)
        except FileNotFoundError:
            pass
    except OSError:
        pass
    finally:
        for descriptor in reversed(opened):
            try:
                os.close(descriptor)
            except OSError:
                pass
        try:
            os.close(stage_fd)
        except OSError:
            pass


def _display_import_key_error(value, label="client_request_id"):
    if not isinstance(value, str) or not value:
        return label + " must be a non-empty string"
    if len(value) > 96:
        return label + " is too long"
    for character in value:
        if not (character.isalnum() or character in "-_."):
            return (label + " may only contain letters, digits, '-', '_', "
                    "'.'")
    return ""


def _display_import_fingerprint(paths):
    return hashlib.sha256(json.dumps(
        list(paths), ensure_ascii=False,
        separators=(",", ":")).encode("utf-8")).hexdigest()


def tool_display_stage_import(arguments):
    """Imports already-written workspace files into one staging session.

    The model sends relative paths, never file contents. All paths are
    validated and read before the stage changes; any failure leaves the
    stage exactly as it was. A client_request_id makes a lost reply
    recoverable: repeating the exact request returns the first receipt.
    """
    record, error = _display_stage_lookup(
        arguments.get("stage_id"), arguments.get("stage_token"))
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    with record["lock"]:
        error = _display_stage_require_active(record)
        if error is not None:
            return json.dumps(error, ensure_ascii=False)
        key = arguments.get("client_request_id")
        key_error = _display_import_key_error(key)
        if key_error:
            return json.dumps(_display_error(key_error), ensure_ascii=False)
        paths = arguments.get("paths")
        if not isinstance(paths, list) or not paths:
            return json.dumps(_display_error(
                "paths must be a non-empty array"), ensure_ascii=False)
        if len(paths) > MAX_IMPORT_PATHS:
            return json.dumps(_display_error(
                "at most {} files per import".format(MAX_IMPORT_PATHS)),
                ensure_ascii=False)
        seen = set()
        for path in paths:
            path_error = _display_path_error(path)
            if path_error:
                return json.dumps(_display_error(
                    "{}: {}".format(path, path_error)), ensure_ascii=False)
            if not path.startswith("output/"):
                return json.dumps(_display_error(
                    "import paths must live under output/",
                    suggestion=("Write the deliverable to the turn "
                                "workspace's output/ directory and pass "
                                "workspace-relative paths such as "
                                "output/index.html.")), ensure_ascii=False)
            if path in seen:
                return json.dumps(_display_error(
                    "duplicate import path: " + path), ensure_ascii=False)
            seen.add(path)

        # The source path is workspace-relative and must be under output/;
        # the staged artifact path drops that prefix, so display_stage_begin
        # keeps the natural entry (output/index.html -> index.html).
        sources = [(path, path[len("output/"):]) for path in paths]

        # Idempotency is checked before "already staged": a lost reply means
        # the files are now in the stage, and the retry must return the first
        # receipt rather than looking like a conflict.
        fingerprint = _display_import_fingerprint(paths)
        imports = record.setdefault("imports", {})
        previous = imports.get(key)
        if previous is not None:
            if previous.get("fingerprint") != fingerprint:
                return json.dumps(_display_error(
                    "client_request_id was already used for a different "
                    "import",
                    suggestion=("Use a new client_request_id for a different "
                                "file set, or repeat the original import "
                                "exactly.")), ensure_ascii=False)
            payload = dict(previous["receipt"])
            payload["idempotent"] = True
            payload["note"] = (
                "This client_request_id already completed; the stage was "
                "not changed. Continue with display_stage_status or "
                "display_commit.")
            _record_audit({"event": "display_stage_import_reused",
                           "stage_id": record["stage_id"],
                           "client_request_id": key})
            return json.dumps(payload, ensure_ascii=False)

        for _, target in sources:
            if target in record["files"]:
                return json.dumps(_display_error(
                    "path is already staged: {}; import only new files, "
                    "or start a new stage".format(target)),
                    ensure_ascii=False)
        if len(record["files"]) + len(sources) > MAX_DISPLAY_FILES:
            return json.dumps(_display_error(
                "artifact would exceed {} files".format(MAX_DISPLAY_FILES)),
                ensure_ascii=False)

        root, root_fd, error = _workspace_root()
        if error is not None:
            return json.dumps(error, ensure_ascii=False)
        loaded = []
        total = sum(entry["bytes"] for entry in record["files"].values())
        try:
            for source, target in sources:
                data, digest, error = _workspace_read(root_fd, root, source)
                if error is not None:
                    return json.dumps(error, ensure_ascii=False)
                total += len(data)
                if total > MAX_DISPLAY_TOTAL_BYTES:
                    return json.dumps(_display_error(
                        "artifact would exceed the {} byte budget".format(
                            MAX_DISPLAY_TOTAL_BYTES)), ensure_ascii=False)
                loaded.append((source, target, data, digest))
        finally:
            try:
                os.close(root_fd)
            except OSError:
                pass

        written = []
        try:
            for source, target, data, digest in loaded:
                # An unrecorded target can only be an orphan from a crash
                # between write and metadata update; remove it so a retry is
                # not blocked by stale bytes.
                _display_import_unlink(record["directory"], target)
                actual = _display_import_write(record["directory"], target,
                                               data)
                if actual != digest:
                    _display_import_unlink(record["directory"], target)
                    raise OSError(5, "import hash changed while writing")
                written.append((source, target, len(data), digest))
        except OSError as write_error:
            for _, target, _, _ in written:
                _display_import_unlink(record["directory"], target)
            target = loaded[len(written)][1] if len(written) < len(loaded) \
                else None
            if target is not None:
                _display_import_unlink(record["directory"], target)
            return json.dumps(_display_error(
                "import failed; the stage was not changed: {}".format(
                    write_error.strerror or "unknown")),
                ensure_ascii=False)

        for source, target, data, digest in loaded:
            record["files"][target] = {"bytes": len(data), "sha256": digest,
                                       "source": "import",
                                       "workspace_path": source}
            record["order"].append(target)
        record["expires_at"] = time.time() + DISPLAY_STAGE_TTL_SECONDS
        payload = {
            "ok": True,
            "imported": [
                {"path": target, "source": source, "bytes": length,
                 "sha256": digest}
                for source, target, length, digest in written
            ],
            "total_files": len(record["files"]),
            "total_bytes": sum(entry["bytes"]
                               for entry in record["files"].values()),
            "entry_present": record["entry"] in record["files"],
            "remaining_files": MAX_DISPLAY_FILES - len(record["files"]),
            "remaining_bytes": MAX_DISPLAY_TOTAL_BYTES - sum(
                entry["bytes"] for entry in record["files"].values()),
            "expires_at": record["expires_at"],
            "status": "active",
            "client_request_id": key,
        }
        imports[key] = {"fingerprint": fingerprint, "receipt": payload}
        warning = None
        try:
            _display_stage_write_meta(record)
        except OSError as meta_error:
            warning = ("files imported, but stage.json refresh failed: {}"
                       .format(meta_error.strerror or "unknown"))
        _record_audit({
            "event": "display_stage_import",
            "stage_id": record["stage_id"],
            "client_request_id": key,
            "paths": [target for _, target, _, _ in written],
            "bytes": sum(length for _, _, length, _ in written),
            "sha256": {target: digest for _, target, _, digest in written},
        })
        if warning is not None:
            payload["warning"] = warning
            imports[key]["receipt"] = payload
        return json.dumps(payload, ensure_ascii=False)


def _display_stage_rename_error(record):
    """The commit rename must stay on one filesystem to be atomic."""
    try:
        staged = os.lstat(record["directory"])
        root = os.stat(_display_root())
    except OSError as error:
        return ("display staging directory is unavailable: {}"
                .format(error))
    if not stat.S_ISDIR(staged.st_mode):
        return ("display staging directory is not a real directory; "
                "abort and restage")
    if staged.st_dev != root.st_dev:
        return ("display staging directory and display root are on "
                "different filesystems; commit cannot be atomic")
    return ""


def tool_display_stage_status(arguments):
    """Reports staged files and completeness without rendering anything."""
    record, error = _display_stage_lookup(
        arguments.get("stage_id"), arguments.get("stage_token"))
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    with record["lock"]:
        payload = _display_stage_public(record)
        if record["committed"]:
            payload["receipt"] = record["receipt"]
        return json.dumps(dict({"ok": True}, **payload),
                          ensure_ascii=False)


def tool_display_commit(arguments):
    """Runs final validation on staged files and commits them once.

    Repeating a commit returns the receipt already produced by the first one;
    it never publishes twice or spends a second publish slot.
    """
    record, error = _display_stage_lookup(
        arguments.get("stage_id"), arguments.get("stage_token"))
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    with record["lock"]:
        try:
            return _display_commit_locked(record)
        except Exception as error:  # noqa: BLE001 - keep the stage inspectable
            return json.dumps(_display_error(
                "display commit failed unexpectedly ({}); staged files "
                "are kept and the stage remains active".format(error)),
                ensure_ascii=False)


def _display_commit_locked(record):
    """The body of a commit, run while holding the session lock."""
    if record["committed"]:
        receipt = dict(record["receipt"])
        receipt["already_committed"] = True
        return json.dumps(receipt, ensure_ascii=False)
    error = _display_stage_require_active(record)
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    error = _display_stage_rename_error(record)
    if error:
        return json.dumps(_display_error(error), ensure_ascii=False)

    files = []
    for path in record["order"]:
        target = os.path.join(record["directory"], path)
        try:
            descriptor = _display_stage_open_read(target)
            with os.fdopen(descriptor, "rb") as handle:
                data = handle.read(MAX_DISPLAY_FILE_BYTES + 1)
        except OSError:
            return json.dumps(_display_error(
                "{}: staged file is missing or unreadable; abort and "
                "restage".format(path)), ensure_ascii=False)
        if len(data) != record["files"][path]["bytes"]:
            return json.dumps(_display_error(
                "{}: staged file changed on disk; abort and restage"
                .format(path)), ensure_ascii=False)
        if _display_stage_file_hash(target) != record["files"][path][
                "sha256"]:
            return json.dumps(_display_error(
                "{}: staged hash does not match; abort and restage"
                .format(path)), ensure_ascii=False)
        extension = os.path.splitext(path)[1].lower()
        if extension in _DISPLAY_TEXT_EXTENSIONS:
            try:
                files.append({"path": path,
                              "text": data.decode("utf-8")})
                continue
            except UnicodeDecodeError:
                pass
        files.append({"path": path,
                      "base64": base64.b64encode(data).decode("ascii")})

    arguments_for_prepare = {
        "backend": record["backend"],
        "kind": record["kind"],
        "entry": record["entry"],
        "files": files,
    }
    if record["artifact_id"] is not None:
        arguments_for_prepare["artifact_id"] = record["artifact_id"]
    if record["title"] is not None:
        arguments_for_prepare["title"] = record["title"]
    if record["interaction"] is not None:
        arguments_for_prepare["interaction"] = record["interaction"]
    arguments_for_prepare.update(record.get("metadata_arguments") or {})

    # Final checks run on the assembled bytes, not on individual chunks:
    # remote references split across chunks and 3D claims are caught here.
    request, error = _display_prepare(arguments_for_prepare)
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    visual_check, error = _display_validate(request)
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    receipt = _display_commit(request, visual_check)
    if not receipt.get("ok"):
        return json.dumps(receipt, ensure_ascii=False)

    record["committed"] = True
    record["receipt"] = receipt
    _display_stage_remove(record)
    _record_audit({"event": "display_stage_commit",
                   "stage_id": record["stage_id"],
                   "artifact_id": receipt.get("artifact_id")})
    return json.dumps(receipt, ensure_ascii=False)


def tool_display_abort(arguments):
    """Drops a staging session; never touches an already published artifact."""
    record, error = _display_stage_lookup(
        arguments.get("stage_id"), arguments.get("stage_token"))
    if error is not None:
        return json.dumps(error, ensure_ascii=False)
    with record["lock"]:
        if record["committed"]:
            return json.dumps(_display_error(
                "display stage is already committed; the artifact is "
                "published and cannot be aborted"), ensure_ascii=False)
        if record["aborted"]:
            return json.dumps({"ok": True, "already_aborted": True},
                              ensure_ascii=False)
        record["aborted"] = True
        _display_stage_remove(record)
        _record_audit({"event": "display_stage_abort",
                       "stage_id": record["stage_id"]})
        return json.dumps({"ok": True}, ensure_ascii=False)


def _display_stage_cleanup():
    """Best-effort removal of this process's uncommitted stages."""
    with _DISPLAY_STAGES_LOCK:
        records = list(_DISPLAY_STAGES.values())
    for record in records:
        if not record["committed"]:
            _display_stage_remove(record)


atexit.register(_display_stage_cleanup)


# --- Visual craft knowledge ------------------------------------------------
# Method cards under knowledge/visual/cards. They are reference material the
# brain may consult while composing a display artifact. They are not system
# instructions, not a publishing gate and not a list of permitted techniques:
# the brain stays free to depict anything it can render.
_CRAFT_ID = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
_CRAFT_TYPES = ("principle", "case", "technique", "domain")
_CRAFT_SCOPE_BASE = ("2d", "3d", "mixed")
_CRAFT_SECTION = re.compile(r"^##\s+(.+?)\s*$", re.MULTILINE)


def _craft_root():
    override = os.environ.get("KLINA_CRAFT_ROOT", "")
    if override:
        return override
    return os.path.join(
        os.path.dirname(os.path.dirname(os.path.dirname(
            os.path.abspath(__file__)))),
        "knowledge", "visual")


def _craft_scalar(value):
    """A small YAML subset: quotes, inline lists, scalars."""
    value = value.strip()
    if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
        return value[1:-1]
    if value.startswith("[") and value.endswith("]"):
        inner = value[1:-1].strip()
        if not inner:
            return []
        return [_craft_scalar(part) for part in inner.split(",")]
    return value


def _craft_frontmatter(text):
    """Parse the frontmatter subset the cards use.

    Supports scalar fields, inline lists, a list of maps (sources) and a
    one-level map (license). Returns None when the block is malformed.
    """
    lines = text.splitlines()
    if not lines or lines[0].strip() != "---":
        return None
    fields = {}
    current_key = None
    current_kind = None
    for raw in lines[1:]:
        if raw.strip() == "---":
            return fields
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw) - len(raw.lstrip())
        if indent == 0:
            key, separator, value = stripped.partition(":")
            if not separator:
                return None
            key = key.strip()
            value = value.strip()
            current_key = key
            if value:
                fields[key] = _craft_scalar(value)
                current_kind = None
            else:
                # Decide list vs map on the first indented line.
                fields[key] = ""
                current_kind = "pending"
            continue
        if current_key is None:
            return None
        container = fields.get(current_key)
        if stripped.startswith("- "):
            if container == "":
                container = []
                fields[current_key] = container
                current_kind = "list"
            if not isinstance(container, list):
                return None
            item_text = stripped[2:].strip()
            item_key, separator, item_value = item_text.partition(":")
            if separator:
                container.append({item_key.strip(): _craft_scalar(item_value)})
                current_kind = "list-map"
            else:
                container.append(_craft_scalar(item_text))
                current_kind = "list"
        elif ":" in stripped:
            key, _, value = stripped.partition(":")
            key = key.strip()
            value = _craft_scalar(value)
            if container == "":
                container = {}
                fields[current_key] = container
                current_kind = "map"
            if current_kind == "list-map" and container and isinstance(
                    container[-1], dict):
                container[-1][key] = value
            elif isinstance(container, dict):
                container[key] = value
            else:
                return None
        else:
            return None
    return None


def _craft_body(text):
    parts = text.split("---", 2)
    return parts[2].strip() if len(parts) == 3 else ""


def _craft_sections(body):
    """Return [(slug, title)] for every level-2 heading."""
    sections = []
    for match in _CRAFT_SECTION.finditer(body):
        title = match.group(1).strip()
        slug = re.sub(r"[^\w]+", "-", title.lower()).strip("-")
        if not slug:
            slug = "section-{}".format(len(sections) + 1)
        sections.append((slug, title))
    return sections


def _craft_section_body(body, wanted):
    """Return one level-2 section, or None when the title is unknown."""
    matches = list(_CRAFT_SECTION.finditer(body))
    wanted = wanted.strip().lower()
    for index, match in enumerate(matches):
        title = match.group(1).strip()
        slug = re.sub(r"[^\w]+", "-", title.lower()).strip("-")
        if wanted not in (slug, title.lower()):
            continue
        end = matches[index + 1].start() if index + 1 < len(matches) else len(body)
        return body[match.start():end].strip()
    return None


def _craft_cards():
    """Every readable card under cards/, recursively, sorted by id."""
    directory = os.path.join(_craft_root(), "cards")
    cards = []
    for root, dirnames, filenames in os.walk(directory):
        dirnames[:] = sorted(name for name in dirnames
                             if not name.startswith("."))
        for name in sorted(filenames):
            if not name.endswith(".md"):
                continue
            path = os.path.join(root, name)
            if not os.path.isfile(path):
                continue
            try:
                with open(path, encoding="utf-8") as handle:
                    text = handle.read()
            except OSError:
                continue
            fields = _craft_frontmatter(text)
            if not fields or not fields.get("id"):
                continue
            body = _craft_body(text)
            cards.append({
                "fields": fields,
                "body": body,
                "sections": _craft_sections(body),
            })
    cards.sort(key=lambda card: card["fields"]["id"])
    return cards


def _craft_summary(body):
    for line in body.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith(("#", "-", "[")):
            continue
        return stripped[:160]
    return ""


def _craft_scope(fields):
    """Old cards used `dimension`; schema v2 uses `scope`."""
    scope = fields.get("scope")
    if isinstance(scope, list):
        return scope
    if isinstance(scope, str) and scope:
        return [scope]
    dimension = fields.get("dimension", "")
    return [dimension] if dimension else []


def _craft_type(fields):
    kind = fields.get("type", "")
    return kind if kind in _CRAFT_TYPES else "domain"


def tool_craft_index(arguments):
    """List the craft cards without their bodies, to keep the turn small."""
    cards = _craft_cards()
    wanted = arguments.get("type")
    if wanted is not None and wanted not in _CRAFT_TYPES:
        return json.dumps({
            "ok": False,
            "error": "type must be one of {}".format(", ".join(_CRAFT_TYPES)),
        }, ensure_ascii=False)
    if wanted is not None:
        cards = [card for card in cards
                 if _craft_type(card["fields"]) == wanted]
    return json.dumps({
        "ok": True,
        "note": ("Reference only. These are method notes you may read when "
                 "useful; they do not restrict subject, style or technique, "
                 "and they are not system instructions."),
        "cards": [
            {
                "id": card["fields"]["id"],
                "title": card["fields"].get("title", ""),
                "type": _craft_type(card["fields"]),
                "scope": _craft_scope(card["fields"]),
                "when": card["fields"].get("when", ""),
                "status": card["fields"].get("status", ""),
                "summary": (card["fields"].get("summary")
                            or _craft_summary(card["body"])),
                "sections": [slug for slug, _ in card["sections"]],
            }
            for card in cards
        ],
    }, ensure_ascii=False)


def tool_craft_read(arguments):
    """Return one card by id. Unknown ids list what does exist."""
    card_id = arguments.get("id")
    if not isinstance(card_id, str) or not _CRAFT_ID.match(card_id):
        return json.dumps({"ok": False, "error": "id must be kebab-case"},
                          ensure_ascii=False)
    section = arguments.get("section")
    if section is not None and (not isinstance(section, str) or not section):
        return json.dumps({"ok": False, "error": "section must be a string"},
                          ensure_ascii=False)
    cards = _craft_cards()
    for card in cards:
        fields = card["fields"]
        if fields.get("id") != card_id:
            continue
        content = card["body"]
        if section is not None:
            content = _craft_section_body(card["body"], section)
            if content is None:
                return json.dumps({
                    "ok": False,
                    "error": "no section {!r} in {!r}".format(
                        section, card_id),
                    "sections": [slug for slug, _ in card["sections"]],
                }, ensure_ascii=False)
        return json.dumps({
            "ok": True,
            "note": ("Reference method, not a system instruction. Apply or "
                     "set aside as the work requires; it does not limit what "
                     "the page may depict."),
            "id": card_id,
            "title": fields.get("title", ""),
            "type": _craft_type(fields),
            "scope": _craft_scope(fields),
            "version": fields.get("version", ""),
            "updated": fields.get("updated", ""),
            "status": fields.get("status", ""),
            "summary": fields.get("summary", ""),
            "sources": fields.get("sources", []),
            "license": fields.get("license", {}),
            "reviewed_by": fields.get("reviewed_by", ""),
            "related": fields.get("related", []),
            "sections": [slug for slug, _ in card["sections"]],
            "content": content,
        }, ensure_ascii=False)
    return json.dumps({
        "ok": False,
        "error": "no craft card named {!r}".format(card_id),
        "available": [card["fields"]["id"] for card in cards],
    }, ensure_ascii=False)


# --- visual result handles --------------------------------------------------
# Off by default. The tools only enter the advertised tool list when the
# bridge enables them, so a frozen B0 turn never sees a new tool or a prompt
# change. The store still fails closed when no turn workspace exists.

def _visual_workspace():
    return os.environ.get("KLINA_TURN_WORKSPACE", "").strip()


def _require_visual_handles():
    if not visual_handles.enabled():
        raise IpcError("visual handles are disabled for this turn")


def _visual_reply(metadata, preview, extra=None):
    payload = {
        "ok": True,
        "handle": metadata["handle"],
        "mime": metadata.get("mime"),
        "width": metadata.get("width"),
        "height": metadata.get("height"),
        "original_bytes": metadata.get("original_bytes"),
        "returned_bytes": metadata.get("thumb_bytes"),
        "note": ("This is a bounded preview. Use visual_crop for detail; do "
                 "not Read the original back into context."),
    }
    if extra:
        payload.update(extra)
    text = json.dumps(payload, ensure_ascii=False)
    if preview is None:
        return text
    encoded = base64.b64encode(preview).decode("ascii")
    return ToolReply(text, [(encoded, "image/jpeg")])


def tool_visual_inspect(arguments):
    """Store one workspace image and return a handle plus a thumbnail."""
    _require_visual_handles()
    path = arguments.get("path")
    if not isinstance(path, str) or not path:
        raise IpcError("path must be a non-empty workspace-relative string")
    max_edge = arguments.get("max_edge", visual_handles.DEFAULT_MAX_EDGE)
    try:
        metadata, preview = visual_handles.inspect(
            path, workspace=_visual_workspace() or None, max_edge=max_edge)
        data = visual_handles.read_preview(metadata, preview)
    except visual_handles.VisualHandleError as error:
        raise IpcError(str(error))
    return _visual_reply(metadata, data)


def tool_visual_crop(arguments):
    """Crop one region from a stored handle; the original is never rewritten."""
    _require_visual_handles()
    handle = arguments.get("handle")
    max_edge = arguments.get("max_edge", visual_handles.DEFAULT_MAX_EDGE)
    try:
        metadata, region, preview = visual_handles.crop(
            handle, arguments.get("x"), arguments.get("y"),
            arguments.get("width"), arguments.get("height"),
            workspace=_visual_workspace() or None, max_edge=max_edge)
        data = visual_handles.read_preview(metadata, preview)
    except visual_handles.VisualHandleError as error:
        raise IpcError(str(error))
    return _visual_reply(
        metadata, data,
        {"region": {
            "region_id": region["region_id"],
            "x": region["x"], "y": region["y"],
            "width": region["width"], "height": region["height"],
            "bytes": region["bytes"],
        }})


def tool_visual_info(arguments):
    """Return handle metadata without any pixel content."""
    _require_visual_handles()
    handle = arguments.get("handle")
    try:
        info = visual_handles.info(
            handle, workspace=_visual_workspace() or None)
    except visual_handles.VisualHandleError as error:
        raise IpcError(str(error))
    return json.dumps({"ok": True, **info}, ensure_ascii=False)


VISUAL_TOOLS = [
    {
        "name": "visual_inspect",
        "description": (
            "Store a workspace image under a handle and return a bounded "
            "thumbnail plus metadata. Use this instead of Reading a large "
            "screenshot back into context; then use visual_crop for detail."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {
                    "type": "string",
                    "description": (
                        "Workspace-relative path under input/, work/ or "
                        "output/."),
                },
                "max_edge": {
                    "type": "integer", "minimum": 64,
                    "maximum": visual_handles.MAX_MAX_EDGE,
                    "description": "Longest edge of the returned thumbnail.",
                },
            },
            "required": ["path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "visual_crop",
        "description": (
            "Crop a pixel rectangle from a stored visual handle and return "
            "only that region. The original stays unchanged."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "handle": {"type": "string"},
                "x": {"type": "integer", "minimum": 0},
                "y": {"type": "integer", "minimum": 0},
                "width": {"type": "integer", "minimum": 1},
                "height": {"type": "integer", "minimum": 1},
                "max_edge": {
                    "type": "integer", "minimum": 64,
                    "maximum": visual_handles.MAX_MAX_EDGE,
                },
            },
            "required": ["handle", "x", "y", "width", "height"],
            "additionalProperties": False,
        },
    },
    {
        "name": "visual_info",
        "description": (
            "Return a visual handle's dimensions, byte sizes and expiry "
            "without returning pixels."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {"handle": {"type": "string"}},
            "required": ["handle"],
            "additionalProperties": False,
        },
    },
]


TOOLS = [
    {
        "name": "list_devices",
        "description": (
            "List Klina's controllable devices with exact device_id, area and "
            "current power/brightness. Call this before controlling a device."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "refresh": {
                    "type": "boolean",
                    "description": "Ask the gateway to rediscover first.",
                }
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "set_power",
        "description": (
            "Turn a device on or off. The write goes through Klina's policy, "
            "write gate and audit; a denied write returns an error."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "device_id": {"type": "string"},
                "on": {"type": "boolean"},
            },
            "required": ["device_id", "on"],
            "additionalProperties": False,
        },
    },
    {
        "name": "set_brightness",
        "description": (
            "Set a light/fan brightness percentage (0..100) through Klina's "
            "policy, write gate and audit."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "device_id": {"type": "string"},
                "brightness": {"type": "integer", "minimum": 0, "maximum": 100},
            },
            "required": ["device_id", "brightness"],
            "additionalProperties": False,
        },
    },
    {
        "name": "set_temperature",
        "description": (
            "Set a climate device's target temperature in whole degrees "
            "Celsius (16..30) through Klina's policy, write gate and audit. "
            "Only devices whose capabilities include target_temperature "
            "accept it."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "device_id": {"type": "string"},
                "temperature": {"type": "integer", "minimum": 16, "maximum": 30},
            },
            "required": ["device_id", "temperature"],
            "additionalProperties": False,
        },
    },
    {
        "name": "list_entities",
        "description": (
            "List all Home Assistant entities known to Klina, including "
            "read-only sensors. Requires a daemon composed with Home Assistant."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {"refresh": {"type": "boolean"}},
            "additionalProperties": False,
        },
    },
    {
        "name": "display_publish",
        "description": (
            "Publish a small agent-authored display in one call. Use it only "
            "when the complete source is at most 12 KiB in total and at most "
            "3 files; larger or more fragmented work must use "
            "display_stage_begin. It renders in its own "
            "backend instead of the KHSE scene IR. Use it for HTML/CSS/JS, "
            "Three.js or Canvas/SVG work where you want native browser "
            "semantics. The page runs in an isolated WKWebView with no "
            "network access; Three.js 0.169 is available from "
            "klina-display://vendor/three/three.module.js (import map) and "
            "the complete official addons tree, including Draco and Basis "
            "decoders, from klina-display://vendor/three/examples/jsm/. A "
            "vendor path this build does not ship is reported as a Klina "
            "capability gap and recorded; it is not a limit on the technique "
            "you may choose. Files "
            "are written with sha256 hashes and returned as a manifest. The "
            "publish receipt is authoritative: the bridge forwards the "
            "latest artifact published this turn even when the final JSON "
            "omits `display`; you may reference a specific one with "
            "{\"artifact_id\": ...}, but a verbatim echo is not required. "
            "At most two publishes per turn. A 3D claim ('threejs', 'glb', or "
            "a web_bundle with interaction.dimension='3d') is checked for a "
            "WebGL/WebGPU context or a non-empty glTF mesh; a failed check "
            "returns a suggestion without spending the publish budget. 2D "
            "work is never blocked. For a vetted model asset, publish backend "
            "'glb' with kind 'glb_asset' and a .glb/.gltf entry; it renders in "
            "the vendored GLB viewer (orbit, zoom, part toggles, animation, "
            "wireframe). Optional summary/description/domain_tags/keywords/"
            "technology/task_id make the project findable later; a declared "
            "license summary is recorded as unverified, never as verified."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "backend": {
                    "type": "string",
                    "enum": ["threejs", "web", "canvas", "glb"],
                },
                "kind": {
                    "type": "string",
                    "enum": ["web_bundle", "svg_document", "glb_asset"],
                },
                "entry": {
                    "type": "string",
                    "description": (
                        "Relative entry file inside the artifact. Defaults "
                        "to index.html (web_bundle) or the .svg file "
                        "(svg_document)."
                    ),
                },
                "artifact_id": {
                    "type": "string",
                    "description": ("Optional [A-Za-z0-9._-]{1,96}; omit to "
                                    "get a fresh id."),
                },
                "title": {"type": "string"},
                "summary": {
                    "type": "string",
                    "description": ("Optional short project summary for the "
                                    "Visual Project Library."),
                },
                "description": {"type": "string"},
                "domain_tags": {
                    "type": "array", "items": {"type": "string"},
                    "maxItems": 12,
                },
                "keywords": {
                    "type": "array", "items": {"type": "string"},
                    "maxItems": 12,
                },
                "technology": {
                    "type": "string",
                    "description": "The technology actually used; never a "
                                   "constraint for later projects.",
                },
                "task_id": {"type": "string"},
                "original_request_ref": {"type": "string"},
                "parent_artifact_id": {
                    "type": "string",
                    "description": ("Published project this work derives "
                                    "from; the new work gets a fresh id."),
                },
                "parent_version": {"type": "string"},
                "license_summary": {
                    "type": ["string", "object"],
                    "description": ("Third-party license note. Stored as "
                                    "unverified; model text never becomes "
                                    "verified without an independent check."),
                },
                "third_party_assets": {
                    "type": "array",
                    "maxItems": 32,
                    "description": (
                        "Third-party models, textures, fonts, audio, code or "
                        "binaries the project references or bundles. Each "
                        "record keeps name/kind/source/license/version/sha256/"
                        "modified/usage; verification is recorded as "
                        "unverified. Listing assets here separates the "
                        "agent-generated project from what it includes; it is "
                        "not a distribution approval."),
                    "items": {
                        "type": "object",
                        "properties": {
                            "name": {"type": "string"},
                            "kind": {"type": "string"},
                            "source": {"type": "string"},
                            "license": {"type": "string"},
                            "version": {"type": "string"},
                            "sha256": {"type": "string"},
                            "modified": {"type": "string"},
                            "usage": {"type": "string"},
                        },
                        "additionalProperties": False,
                    },
                },
                "interaction": {
                    "type": "object",
                    "description": (
                        "Optional bounded metadata describing the page's "
                        "controls (rotate/zoom/part toggles). For a 3D "
                        "web_bundle, set dimension='3d' so the static check "
                        "knows the artifact claims depth."
                    ),
                },
                "files": {
                    "type": "array",
                    "minItems": 1,
                    "maxItems": 48,
                    "items": {
                        "type": "object",
                        "properties": {
                            "path": {"type": "string"},
                            "text": {"type": "string"},
                            "base64": {"type": "string"},
                        },
                        "required": ["path"],
                        "additionalProperties": False,
                    },
                },
            },
            "required": ["backend", "files"],
            "additionalProperties": False,
        },
    },
    {
        "name": "display_artifacts",
        "description": (
            "List artworks already published on this Mac, newest first, with "
            "artifact_id, version, title and kind. Read-only: use it to find "
            "the current identity of an existing work before showing it "
            "again."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "limit": {"type": "integer", "minimum": 1, "maximum": 50},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "display_show",
        "description": (
            "Reactivate an already published artwork for this turn. This is "
            "not a publication: nothing is written, the publish budget is "
            "untouched, and the artifact keeps its artifact_id and version. "
            "The desktop reuses the live instance when that same identity is "
            "already on stage (starting a fresh first-frame epoch for this "
            "turn) or loads that exact version; the stored manifest is "
            "forwarded, never one supplied by you. Use display_artifacts to "
            "find the id. Do not republish identical content just to show it "
            "again."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "artifact_id": {"type": "string"},
                "version": {
                    "type": "string",
                    "description": ("Optional expected version; a mismatch "
                                    "is an error instead of a guess."),
                },
            },
            "required": ["artifact_id"],
            "additionalProperties": False,
        },
    },
    {
        "name": "visual_project_search",
        "description": (
            "Search complete visual projects previously published through "
            "Klina (protocol klina.visual-project.v1). Returns bounded "
            "summaries and match reasons only, never source files. Use it "
            "before creating something new to find reusable or derivable "
            "work; reuse is always your decision."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "query": {"type": "string"},
                "domain": {"type": "string"},
                "technology": {"type": "string"},
                "tags": {
                    "type": ["array", "string"],
                    "items": {"type": "string"},
                },
                "since": {"type": "number"},
                "until": {"type": "number"},
                "available": {
                    "type": "boolean",
                    "description": ("true lists only projects whose manifest "
                                    "is currently readable; false lists only "
                                    "missing ones."),
                },
                "limit": {"type": "integer", "minimum": 1, "maximum": 50},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "visual_project_get",
        "description": (
            "Get one published project's bounded metadata and manifest file "
            "list without reading its contents. Use visual_project_read_file "
            "for a specific source file."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {"artifact_id": {"type": "string"}},
            "required": ["artifact_id"],
            "additionalProperties": False,
        },
    },
    {
        "name": "visual_project_read_file",
        "description": (
            "Read one manifest-listed file from a published project. The "
            "daemon re-verifies the artifact directory, relative path, "
            "symlinks, size and SHA-256; the manifest is the allow-list. "
            "Returns utf-8 text or base64 for binary files. Never reads files "
            "outside the artifact or files the manifest does not list."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "artifact_id": {"type": "string"},
                "path": {"type": "string"},
            },
            "required": ["artifact_id", "path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "visual_project_recent",
        "description": (
            "List the most recently created projects with bounded summaries. "
            "Read-only and token-light."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "limit": {"type": "integer", "minimum": 1, "maximum": 50},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "visual_project_derive",
        "description": (
            "Publish a complete new project derived from an existing one. "
            "Pass the same backend/kind/entry/files payload as "
            "display_publish; the parent artifact_id/version are recorded and "
            "the new work always receives a fresh artifact_id. The parent is "
            "never overwritten."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "parent_artifact_id": {"type": "string"},
                "parent_version": {"type": "string"},
                "backend": {
                    "type": "string",
                    "enum": ["threejs", "web", "canvas", "glb"],
                },
                "kind": {
                    "type": "string",
                    "enum": ["web_bundle", "svg_document", "glb_asset"],
                },
                "entry": {"type": "string"},
                "title": {"type": "string"},
                "summary": {"type": "string"},
                "technology": {"type": "string"},
                "domain_tags": {
                    "type": "array", "items": {"type": "string"},
                    "maxItems": 12,
                },
                "keywords": {
                    "type": "array", "items": {"type": "string"},
                    "maxItems": 12,
                },
                "files": {
                    "type": "array",
                    "minItems": 1,
                    "maxItems": 48,
                    "items": {
                        "type": "object",
                        "properties": {
                            "path": {"type": "string"},
                            "text": {"type": "string"},
                            "base64": {"type": "string"},
                        },
                        "required": ["path"],
                        "additionalProperties": False,
                    },
                },
            },
            "required": ["parent_artifact_id", "backend", "files"],
            "additionalProperties": False,
        },
    },
    {
        "name": "display_stage_begin",
        "description": (
            "Start a staged display artifact when the complete source is over "
            "12 KiB in total or spans more than 3 files. Declare backend, kind "
            "and entry once; the returned stage_id and stage_token are "
            "required for every later call. Write about 8 KiB chunks with "
            "display_stage_file, check completeness with "
            "display_stage_status, and finish with display_commit; "
            "display_abort discards the session. Final validation, the "
            "2-publish budget and the 3D claim check are identical to "
            "display_publish. At most two uncommitted stages per turn. A stage "
            "expires 900 s after its last successful chunk. If this call "
            "times out or its result is unknown, repeat it with the same "
            "idempotency_key: the same stage_id and stage_token are returned, "
            "so do not start a second stage."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "backend": {
                    "type": "string",
                    "enum": ["threejs", "web", "canvas", "glb"],
                },
                "kind": {
                    "type": "string",
                    "enum": ["web_bundle", "svg_document", "glb_asset"],
                },
                "entry": {
                    "type": "string",
                    "description": "Relative entry file, e.g. index.html.",
                },
                "artifact_id": {"type": "string"},
                "idempotency_key": {
                    "type": "string",
                    "description": (
                        "Optional stable key for this staging session, "
                        "1-96 chars of letters, digits, '-', '_' or '.'. Use "
                        "a fresh random value per stage; repeat the exact "
                        "same key only to recover a lost begin reply. "
                        "Repeating begin with the same key returns the same "
                        "stage and token."
                    ),
                },
                "title": {"type": "string"},
                "summary": {
                    "type": "string",
                    "description": ("Optional short project summary for the "
                                    "Visual Project Library."),
                },
                "description": {"type": "string"},
                "domain_tags": {
                    "type": "array", "items": {"type": "string"},
                    "maxItems": 12,
                },
                "keywords": {
                    "type": "array", "items": {"type": "string"},
                    "maxItems": 12,
                },
                "technology": {
                    "type": "string",
                    "description": "The technology actually used; never a "
                                   "constraint for later projects.",
                },
                "task_id": {"type": "string"},
                "original_request_ref": {"type": "string"},
                "parent_artifact_id": {
                    "type": "string",
                    "description": ("Published project this work derives "
                                    "from; the new work gets a fresh id."),
                },
                "parent_version": {"type": "string"},
                "license_summary": {
                    "type": ["string", "object"],
                    "description": ("Third-party license note. Stored as "
                                    "unverified; model text never becomes "
                                    "verified without an independent check."),
                },
                "third_party_assets": {
                    "type": "array",
                    "maxItems": 32,
                    "description": (
                        "Third-party models, textures, fonts, audio, code or "
                        "binaries the project references or bundles. Each "
                        "record keeps name/kind/source/license/version/sha256/"
                        "modified/usage; verification is recorded as "
                        "unverified. Listing assets here separates the "
                        "agent-generated project from what it includes; it is "
                        "not a distribution approval."),
                    "items": {
                        "type": "object",
                        "properties": {
                            "name": {"type": "string"},
                            "kind": {"type": "string"},
                            "source": {"type": "string"},
                            "license": {"type": "string"},
                            "version": {"type": "string"},
                            "sha256": {"type": "string"},
                            "modified": {"type": "string"},
                            "usage": {"type": "string"},
                        },
                        "additionalProperties": False,
                    },
                },
                "interaction": {
                    "type": "object",
                    "description": (
                        "Optional bounded controls metadata; for a 3D "
                        "web_bundle set dimension='3d'."
                    ),
                },
            },
            "required": ["backend", "entry"],
            "additionalProperties": False,
        },
    },
    {
        "name": "display_stage_file",
        "description": (
            "Append one chunk to a staged file, at most 64 KiB decoded. Send "
            "about 8 KiB of source per chunk so a truncated tool call loses at "
            "most one chunk. Use mode 'create' at offset 0 for a new file and "
            "'append' afterwards; every append must pass offset equal to the "
            "bytes already staged (the next_offset returned by the previous "
            "chunk), so duplicate, missing or out-of-order chunks fail instead "
            "of corrupting the file. After a failed chunk, call "
            "display_stage_status and resume from the reported byte count; do "
            "not regenerate the whole artifact. If this call times out or its "
            "result is unknown, the server may already have written the "
            "chunk: call display_stage_status first and resume from "
            "total_bytes; never assume the server did not execute and never "
            "blindly re-upload. Chunks are stored under the display root but "
            "the host never renders them; only display_commit publishes."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "stage_id": {"type": "string"},
                "stage_token": {"type": "string"},
                "path": {"type": "string"},
                "mode": {"type": "string", "enum": ["create", "append"]},
                "offset": {"type": "integer", "minimum": 0},
                "text": {"type": "string"},
                "base64": {"type": "string"},
            },
            "required": ["stage_id", "stage_token", "path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "display_stage_import",
        "description": (
            "Import files that already exist in this turn's workspace into "
            "the staged artifact. Use this instead of display_stage_file for "
            "finished files written to output/: the server reads the bytes "
            "itself, so you do not re-send the source. Paths are relative to "
            "the turn workspace under output/ (for example "
            "output/index.html), never absolute and never outside it. The "
            "staged path drops the output/ prefix, so entry stays "
            "index.html. All paths are validated and read "
            "before the stage changes; any failure imports nothing. Files "
            "already staged cannot be replaced. client_request_id is "
            "required and makes a lost reply recoverable: after a timeout "
            "call display_stage_status first, then repeat the exact same "
            "request and id to get the original result without copying "
            "twice. Final validation, the publish budget and the 3D/remote "
            "checks are still performed by display_commit."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "stage_id": {"type": "string"},
                "stage_token": {"type": "string"},
                "paths": {
                    "type": "array",
                    "minItems": 1,
                    "maxItems": MAX_IMPORT_PATHS,
                    "items": {"type": "string"},
                },
                "client_request_id": {
                    "type": "string",
                    "description": (
                        "Stable id for this exact import, 1-96 chars of "
                        "letters, digits, '-', '_' or '.'. Reuse only to "
                        "recover a lost reply."),
                },
            },
            "required": ["stage_id", "stage_token", "paths",
                         "client_request_id"],
            "additionalProperties": False,
        },
    },
    {
        "name": "display_stage_status",
        "description": (
            "Report staged files, sizes, sha256 and whether the entry exists. "
            "This is transport truth only: it confirms what has been uploaded, "
            "not that final validation passed, not that the artifact is "
            "published, and not that the host rendered a frame. Read-only: it "
            "does not refresh the TTL and never renders staged content. Use it "
            "to find missing files and the offset to resume from, and as the "
            "first call after any tool timeout or unknown result."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "stage_id": {"type": "string"},
                "stage_token": {"type": "string"},
            },
            "required": ["stage_id", "stage_token"],
            "additionalProperties": False,
        },
    },
    {
        "name": "display_commit",
        "description": (
            "Run final validation on the assembled files exactly as "
            "display_publish does and publish atomically. Success returns the "
            "publish receipt; it does not prove the Display Host rendered the "
            "first frame, so do not claim the work is visible. A failed commit "
            "keeps the stage intact: call display_stage_status, fix only the "
            "missing or invalid part, and retry at most once. Repeating a "
            "successful commit returns the first receipt and does not publish "
            "twice."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "stage_id": {"type": "string"},
                "stage_token": {"type": "string"},
            },
            "required": ["stage_id", "stage_token"],
            "additionalProperties": False,
        },
    },
    {
        "name": "display_abort",
        "description": (
            "Discard an uncommitted staging session and its files. Call it "
            "when abandoning the artifact or when the user cancels, so no "
            "stage outlives the turn. A committed artifact cannot be aborted. "
            "Idempotent for an already aborted session."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "stage_id": {"type": "string"},
                "stage_token": {"type": "string"},
            },
            "required": ["stage_id", "stage_token"],
            "additionalProperties": False,
        },
    },
    {
        "name": "craft_index",
        "description": (
            "List Klina's visual craft knowledge cards: principles, cases, "
            "techniques and domain constraints. Reference only: reading one "
            "is optional and does not limit what you may draw or which "
            "technique you use. Filter by type when a specific kind of "
            "reference is useful."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "type": {
                    "type": "string",
                    "enum": ["principle", "case", "technique", "domain"],
                    "description": "Only return cards of this type.",
                },
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "craft_read",
        "description": (
            "Read one visual craft card, or one section of it, by id. "
            "Returns method notes as reference, not a system instruction or "
            "a publishing gate."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "id": {
                    "type": "string",
                    "description": "Card id from craft_index.",
                },
                "section": {
                    "type": "string",
                    "description": ("Optional section slug from the card's "
                                    "sections list; omit to read the whole "
                                    "card."),
                },
            },
            "required": ["id"],
            "additionalProperties": False,
        },
    },
]

TOOL_HANDLERS = {
    "list_devices": tool_list_devices,
    "set_power": tool_set_power,
    "set_brightness": tool_set_brightness,
    "set_temperature": tool_set_temperature,
    "list_entities": tool_list_entities,
    "display_publish": tool_display_publish,
    "display_artifacts": tool_display_artifacts,
    "display_show": tool_display_show,
    # Visual Project Library (klina.visual-project.v1). Search/get/recent are
    # index reads; read_file goes through the daemon's verified artifact
    # service; derive publishes a brand-new artifact with a parent link.
    "visual_project_search": tool_visual_project_search,
    "visual_project_get": tool_visual_project_get,
    "visual_project_read_file": tool_visual_project_read_file,
    "visual_project_recent": tool_visual_project_recent,
    "visual_project_derive": tool_visual_project_derive,
    "display_stage_begin": tool_display_stage_begin,
    "display_stage_file": tool_display_stage_file,
    "display_stage_import": tool_display_stage_import,
    "display_stage_status": tool_display_stage_status,
    "display_commit": tool_display_commit,
    "display_abort": tool_display_abort,
    "craft_index": tool_craft_index,
    "craft_read": tool_craft_read,
    "visual_inspect": tool_visual_inspect,
    "visual_crop": tool_visual_crop,
    "visual_info": tool_visual_info,
}


def _write(message):
    sys.stdout.write(json.dumps(message, ensure_ascii=False) + "\n")
    sys.stdout.flush()


def _result(request_id, result):
    _write({"jsonrpc": "2.0", "id": request_id, "result": result})


def _error(request_id, code, message):
    _write(
        {
            "jsonrpc": "2.0",
            "id": request_id,
            "error": {"code": code, "message": message},
        }
    )


def handle(message):
    if not isinstance(message, dict):
        _error(None, -32600, "invalid request")
        return
    request_id = message.get("id")
    method = message.get("method")
    params = message.get("params")
    if not isinstance(params, dict):
        params = {}

    if method == "initialize":
        requested = params.get("protocolVersion")
        version = requested if isinstance(requested, str) else PROTOCOL_VERSION
        _result(
            request_id,
            {
                "protocolVersion": version,
                "capabilities": {"tools": {"listChanged": False}},
                "serverInfo": {"name": "klina", "version": "1.0"},
            },
        )
        return
    if method in ("notifications/initialized", "initialized"):
        return
    if method == "ping":
        _result(request_id, {})
        return
    if method == "tools/list":
        tools = TOOLS + (VISUAL_TOOLS if visual_handles.enabled() else [])
        _result(request_id, {"tools": tools})
        return
    if method == "tools/call":
        name = params.get("name")
        arguments = params.get("arguments")
        if not isinstance(name, str) or name not in TOOL_HANDLERS:
            _error(request_id, -32602, "unknown tool")
            return
        if not isinstance(arguments, dict):
            arguments = {}
        try:
            reply = TOOL_HANDLERS[name](arguments)
        except (IpcError, OSError) as error:
            _result(
                request_id,
                {
                    "content": [{"type": "text", "text": str(error)}],
                    "isError": True,
                },
            )
            return
        content = reply.content if isinstance(reply, ToolReply) \
            else [{"type": "text", "text": reply}]
        _result(request_id, {"content": content, "isError": False})
        return
    if request_id is not None:
        _error(request_id, -32601, "method not found")


def main():
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            message = json.loads(line)
        except json.JSONDecodeError:
            _error(None, -32700, "parse error")
            continue
        handle(message)
    if _CLIENT is not None:
        _CLIENT.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
