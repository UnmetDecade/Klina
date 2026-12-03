"""Scene Handle + Patch: the bridge owns the current KHSE document.

The brain authors one complete ``khse.scene`` document per turn. For edits in
the same turn it can keep that document behind a handle and send a short
``scene_ref`` plus a whitelisted patch instead of retyping the whole JSON.
This module provides the deterministic pieces:

1. a validated document is stored under a request-scoped handle;
2. the brain emits ``scene_ref`` plus a whitelisted patch (or ops);
3. local code merges the patch, validates the result and hands the document to
   the desktop, which still performs the authoritative Validate -> Compile.

Handles bind a document to one request scope. They live in a private
directory (mode 0700) shared with the MCP server process through
``KLINA_SCENE_HANDLE_DIR``; no handle is a filesystem path, none is readable by
another scope, and all of them expire.

No new dependency: everything here is stdlib, deterministic, and testable
without a GPU.
"""

import copy
import json
import math
import os
import re
import secrets
import tempfile
import time

SCHEMA_NAME = "khse.scene"
SCHEMA_VERSION = "1.0"

# Mirrors client::kMaxClientEventPayloadBytes. The daemon drops a larger
# presentation before it reaches the desktop, so a document must fit here even
# though the document budget (256 KB) is far larger.
TRANSPORT_BUDGET = 64 * 1024

HANDLE_PREFIX = "sc-"
HANDLE_PATTERN = re.compile(r"^sc-[0-9a-f]{24}$")
DEFAULT_TTL_SECONDS = 900.0
MAX_HANDLE_BYTES = 512 * 1024

ID_PATTERN = re.compile(r"^[A-Za-z0-9_.\-/]{1,128}$")
COLOR_PATTERN = re.compile(r"^#[0-9A-Fa-f]{6}$")

SHOT_PRESETS = (
    "establishing", "three_quarter", "side_follow", "close_up",
    "orbit_detail", "cutaway", "top_down", "custom",
)
STYLE_PRESETS = (
    "custom", "cinematic_technical", "deep_space", "scientific_visualization",
    "energy_flow", "minimal_holographic", "organic_micro",
)
ANNOTATION_TYPES = (
    "scene_title", "object_label", "component_label", "physical_label",
    "data_label", "phase_label", "annotation_note",
)
ANNOTATION_PLACEMENTS = (
    "world_anchored", "fixed_screen", "screen_anchored_with_leader",
    "world_billboard",
)

# Everything a patch may touch. Values are validated per field below; a patch
# can never address a raw JSON path, so it cannot reach geometry internals,
# assets, budgets or anything outside this list.
PATCH_KEYS = frozenset({
    "title", "duration", "palette", "camera", "emphasis", "objects",
    "annotations",
})
OBJECT_PATCH_KEYS = frozenset({
    "color", "opacity", "emissive", "glow", "visible", "transform",
})
TRANSFORM_KEYS = frozenset({"translation", "rotation_euler_deg", "scale"})
ANNOTATION_ADD_KEYS = frozenset({
    "id", "text", "anchor", "size", "max_width", "color", "start", "end",
    "priority", "type", "placement",
})
ANNOTATION_UPDATE_KEYS = frozenset({
    "text", "size", "max_width", "color", "start", "end", "priority",
    "placement", "type",
})


class ScenePlanError(Exception):
    """A plan the model may correct: wrong shape, unknown ref, bad value."""


def _diag(code, path, message):
    return {"code": code, "path": path, "message": message}


def _is_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def _is_id(value):
    return isinstance(value, str) and bool(ID_PATTERN.match(value))


def _is_color(value):
    return isinstance(value, str) and bool(COLOR_PATTERN.match(value))


def _vec3(value):
    return (isinstance(value, list) and len(value) == 3
            and all(_is_number(item) for item in value))


def document_bytes(document):
    return len(json.dumps(document, ensure_ascii=False,
                          separators=(",", ":")).encode("utf-8"))


# --- local binary location -------------------------------------------------

def repo_root():
    return os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))))


def scene_preview_binary():
    root = repo_root()
    for relative in ("build-super/assistant/scene_preview",
                     "build/assistant/scene_preview"):
        path = os.path.join(root, relative)
        if os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    return ""


def document_outline(document):
    """A compact, local-only description of a scene document.

    Object ids, roles, labels and timing only. Geometry, meshes and colour
    tables stay local; this is for a patch preview, never a delivery form.
    """
    scene = document.get("scene") or {}
    objects = []
    for obj in document.get("objects") or []:
        if not isinstance(obj, dict):
            continue
        entry = {
            "id": obj.get("id"),
            "type": obj.get("type"),
        }
        if obj.get("semantic_role"):
            entry["role"] = obj["semantic_role"]
        if obj.get("parent"):
            entry["parent"] = obj["parent"]
        geometry = obj.get("geometry") or {}
        if geometry.get("primitive"):
            entry["primitive"] = geometry["primitive"]
        elif geometry.get("procedural"):
            entry["procedural"] = geometry["procedural"]
        if obj.get("color"):
            entry["color"] = obj["color"]
        objects.append(entry)
    annotations = []
    for ann in document.get("annotations") or []:
        if not isinstance(ann, dict):
            continue
        annotations.append({
            "id": ann.get("id"),
            "text": ann.get("text"),
            "anchor": ann.get("anchor"),
            "type": ann.get("type"),
        })
    animations = []
    for anim in document.get("animations") or []:
        if not isinstance(anim, dict):
            continue
        animations.append({
            "id": anim.get("id"),
            "target": anim.get("target"),
            "property": anim.get("property"),
            "keys": len(anim.get("keyframes") or []),
        })
    shots = []
    for shot in (document.get("camera") or {}).get("shots") or []:
        if not isinstance(shot, dict):
            continue
        shots.append({
            "id": shot.get("id"),
            "preset": shot.get("preset"),
            "start": shot.get("start"),
            "end": shot.get("end"),
        })
    style = document.get("visual_style") or {}
    return {
        "id": scene.get("id"),
        "title": scene.get("title"),
        "domain": scene.get("domain"),
        "duration": scene.get("duration"),
        "objects": objects,
        "animations": animations,
        "annotations": annotations,
        "camera": {"shots": shots},
        "palette": {
            "primary": style.get("primary_color"),
            "secondary": style.get("secondary_color"),
            "accent": style.get("accent_color"),
        },
        "document_bytes": document_bytes(document),
    }


# --- Scene handle registry -------------------------------------------------

def handle_dir(create=True):
    directory = os.environ.get("KLINA_SCENE_HANDLE_DIR", "").strip()
    if not directory:
        base = tempfile.gettempdir()
        directory = os.path.join(base, "klina-scene-handles-{}".format(
            os.getuid() if hasattr(os, "getuid") else "user"))
    if create:
        os.makedirs(directory, mode=0o700, exist_ok=True)
    return directory


def current_scope():
    return os.environ.get("KLINA_SCENE_SCOPE", "").strip()


def _ttl_seconds():
    try:
        value = float(os.environ.get("KLINA_SCENE_TTL_S", ""))
    except (TypeError, ValueError):
        return DEFAULT_TTL_SECONDS
    return value if value > 0 else DEFAULT_TTL_SECONDS


def _handle_path(handle_id, directory=None):
    if not isinstance(handle_id, str) or not HANDLE_PATTERN.match(handle_id):
        return ""
    root = directory or handle_dir(create=False)
    return os.path.join(root, handle_id + ".json")


def create_handle(document, template_id, scope=None, ttl=None, patch_id=None,
                  revision=0):
    """Store a compiled document and return its opaque id."""
    identifier = HANDLE_PREFIX + secrets.token_hex(12)
    directory = handle_dir(create=True)
    path = os.path.join(directory, identifier + ".json")
    record = {
        "id": identifier,
        "scope": current_scope() if scope is None else scope,
        "template_id": template_id,
        "patch_id": patch_id,
        "revision": int(revision),
        "created_at": time.time(),
        "expires_at": time.time() + (_ttl_seconds() if ttl is None else ttl),
        "document": document,
    }
    payload = json.dumps(record, ensure_ascii=False,
                         separators=(",", ":")).encode("utf-8")
    if len(payload) > MAX_HANDLE_BYTES:
        raise ScenePlanError("模板文档超出句柄上限")
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "wb") as handle:
        handle.write(payload)
    return identifier


def load_handle_record(handle_id, scope=None, directory=None):
    """Load and check a handle record; every failure is a ScenePlanError."""
    path = _handle_path(handle_id, directory)
    if not path:
        raise ScenePlanError("scene_ref 格式无效")
    try:
        with open(path, "rb") as handle:
            raw = handle.read(MAX_HANDLE_BYTES + 1)
    except OSError:
        raise ScenePlanError("scene_ref 不存在或已过期")
    if len(raw) > MAX_HANDLE_BYTES:
        raise ScenePlanError("scene_ref 文件过大")
    try:
        record = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        raise ScenePlanError("scene_ref 内容无法解析")
    if not isinstance(record, dict):
        raise ScenePlanError("scene_ref 内容无效")
    expected = current_scope() if scope is None else scope
    if str(record.get("scope", "")) != str(expected):
        raise ScenePlanError("scene_ref 不属于当前会话")
    if float(record.get("expires_at") or 0.0) <= time.time():
        raise ScenePlanError("scene_ref 已过期")
    document = record.get("document")
    if not isinstance(document, dict):
        raise ScenePlanError("scene_ref 不含场景文档")
    return record


def load_handle(handle_id, scope=None, directory=None):
    """Load a handle bound to `scope`; every failure is a clean ScenePlanError."""
    record = load_handle_record(handle_id, scope, directory)
    return record["document"], str(record.get("template_id") or "")


def find_handle_by_patch(patch_id, scope=None):
    """Return (handle_id, document, template_id, revision) for a patch id.

    Idempotency: replaying the same patch (a retried tool call, or the model
    re-sending an op list) must not fork the scene. The lookup is scoped and
    bounded to live handles; a miss simply means the patch has not run yet.
    """
    if not _is_id(patch_id):
        return None
    expected = current_scope() if scope is None else scope
    try:
        names = os.listdir(handle_dir(create=False))
    except OSError:
        return None
    for name in names:
        if not name.endswith(".json"):
            continue
        path = os.path.join(handle_dir(create=False), name)
        try:
            with open(path, "rb") as handle:
                raw = handle.read(MAX_HANDLE_BYTES + 1)
            if len(raw) > MAX_HANDLE_BYTES:
                continue
            record = json.loads(raw.decode("utf-8"))
        except (OSError, UnicodeDecodeError, ValueError):
            continue
        if not isinstance(record, dict):
            continue
        if record.get("patch_id") != patch_id:
            continue
        if str(record.get("scope", "")) != str(expected):
            continue
        if float(record.get("expires_at") or 0.0) <= time.time():
            continue
        document = record.get("document")
        if not isinstance(document, dict):
            continue
        return (str(record.get("id") or ""), document,
                str(record.get("template_id") or ""),
                int(record.get("revision") or 0))
    return None


def prune_handles(now=None):
    """Delete expired handle files. Best effort; never raises."""
    now = time.time() if now is None else now
    try:
        names = os.listdir(handle_dir(create=False))
    except OSError:
        return 0
    removed = 0
    for name in names:
        if not name.endswith(".json"):
            continue
        path = os.path.join(handle_dir(create=False), name)
        try:
            if os.path.getmtime(path) + DEFAULT_TTL_SECONDS * 2 < now:
                os.unlink(path)
                removed += 1
                continue
        except OSError:
            continue
    return removed


# --- local validation ------------------------------------------------------

def _validate_inline_mesh(mesh, path, diagnostics):
    """Validate the raster-free inline mesh source.

    C++ remains authoritative; this pass gives the model/agent an early,
    field-pathed diagnostic before a document crosses the process boundary.
    """
    if not isinstance(mesh, dict):
        diagnostics.append(_diag("type", path, "必须是对象"))
        return
    unknown = set(mesh) - {"positions", "indices", "edges"}
    for key in sorted(unknown):
        diagnostics.append(_diag("unknown", path + "/" + key, "未知字段"))
    positions = mesh.get("positions")
    if not isinstance(positions, list):
        diagnostics.append(_diag("required", path + "/positions", "缺少顶点"))
        return
    if len(positions) < 3 or len(positions) % 3 or len(positions) > 36000:
        diagnostics.append(_diag(
            "value", path + "/positions", "必须是 1..12000 个 xyz 三元组"))
        return
    vertex_count = len(positions) // 3
    for index, value in enumerate(positions):
        if not _is_number(value) or not math.isfinite(float(value)):
            diagnostics.append(_diag(
                "value", path + "/positions/" + str(index), "必须是有限数值"))
            return
        if abs(float(value)) > 1e6:
            diagnostics.append(_diag(
                "range", path + "/positions/" + str(index), "超出坐标范围"))
            return

    def read_indices(key, stride, limit):
        value = mesh.get(key)
        if value is None:
            return []
        if not isinstance(value, list) or len(value) % stride:
            diagnostics.append(_diag(
                "value", path + "/" + key,
                "必须是长度为 {} 的倍数的数组".format(stride)))
            return None
        if len(value) // stride > limit:
            diagnostics.append(_diag(
                "budget", path + "/" + key, "索引数量超限"))
            return None
        out = []
        for index, item in enumerate(value):
            if not _is_number(item) or not float(item).is_integer():
                diagnostics.append(_diag(
                    "value", path + "/" + key + "/" + str(index),
                    "索引必须是整数"))
                return None
            item = int(item)
            if item < 0 or item >= vertex_count:
                diagnostics.append(_diag(
                    "range", path + "/" + key + "/" + str(index),
                    "索引越界"))
                return None
            out.append(item)
        return out

    indices = read_indices("indices", 3, 24000)
    edges = read_indices("edges", 2, 36000)
    if indices is None or edges is None:
        return
    if not indices and not edges:
        diagnostics.append(_diag(
            "required", path, "内联几何需要 indices 或 edges"))
    if edges:
        for index in range(0, len(edges), 2):
            if edges[index] == edges[index + 1]:
                diagnostics.append(_diag(
                    "value", path + "/edges/" + str(index), "自环边"))
                break


def _validate_object(document, diagnostics, object_ids, object_index):
    objects = document.get("objects")
    if not isinstance(objects, list) or not objects:
        diagnostics.append(_diag("required", "/objects", "至少需要一个对象"))
        return
    if len(objects) > 256:
        diagnostics.append(_diag("budget", "/objects", "对象超过 256 个"))
    for index, obj in enumerate(objects):
        path = "/objects/{}".format(index)
        if not isinstance(obj, dict):
            diagnostics.append(_diag("type", path, "对象必须是 JSON 对象"))
            continue
        identifier = obj.get("id")
        if not _is_id(identifier):
            diagnostics.append(_diag("value", path + "/id", "id 非法"))
            continue
        if identifier in object_ids:
            diagnostics.append(_diag("unique", path + "/id", "id 重复"))
        object_ids.add(identifier)
        object_index[identifier] = index
        kind = obj.get("type")
        if kind not in ("group", "mesh", "primitive", "joint",
                        "annotation_anchor"):
            diagnostics.append(_diag("value", path + "/type", "未知对象类型"))
        geometry = obj.get("geometry")
        if kind in ("mesh", "primitive"):
            if not isinstance(geometry, dict):
                diagnostics.append(
                    _diag("required", path + "/geometry", "缺少几何"))
            else:
                sources = [
                    key for key in ("primitive", "procedural", "asset", "mesh")
                    if key in geometry
                ]
                if len(sources) != 1:
                    diagnostics.append(_diag(
                        "value", path + "/geometry",
                        "必须且只能有一个几何来源"))
                elif sources[0] == "mesh":
                    _validate_inline_mesh(
                        geometry.get("mesh"), path + "/geometry/mesh",
                        diagnostics)
                    if "params" in geometry:
                        diagnostics.append(_diag(
                            "value", path + "/geometry/params",
                            "内联几何不接受 params"))
                if len(sources) == 1 and sources[0] != "mesh" \
                        and "params" in geometry \
                        and not isinstance(geometry.get("params"), dict):
                    diagnostics.append(_diag(
                        "type", path + "/geometry/params", "必须是对象"))
        color = obj.get("color")
        if color is not None and not _is_color(color):
            diagnostics.append(_diag("value", path + "/color", "颜色格式错误"))
        role = obj.get("semantic_role")
        semantic_type = obj.get("semantic_type")
        if semantic_type is not None:
            if not isinstance(semantic_type, str) or len(
                    semantic_type.encode("utf-8")) > 64:
                diagnostics.append(_diag(
                    "value", path + "/semantic_type", "语义类型非法"))
            elif role is not None and role != semantic_type:
                diagnostics.append(_diag(
                    "value", path + "/semantic_type",
                    "semantic_type 与 semantic_role 不一致"))
        name = obj.get("name")
        if name is not None and (not isinstance(name, str)
                                 or len(name.encode("utf-8")) > 128):
            diagnostics.append(_diag("value", path + "/name", "名称非法"))
        fidelity = obj.get("fidelity")
        if fidelity is not None and (not isinstance(fidelity, str)
                                     or len(fidelity.encode("utf-8")) > 32):
            diagnostics.append(_diag("value", path + "/fidelity", "精度标签非法"))
        bounds = obj.get("bounds")
        if bounds is not None:
            if (not isinstance(bounds, list) or len(bounds) != 6
                    or not all(_is_number(item) and math.isfinite(float(item))
                               for item in bounds)):
                diagnostics.append(_diag(
                    "value", path + "/bounds", "bounds 需要六个有限数值"))
            elif (float(bounds[0]) > float(bounds[3])
                  or float(bounds[1]) > float(bounds[4])
                  or float(bounds[2]) > float(bounds[5])):
                diagnostics.append(_diag(
                    "value", path + "/bounds", "bounds 最小值超过最大值"))
        for key in ("metadata", "provenance"):
            if key in obj and not isinstance(obj.get(key), dict):
                diagnostics.append(_diag(
                    "type", path + "/" + key, "必须是对象"))
        transform = obj.get("transform")
        if transform is not None:
            if not isinstance(transform, dict):
                diagnostics.append(
                    _diag("type", path + "/transform", "必须是对象"))
            else:
                for key in TRANSFORM_KEYS:
                    if key in transform and not _vec3(transform[key]):
                        diagnostics.append(_diag(
                            "value", path + "/transform/" + key, "需要三个数值"))


def _validate_parents(document, diagnostics, object_ids, object_index):
    parents = {}
    objects = document.get("objects") or []
    for index, obj in enumerate(objects):
        if not isinstance(obj, dict):
            continue
        parent = obj.get("parent")
        if parent is None:
            continue
        path = "/objects/{}/parent".format(index)
        if not isinstance(parent, str) or parent not in object_ids:
            diagnostics.append(_diag("reference", path, "父对象不存在"))
            continue
        parents[obj.get("id")] = parent
    # Cycle check: every chain must reach a root in at most |objects| steps.
    for identifier in parents:
        seen = set()
        cursor = identifier
        steps = 0
        while cursor in parents:
            if cursor in seen or steps > len(parents):
                diagnostics.append(_diag(
                    "cycle", "/objects", "层级出现环：" + identifier))
                break
            seen.add(cursor)
            cursor = parents[cursor]
            steps += 1


def _validate_annotations(document, diagnostics, object_ids):
    annotations = document.get("annotations") or []
    if not isinstance(annotations, list):
        diagnostics.append(_diag("type", "/annotations", "必须是数组"))
        return
    if len(annotations) > 32:
        diagnostics.append(_diag("budget", "/annotations", "标注超过 32 个"))
    duration = ((document.get("scene") or {}).get("duration"))
    duration = float(duration) if _is_number(duration) else 0.0
    seen = set()
    for index, ann in enumerate(annotations):
        path = "/annotations/{}".format(index)
        if not isinstance(ann, dict):
            diagnostics.append(_diag("type", path, "必须是对象"))
            continue
        identifier = ann.get("id")
        if not _is_id(identifier):
            diagnostics.append(_diag("value", path + "/id", "id 非法"))
        elif identifier in seen:
            diagnostics.append(_diag("unique", path + "/id", "id 重复"))
        else:
            seen.add(identifier)
        text = ann.get("text")
        if not isinstance(text, str) or not text.strip():
            diagnostics.append(_diag("required", path + "/text", "缺少文本"))
        anchor = ann.get("anchor")
        if not isinstance(anchor, dict):
            diagnostics.append(_diag("required", path + "/anchor", "缺少锚点"))
        elif "object" in anchor:
            target = anchor.get("object")
            if not isinstance(target, str) or target not in object_ids:
                diagnostics.append(
                    _diag("reference", path + "/anchor/object", "对象不存在"))
        elif "point" in anchor:
            if not _vec3(anchor.get("point")):
                diagnostics.append(
                    _diag("value", path + "/anchor/point", "需要三个数值"))
        else:
            diagnostics.append(
                _diag("required", path + "/anchor", "需要 object 或 point"))
        start = ann.get("start", 0)
        end = ann.get("end", duration)
        if not _is_number(start):
            diagnostics.append(_diag("value", path + "/start", "必须是数值"))
        elif duration > 0 and float(start) > duration + 1e-3:
            diagnostics.append(_diag("range", path + "/start", "超出时长"))
        if not _is_number(end):
            diagnostics.append(_diag("value", path + "/end", "必须是数值"))
        elif (_is_number(start) and float(end) <= float(start) + 1e-4):
            diagnostics.append(_diag("range", path + "/end", "必须大于 start"))
        placement = ann.get("placement")
        if placement is not None and placement not in ANNOTATION_PLACEMENTS:
            diagnostics.append(
                _diag("value", path + "/placement", "未知布局"))
        label_type = ann.get("type")
        if label_type is not None and label_type not in ANNOTATION_TYPES:
            diagnostics.append(_diag("value", path + "/type", "未知标注类型"))


def _validate_animations(document, diagnostics, object_ids):
    animations = document.get("animations") or []
    if not isinstance(animations, list):
        diagnostics.append(_diag("type", "/animations", "必须是数组"))
        return
    if len(animations) > 128:
        diagnostics.append(_diag("budget", "/animations", "动画超过 128 个"))
    for index, anim in enumerate(animations):
        path = "/animations/{}".format(index)
        if not isinstance(anim, dict):
            diagnostics.append(_diag("type", path, "必须是对象"))
            continue
        target = anim.get("target")
        if target is not None and target not in object_ids:
            diagnostics.append(
                _diag("reference", path + "/target", "动画目标不存在"))
        keys = anim.get("keyframes")
        if keys is None:
            diagnostics.append(_diag(
                "required", path + "/keyframes", "缺少关键帧"))
        elif not isinstance(keys, list) or not keys:
            diagnostics.append(_diag("type", path + "/keyframes", "必须是非空数组"))
        else:
            previous = -1.0e30
            for key_index, keyframe in enumerate(keys[:64]):
                key_path = "{}/keyframes/{}".format(path, key_index)
                if not isinstance(keyframe, dict):
                    diagnostics.append(_diag("type", key_path, "必须是对象"))
                    continue
                unknown = sorted(set(keyframe) - {"t", "value"})
                if unknown:
                    diagnostics.append(_diag(
                        "unknown", key_path + "/" + unknown[0], "未知字段"))
                t = keyframe.get("t")
                if not _is_number(t):
                    diagnostics.append(
                        _diag("required", key_path + "/t", "缺少 t"))
                elif float(t) < previous:
                    diagnostics.append(_diag(
                        "range", key_path + "/t", "关键帧必须按 t 递增"))
                else:
                    previous = float(t)
                if "value" not in keyframe:
                    diagnostics.append(
                        _diag("required", key_path + "/value", "缺少 value"))


def _validate_camera(document, diagnostics):
    camera = document.get("camera")
    if not isinstance(camera, dict):
        diagnostics.append(_diag("required", "/camera", "缺少相机"))
        return
    shots = camera.get("shots")
    if not isinstance(shots, list) or not shots:
        diagnostics.append(_diag("required", "/camera/shots", "缺少镜头"))
        return
    if len(shots) > 16:
        diagnostics.append(_diag("budget", "/camera/shots", "镜头超过 16 个"))
    duration = ((document.get("scene") or {}).get("duration"))
    duration = float(duration) if _is_number(duration) else 0.0
    for index, shot in enumerate(shots):
        path = "/camera/shots/{}".format(index)
        if not isinstance(shot, dict):
            diagnostics.append(_diag("type", path, "必须是对象"))
            continue
        if not _is_id(shot.get("id")):
            diagnostics.append(_diag("value", path + "/id", "id 非法"))
        if not _vec3(shot.get("position")):
            diagnostics.append(
                _diag("value", path + "/position", "需要三个数值"))
        if not _vec3(shot.get("target")):
            diagnostics.append(
                _diag("value", path + "/target", "需要三个数值"))
        preset = shot.get("preset")
        if preset is not None and preset not in SHOT_PRESETS:
            diagnostics.append(_diag("value", path + "/preset", "未知预设"))
        end = shot.get("end", duration)
        if _is_number(end) and duration > 0 and float(end) > duration + 1e-3:
            diagnostics.append(_diag("range", path + "/end", "超出时长"))


NODE_UPDATE_KEYS = frozenset({
    "type", "parent", "geometry", "transform", "visible", "wireframe",
    "joint", "semantic_role", "color", "appearance",
})
ANIMATION_KEYS = frozenset({
    "id", "target", "property", "start", "end", "loop", "interpolation",
    "keyframes",
})
ANNOTATION_KEYS = frozenset({
    "id", "text", "anchor", "size", "max_width", "color", "start", "end",
    "priority", "avoid", "type", "placement", "screen_position", "leader",
})
CAMERA_KEYS = frozenset({
    "projection", "fov_degrees", "near", "far", "auto_frame", "frame_margin",
    "shots",
})
STYLE_KEYS = frozenset({
    "mode", "preset", "primary_color", "secondary_color", "accent_color",
    "line_width", "glow_intensity", "surface_opacity", "bloom", "exposure",
    "dof", "show_surface_fill", "show_textures", "show_material_shading",
})


def _items(document, key):
    value = document.get(key)
    if not isinstance(value, list):
        value = []
        document[key] = value
    return value


def _node_index(document):
    return {obj.get("id"): obj for obj in _items(document, "objects")
            if isinstance(obj, dict) and isinstance(obj.get("id"), str)}


def _merge_known(target, source, allowed, path):
    if not isinstance(source, dict):
        raise ScenePlanError(path + " 必须是对象")
    unknown = sorted(set(source) - set(allowed))
    if unknown:
        raise ScenePlanError(path + " 含未知字段：" + ", ".join(unknown))
    for key, value in source.items():
        target[key] = copy.deepcopy(value)


def apply_ops(document, ops):
    """Apply a transactional, schema-checked patch to a full scene graph.

    The operation list is the general replacement for the old template-only
    patch: nodes, camera, style, animations and annotations can be created,
    updated or removed. The result is validated locally on a copy; on any
    failure the caller keeps its previous document, so a bad patch cannot
    corrupt a live scene. Deletions remove the whole subtree and every
    reference to it, instead of leaving dangling ids for the desktop to
    reject.
    """
    if not isinstance(ops, list) or not ops:
        raise ScenePlanError("ops 必须是非空数组")
    if len(ops) > 128:
        raise ScenePlanError("单次补丁最多 128 个操作")
    patched = copy.deepcopy(document)
    for index, op in enumerate(ops):
        path = "/ops/{}".format(index)
        if not isinstance(op, dict):
            raise ScenePlanError(path + " 必须是对象")
        kind = op.get("op")
        if kind == "create_node":
            node = op.get("node")
            if not isinstance(node, dict) or not _is_id(node.get("id")):
                raise ScenePlanError(path + "/node 需要带合法 id 的对象")
            if node["id"] in _node_index(patched):
                raise ScenePlanError("节点已存在：" + node["id"])
            _items(patched, "objects").append(copy.deepcopy(node))
        elif kind == "update_node":
            identifier = op.get("id")
            target = _node_index(patched).get(identifier)
            if target is None:
                raise ScenePlanError("节点不存在：" + str(identifier))
            _merge_known(target, op.get("set"), NODE_UPDATE_KEYS,
                         path + "/set")
        elif kind == "delete_node":
            identifier = op.get("id")
            index_by_id = _node_index(patched)
            if identifier not in index_by_id:
                raise ScenePlanError("节点不存在：" + str(identifier))
            doomed = {identifier}
            grew = True
            while grew:
                grew = False
                for obj in _items(patched, "objects"):
                    if (isinstance(obj, dict)
                            and obj.get("parent") in doomed
                            and obj.get("id") not in doomed):
                        doomed.add(obj.get("id"))
                        grew = True
            patched["objects"] = [
                obj for obj in _items(patched, "objects")
                if not (isinstance(obj, dict) and obj.get("id") in doomed)]
            for key in ("animations", "annotations", "effects"):
                kept = []
                for item in _items(patched, key):
                    if not isinstance(item, dict):
                        continue
                    target = item.get("target") or item.get("parent")
                    anchor = item.get("anchor")
                    if key == "annotations" and isinstance(anchor, dict):
                        target = anchor.get("object")
                    if isinstance(target, str) and target in doomed:
                        continue
                    kept.append(item)
                patched[key] = kept
            camera = patched.get("camera")
            if isinstance(camera, dict):
                for shot in camera.get("shots") or []:
                    if (isinstance(shot, dict)
                            and isinstance(shot.get("target"), str)
                            and shot["target"] in doomed):
                        shot.pop("target", None)
        elif kind == "set_camera":
            camera = patched.get("camera")
            if not isinstance(camera, dict):
                camera = {}
                patched["camera"] = camera
            _merge_known(camera, op.get("set"), CAMERA_KEYS,
                         path + "/set")
        elif kind == "set_style":
            style = patched.get("visual_style")
            if not isinstance(style, dict):
                style = {}
                patched["visual_style"] = style
            _merge_known(style, op.get("set"), STYLE_KEYS, path + "/set")
        elif kind == "set_scene":
            scene = patched.get("scene")
            if not isinstance(scene, dict):
                scene = {}
                patched["scene"] = scene
            _merge_known(scene, op.get("set"),
                         frozenset({"id", "title", "domain", "duration",
                                    "loop"}), path + "/set")
        elif kind in ("upsert_animation", "upsert_annotation"):
            key = ("animations" if kind == "upsert_animation"
                   else "annotations")
            allowed = (ANIMATION_KEYS if key == "animations"
                       else ANNOTATION_KEYS)
            item = op.get("item")
            if not isinstance(item, dict) or not _is_id(item.get("id")):
                raise ScenePlanError(path + "/item 需要带合法 id 的对象")
            unknown = sorted(set(item) - set(allowed))
            if unknown:
                raise ScenePlanError(
                    path + "/item 含未知字段：" + ", ".join(unknown))
            items = _items(patched, key)
            for position, existing in enumerate(items):
                if (isinstance(existing, dict)
                        and existing.get("id") == item["id"]):
                    items[position] = copy.deepcopy(item)
                    break
            else:
                items.append(copy.deepcopy(item))
        elif kind in ("delete_animation", "delete_annotation"):
            key = ("animations" if kind == "delete_animation"
                   else "annotations")
            identifier = op.get("id")
            before = len(_items(patched, key))
            patched[key] = [
                item for item in _items(patched, key)
                if not (isinstance(item, dict)
                        and item.get("id") == identifier)]
            if len(patched[key]) == before:
                raise ScenePlanError("目标不存在：" + str(identifier))
        else:
            raise ScenePlanError(path + " 未知操作：" + str(kind))
    diagnostics = validate_document(patched)
    if diagnostics:
        first = diagnostics[0]
        raise ScenePlanError("补丁校验失败：{} {}".format(
            first.get("path"), first.get("message")))
    return patched


def validate_document(document, budget=TRANSPORT_BUDGET):
    """Deterministic structural check. The desktop remains authoritative.

    Covers the mechanical failures a merge can introduce (missing required
    members, duplicate or dangling ids, hierarchy cycles, out-of-range times,
    schema drift, transport budget). It is not a replacement for the desktop's
    compiler: a document that passes here still goes through Validate ->
    Compile there, which measures geometry, animation and renderer budgets.
    """
    diagnostics = []
    if not isinstance(document, dict):
        return [_diag("type", "/", "文档必须是 JSON 对象")]
    if document.get("schema") != SCHEMA_NAME:
        diagnostics.append(_diag("value", "/schema", "schema 必须是 khse.scene"))
    if str(document.get("version")) != SCHEMA_VERSION:
        diagnostics.append(_diag("value", "/version", "version 必须是 1.0"))
    scene = document.get("scene")
    if not isinstance(scene, dict):
        diagnostics.append(_diag("required", "/scene", "缺少 scene"))
    else:
        if not _is_id(scene.get("id")):
            diagnostics.append(_diag("value", "/scene/id", "id 非法"))
        title = scene.get("title")
        if not isinstance(title, str) or not title.strip():
            diagnostics.append(_diag("required", "/scene/title", "缺少标题"))
        duration = scene.get("duration")
        if not _is_number(duration) or not 0.1 <= float(duration) <= 600.0:
            diagnostics.append(
                _diag("range", "/scene/duration", "时长必须在 0.1..600 秒"))

    object_ids = set()
    object_index = {}
    _validate_object(document, diagnostics, object_ids, object_index)
    _validate_parents(document, diagnostics, object_ids, object_index)
    _validate_annotations(document, diagnostics, object_ids)
    _validate_animations(document, diagnostics, object_ids)
    _validate_camera(document, diagnostics)

    style = document.get("visual_style")
    if style is not None:
        if not isinstance(style, dict):
            diagnostics.append(_diag("type", "/visual_style", "必须是对象"))
        else:
            for key in ("primary_color", "secondary_color", "accent_color"):
                if key in style and not _is_color(style[key]):
                    diagnostics.append(_diag(
                        "value", "/visual_style/" + key, "颜色格式错误"))
            preset = style.get("preset")
            if preset is not None and preset not in STYLE_PRESETS:
                diagnostics.append(
                    _diag("value", "/visual_style/preset", "未知风格预设"))

    size = document_bytes(document)
    if size > budget:
        diagnostics.append(_diag(
            "budget", "/", "文档 {} 字节，超过 {} 字节传输上限".format(
                size, budget)))
    return diagnostics


# --- patch application -----------------------------------------------------

def _set_appearance(obj, field, value):
    appearance = obj.get("appearance")
    if not isinstance(appearance, dict):
        appearance = {}
        obj["appearance"] = appearance
    appearance[field] = value


def _apply_object_patch(obj, patch, path, diagnostics):
    for key, value in patch.items():
        if key not in OBJECT_PATCH_KEYS:
            diagnostics.append(_diag(
                "patch", path + "/" + str(key), "不允许的字段"))
            continue
        if key == "color":
            if not _is_color(value):
                diagnostics.append(_diag(
                    "value", path + "/color", "颜色格式错误"))
                continue
            obj["color"] = value
        elif key in ("opacity", "emissive", "glow"):
            low, high = (0.05, 1.0) if key == "opacity" else (0.0, 2.0)
            if not _is_number(value) or not low <= float(value) <= high:
                diagnostics.append(
                    _diag("range", path + "/" + key, "超出范围"))
                continue
            if key == "opacity":
                _set_appearance(obj, "opacity", float(value))
            else:
                _set_appearance(obj, key, float(value))
        elif key == "visible":
            if not isinstance(value, bool):
                diagnostics.append(
                    _diag("type", path + "/visible", "必须是布尔值"))
                continue
            obj["visible"] = value
        elif key == "transform":
            if not isinstance(value, dict):
                diagnostics.append(
                    _diag("type", path + "/transform", "必须是对象"))
                continue
            current = obj.get("transform")
            if not isinstance(current, dict):
                current = {}
                obj["transform"] = current
            for field, vector in value.items():
                if field not in TRANSFORM_KEYS:
                    diagnostics.append(_diag(
                        "patch", path + "/transform/" + str(field),
                        "不允许的字段"))
                    continue
                if not _vec3(vector):
                    diagnostics.append(_diag(
                        "value", path + "/transform/" + field,
                        "需要三个数值"))
                    continue
                current[field] = [float(x) for x in vector]


def _apply_annotation_add(document, entry, index, diagnostics):
    path = "/patch/annotations/add/{}".format(index)
    if not isinstance(entry, dict):
        diagnostics.append(_diag("type", path, "必须是对象"))
        return
    for key in entry:
        if key not in ANNOTATION_ADD_KEYS:
            diagnostics.append(_diag("patch", path + "/" + str(key),
                                     "不允许的字段"))
    text = entry.get("text")
    if not isinstance(text, str) or not text.strip() or len(text) > 2048:
        diagnostics.append(_diag("value", path + "/text", "文本为空或过长"))
        return
    anchor = entry.get("anchor")
    if not isinstance(anchor, dict) or not (
            "object" in anchor or "point" in anchor):
        diagnostics.append(_diag(
            "required", path + "/anchor", "需要 object 或 point"))
        return
    annotations = document.setdefault("annotations", [])
    existing = {ann.get("id") for ann in annotations if isinstance(ann, dict)}
    identifier = entry.get("id")
    if identifier is not None and not _is_id(identifier):
        diagnostics.append(_diag("value", path + "/id", "id 非法"))
        return
    if identifier is None or identifier in existing:
        suffix = 1
        while "patch_{}".format(suffix) in existing:
            suffix += 1
        identifier = "patch_{}".format(suffix)
    duration = float((document.get("scene") or {}).get("duration") or 0.0)
    annotation = {
        "id": identifier,
        "text": text.strip(),
        "anchor": copy.deepcopy(anchor),
    }
    optional = {
        "size": (8, 96),
        "max_width": (32, 2000),
    }
    for key, (low, high) in optional.items():
        if key in entry:
            value = entry[key]
            if not _is_number(value) or not low <= float(value) <= high:
                diagnostics.append(_diag("range", path + "/" + key, "超出范围"))
                continue
            annotation[key] = float(value)
    if "color" in entry:
        if _is_color(entry["color"]):
            annotation["color"] = entry["color"]
        else:
            diagnostics.append(_diag("value", path + "/color", "颜色格式错误"))
    if "priority" in entry:
        value = entry["priority"]
        if isinstance(value, int) and not isinstance(value, bool) \
                and 0 <= value <= 10:
            annotation["priority"] = value
        else:
            diagnostics.append(_diag("range", path + "/priority", "0..10"))
    label_type = entry.get("type", "object_label")
    if label_type not in ANNOTATION_TYPES:
        diagnostics.append(_diag("value", path + "/type", "未知标注类型"))
        label_type = "object_label"
    annotation["type"] = label_type
    placement = entry.get(
        "placement",
        "fixed_screen" if label_type == "scene_title"
        else "screen_anchored_with_leader")
    if placement not in ANNOTATION_PLACEMENTS:
        diagnostics.append(
            _diag("value", path + "/placement", "未知布局"))
        placement = "screen_anchored_with_leader"
    annotation["placement"] = placement
    if "start" in entry:
        if _is_number(entry["start"]) and 0.0 <= float(entry["start"]) <= duration:
            annotation["start"] = float(entry["start"])
        else:
            diagnostics.append(_diag("range", path + "/start", "超出时长"))
    if "end" in entry:
        if _is_number(entry["end"]) and 0.0 < float(entry["end"]) <= duration:
            annotation["end"] = float(entry["end"])
        else:
            diagnostics.append(_diag("range", path + "/end", "超出时长"))
    annotations.append(annotation)


def _apply_annotations(document, patch, diagnostics):
    if not isinstance(patch, dict):
        diagnostics.append(_diag("type", "/patch/annotations", "必须是对象"))
        return
    allowed = {"add", "remove", "update"}
    for key in patch:
        if key not in allowed:
            diagnostics.append(_diag(
                "patch", "/patch/annotations/" + str(key), "不允许的字段"))
    annotations = document.setdefault("annotations", [])
    removals = patch.get("remove")
    if removals is not None:
        if not isinstance(removals, list):
            diagnostics.append(
                _diag("type", "/patch/annotations/remove", "必须是数组"))
        else:
            drop = {item for item in removals if isinstance(item, str)}
            missing = drop - {ann.get("id") for ann in annotations
                              if isinstance(ann, dict)}
            for identifier in sorted(missing):
                diagnostics.append(_diag(
                    "reference", "/patch/annotations/remove",
                    "标注不存在：" + identifier))
            document["annotations"] = [
                ann for ann in annotations
                if not (isinstance(ann, dict) and ann.get("id") in drop)
            ]
            annotations = document["annotations"]
    updates = patch.get("update")
    if updates is not None:
        if not isinstance(updates, list):
            diagnostics.append(
                _diag("type", "/patch/annotations/update", "必须是数组"))
        else:
            by_id = {ann.get("id"): ann for ann in annotations
                     if isinstance(ann, dict)}
            for index, entry in enumerate(updates):
                path = "/patch/annotations/update/{}".format(index)
                if not isinstance(entry, dict):
                    diagnostics.append(_diag("type", path, "必须是对象"))
                    continue
                target = by_id.get(entry.get("id"))
                if target is None:
                    diagnostics.append(_diag(
                        "reference", path + "/id", "标注不存在"))
                    continue
                for key, value in entry.items():
                    if key == "id":
                        continue
                    if key not in ANNOTATION_UPDATE_KEYS:
                        diagnostics.append(_diag(
                            "patch", path + "/" + str(key), "不允许的字段"))
                        continue
                    if key == "text":
                        if isinstance(value, str) and value.strip():
                            target["text"] = value.strip()[:2048]
                        else:
                            diagnostics.append(
                                _diag("value", path + "/text", "文本为空"))
                    elif key == "priority":
                        if isinstance(value, int) and not isinstance(value, bool) \
                                and 0 <= value <= 10:
                            target["priority"] = value
                        else:
                            diagnostics.append(
                                _diag("range", path + "/priority", "0..10"))
                    elif key in ("size", "max_width"):
                        low, high = (8, 96) if key == "size" else (32, 2000)
                        if _is_number(value) and low <= float(value) <= high:
                            target[key] = float(value)
                        else:
                            diagnostics.append(
                                _diag("range", path + "/" + key, "超出范围"))
                    elif key == "color":
                        if _is_color(value):
                            target["color"] = value
                        else:
                            diagnostics.append(
                                _diag("value", path + "/color", "颜色格式错误"))
                    elif key == "placement":
                        if value in ANNOTATION_PLACEMENTS:
                            target["placement"] = value
                        else:
                            diagnostics.append(
                                _diag("value", path + "/placement", "未知布局"))
                    elif key == "type":
                        if value in ANNOTATION_TYPES:
                            target["type"] = value
                        else:
                            diagnostics.append(
                                _diag("value", path + "/type", "未知标注类型"))
                    elif key in ("start", "end"):
                        if _is_number(value):
                            target[key] = float(value)
                        else:
                            diagnostics.append(
                                _diag("value", path + "/" + key, "必须是数值"))
    additions = patch.get("add")
    if additions is not None:
        if not isinstance(additions, list):
            diagnostics.append(
                _diag("type", "/patch/annotations/add", "必须是数组"))
        elif len(additions) > 8:
            diagnostics.append(
                _diag("budget", "/patch/annotations/add", "最多添加 8 个标注"))
        else:
            for index, entry in enumerate(additions):
                _apply_annotation_add(document, entry, index, diagnostics)
    if len(document.get("annotations") or []) > 32:
        diagnostics.append(
            _diag("budget", "/annotations", "标注超过 32 个"))


def _apply_camera(document, patch, diagnostics):
    if not isinstance(patch, dict):
        diagnostics.append(_diag("type", "/patch/camera", "必须是对象"))
        return
    allowed = {"intent", "fov_degrees", "auto_frame", "frame_margin"}
    for key in patch:
        if key not in allowed:
            diagnostics.append(_diag(
                "patch", "/patch/camera/" + str(key), "不允许的字段"))
    camera = document.setdefault("camera", {})
    if "fov_degrees" in patch:
        value = patch["fov_degrees"]
        if _is_number(value) and 20.0 <= float(value) <= 100.0:
            camera["fov_degrees"] = float(value)
        else:
            diagnostics.append(
                _diag("range", "/patch/camera/fov_degrees", "20..100"))
    if "auto_frame" in patch:
        if isinstance(patch["auto_frame"], bool):
            camera["auto_frame"] = patch["auto_frame"]
        else:
            diagnostics.append(
                _diag("type", "/patch/camera/auto_frame", "必须是布尔值"))
    if "frame_margin" in patch:
        value = patch["frame_margin"]
        if _is_number(value) and 1.0 <= float(value) <= 2.5:
            camera["frame_margin"] = float(value)
        else:
            diagnostics.append(
                _diag("range", "/patch/camera/frame_margin", "1.0..2.5"))
    if "intent" in patch:
        intent = patch["intent"]
        shots = camera.get("shots")
        if intent not in SHOT_PRESETS:
            diagnostics.append(
                _diag("value", "/patch/camera/intent", "未知镜头意图"))
        elif isinstance(shots, list) and shots and isinstance(shots[0], dict):
            # The intent names the framing the brain wants; auto framing still
            # computes the distance from the real bounding box, so this only
            # selects the shot's documented preset.
            shots[0]["preset"] = intent


def _apply_palette(document, patch, diagnostics):
    if not isinstance(patch, dict):
        diagnostics.append(_diag("type", "/patch/palette", "必须是对象"))
        return
    mapping = {
        "primary": "primary_color",
        "secondary": "secondary_color",
        "accent": "accent_color",
    }
    style = document.setdefault("visual_style", {})
    if "preset" in patch:
        if patch["preset"] in STYLE_PRESETS:
            style["preset"] = patch["preset"]
        else:
            diagnostics.append(
                _diag("value", "/patch/palette/preset", "未知风格预设"))
    for key, field in mapping.items():
        if key not in patch:
            continue
        if _is_color(patch[key]):
            style[field] = patch[key]
        else:
            diagnostics.append(_diag(
                "value", "/patch/palette/" + key, "颜色格式错误"))
    for key in patch:
        if key not in mapping and key != "preset":
            diagnostics.append(_diag(
                "patch", "/patch/palette/" + str(key), "不允许的字段"))


def apply_patch(document, patch):
    """Merge a whitelisted patch into a copy of `document`.

    Returns (document, diagnostics). Invalid individual fields are dropped with
    a diagnostic instead of failing the turn: the template itself is valid by
    construction, so the reply can always ship a correct scene.
    """
    merged = copy.deepcopy(document)
    diagnostics = []
    if patch is None:
        return merged, diagnostics
    if not isinstance(patch, dict):
        return merged, [_diag("type", "/patch", "patch 必须是对象")]
    for key in patch:
        if key not in PATCH_KEYS:
            diagnostics.append(_diag(
                "patch", "/patch/" + str(key), "不允许的字段"))
    if "title" in patch:
        title = patch["title"]
        if isinstance(title, str) and title.strip() and len(title) <= 512:
            merged.setdefault("scene", {})["title"] = title.strip()
        else:
            diagnostics.append(
                _diag("value", "/patch/title", "标题为空或过长"))
    if "duration" in patch:
        value = patch["duration"]
        if _is_number(value) and 0.1 <= float(value) <= 600.0:
            merged.setdefault("scene", {})["duration"] = float(value)
        else:
            diagnostics.append(
                _diag("range", "/patch/duration", "0.1..600"))
    if "palette" in patch:
        _apply_palette(merged, patch["palette"], diagnostics)
    if "camera" in patch:
        _apply_camera(merged, patch["camera"], diagnostics)
    if "objects" in patch:
        objects = patch["objects"]
        if not isinstance(objects, dict):
            diagnostics.append(_diag("type", "/patch/objects", "必须是对象"))
        else:
            index = {}
            roles = {}
            for obj in merged.get("objects") or []:
                if not isinstance(obj, dict):
                    continue
                index[obj.get("id")] = obj
                if obj.get("semantic_role"):
                    roles[obj["semantic_role"]] = obj
            for target, fields in objects.items():
                obj = index.get(target) or roles.get(target)
                path = "/patch/objects/" + str(target)
                if obj is None:
                    diagnostics.append(
                        _diag("reference", path, "对象不存在"))
                    continue
                if not isinstance(fields, dict):
                    diagnostics.append(_diag("type", path, "必须是对象"))
                    continue
                _apply_object_patch(obj, fields, path, diagnostics)
    if "emphasis" in patch:
        emphasis = patch["emphasis"]
        if not isinstance(emphasis, list) or not all(
                isinstance(item, str) for item in emphasis):
            diagnostics.append(
                _diag("type", "/patch/emphasis", "必须是字符串数组"))
        elif len(emphasis) > 8:
            diagnostics.append(
                _diag("budget", "/patch/emphasis", "最多 8 个对象"))
        else:
            objects = merged.get("objects") or []
            index = {obj.get("id"): obj for obj in objects
                     if isinstance(obj, dict)}
            roles = {obj.get("semantic_role"): obj for obj in objects
                     if isinstance(obj, dict) and obj.get("semantic_role")}
            for item in emphasis:
                obj = index.get(item) or roles.get(item)
                if obj is None:
                    diagnostics.append(_diag(
                        "reference", "/patch/emphasis", "对象不存在：" + item))
                    continue
                appearance = obj.get("appearance")
                if not isinstance(appearance, dict):
                    appearance = {}
                    obj["appearance"] = appearance
                if appearance.get("mode") in (None, "wireframe"):
                    appearance["mode"] = "wireframe_with_glow"
                appearance.setdefault("glow", 0.8)
    if "annotations" in patch:
        _apply_annotations(merged, patch["annotations"], diagnostics)
    return merged, diagnostics


# --- plan resolution -------------------------------------------------------

def parse_scene_plan(value):
    """Normalize the shapes accepted for a same-turn scene_edit preview.

    Accepted: a full document, or a dict with ``scene_ref`` plus an optional
    ``patch``/``ops``. Canned templates no longer exist, so a bare template id
    is a plan error the bridge reports as a dropped scene, never as a failed
    reply.
    """
    if value is None:
        return None
    if not isinstance(value, dict):
        raise ScenePlanError("场景计划必须是对象")
    if value.get("schema") == SCHEMA_NAME:
        return {"document": value}
    nested = value.get("scene")
    if isinstance(nested, dict) and not value.get("scene_ref"):
        value = nested
    if isinstance(value.get("presentation"), dict):
        return {"document": value["presentation"]}
    plan = {}
    for key in ("scene_ref", "patch", "ops"):
        if key in value:
            plan[key] = value[key]
    if not plan:
        raise ScenePlanError("场景计划缺少 scene_ref/scene")
    return plan


def resolve_plan(plan, scope, handle_directory=None):
    """Turn a plan into a validated presentation document or diagnostics.

    Returns (document, diagnostics, source). `document` is None when the plan
    named no usable scene.
    """
    plan = parse_scene_plan(plan)
    if plan is None:
        return None, [], ""
    diagnostics = []
    if "document" in plan:
        document = copy.deepcopy(plan["document"])
        source = "document"
    elif plan.get("scene_ref"):
        try:
            document, template_id = load_handle(
                plan["scene_ref"], scope, handle_directory)
        except ScenePlanError as error:
            return None, [_diag("reference", "/scene_ref", str(error))], ""
        document = copy.deepcopy(document)
        source = "handle:" + template_id
    else:
        return None, [_diag("required", "/scene", "缺少场景来源")], ""
    if not source.startswith("document"):
        if plan.get("ops") is not None:
            try:
                document = apply_ops(document, plan["ops"])
            except ScenePlanError as error:
                diagnostics.append(_diag("patch", "/ops", str(error)))
        else:
            document, patch_diagnostics = apply_patch(
                document, plan.get("patch"))
            diagnostics.extend(patch_diagnostics)
    diagnostics.extend(validate_document(document))
    if diagnostics:
        # The unpatched handle is valid by construction. When a patch fails,
        # the honest fallback is that handle with its diagnostics logged,
        # never a broken or fabricated scene.
        if plan.get("scene_ref"):
            try:
                base_document, _ = load_handle(
                    plan["scene_ref"], scope, handle_directory)
                fallback = copy.deepcopy(base_document)
                if not validate_document(fallback):
                    return fallback, diagnostics, source + "->handle"
            except ScenePlanError:
                pass
        return None, diagnostics, source
    return document, [], source
