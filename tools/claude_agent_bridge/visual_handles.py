#!/usr/bin/env python3
"""Bounded, turn-scoped handles for large visual tool results.

The model should not have to pull a multi-megabyte screenshot back into its
context just to answer a question about one region of it.  This module keeps
the original under the turn workspace and hands the model a small handle plus
a thumbnail; a crop reads only the region it asked for.

Security boundaries (all fail closed):

* only regular files under ``input/``, ``work/`` or ``output/`` of the current
  turn workspace are accepted;
* absolute paths, ``..``, symlinks, hard links, FIFOs/devices and files owned
  by another uid are rejected;
* the original is copied read-only and never modified; crops write new files;
* every handle is bound to the workspace's session_id/turn_id and expires with
  the workspace.

Image decoding uses the host's ``sips`` (macOS).  There is no network access
and no external image service.  When ``sips`` is unavailable the module fails
closed with a clear error instead of returning a fabricated preview.
"""

import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import time
import uuid

SCHEMA = "klina.visual_handle.v1"
HANDLE_PREFIX = "vis_"
MAX_HANDLES_PER_TURN = 8
MAX_IMAGE_BYTES = 16 * 1024 * 1024
MAX_TOTAL_BYTES = 64 * 1024 * 1024
DEFAULT_MAX_EDGE = 1024
MAX_MAX_EDGE = 1600
DEFAULT_TTL_SECONDS = 24 * 60 * 60
SIPS_TIMEOUT_SECONDS = 10.0

_HANDLE_RE = re.compile(r"^vis_[0-9a-f]{16}$")
_ALLOWED_SOURCES = ("input", "work", "output")
_MIME_BY_MAGIC = (
    (b"\xff\xd8\xff", "image/jpeg", ".jpg"),
    (b"\x89PNG\r\n\x1a\n", "image/png", ".png"),
    (b"GIF87a", "image/gif", ".gif"),
    (b"GIF89a", "image/gif", ".gif"),
)


class VisualHandleError(Exception):
    """A handle operation was refused or could not be completed safely."""


def enabled():
    return os.environ.get("KLINA_VISUAL_HANDLES", "0").strip() == "1"


def _now():
    return time.time()


def _workspace_root(explicit=None):
    root = explicit or os.environ.get("KLINA_TURN_WORKSPACE", "")
    if not root:
        raise VisualHandleError(
            "no turn workspace; visual handles require an active turn")
    root = os.path.abspath(root)
    info = os.lstat(root)
    if not stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode):
        raise VisualHandleError("turn workspace is not a real directory")
    if info.st_uid != os.getuid():
        raise VisualHandleError("turn workspace is owned by another user")
    return root


def _store_root(workspace):
    path = os.path.join(workspace, "tool-results")
    try:
        os.makedirs(path, mode=0o700, exist_ok=True)
    except OSError as error:
        raise VisualHandleError(
            "cannot create tool-results directory: {}".format(error))
    info = os.lstat(path)
    if not stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode):
        raise VisualHandleError("tool-results is not a real directory")
    os.chmod(path, 0o700)
    return path


def _turn_metadata(workspace):
    path = os.path.join(workspace, "metadata.json")
    try:
        with open(path, encoding="utf-8") as handle:
            value = json.load(handle)
    except (OSError, ValueError):
        return {}
    return value if isinstance(value, dict) else {}


def _relative(workspace, path):
    try:
        common = os.path.commonpath([os.path.realpath(workspace),
                                     os.path.realpath(path)])
    except ValueError:
        raise VisualHandleError("path is outside the turn workspace")
    if common != os.path.realpath(workspace):
        raise VisualHandleError("path is outside the turn workspace")
    return os.path.relpath(os.path.realpath(path), os.path.realpath(workspace))


def _check_source(workspace, relative):
    if not isinstance(relative, str) or not relative:
        raise VisualHandleError("path must be a non-empty string")
    if os.path.isabs(relative) or relative.startswith("~"):
        raise VisualHandleError("path must be relative to the turn workspace")
    normalized = os.path.normpath(relative)
    if normalized == ".." or normalized.startswith(".." + os.sep):
        raise VisualHandleError("path may not escape the turn workspace")
    first = normalized.split(os.sep, 1)[0]
    if first not in _ALLOWED_SOURCES:
        raise VisualHandleError(
            "path must be under input/, work/ or output/")
    path = os.path.join(workspace, normalized)
    try:
        info = os.lstat(path)
    except OSError as error:
        raise VisualHandleError("cannot stat image: {}".format(error))
    if stat.S_ISLNK(info.st_mode):
        raise VisualHandleError("symlinks are not accepted")
    if not stat.S_ISREG(info.st_mode):
        raise VisualHandleError("only regular files are accepted")
    if info.st_nlink != 1:
        raise VisualHandleError("hard-linked files are not accepted")
    if info.st_uid != os.getuid():
        raise VisualHandleError("file is owned by another user")
    if info.st_size <= 0:
        raise VisualHandleError("image is empty")
    if info.st_size > MAX_IMAGE_BYTES:
        raise VisualHandleError(
            "image is {} bytes; the limit is {}".format(
                info.st_size, MAX_IMAGE_BYTES))
    real = os.path.realpath(path)
    if _relative(workspace, real) != os.path.relpath(real,
                                                     os.path.realpath(workspace)):
        raise VisualHandleError("path is outside the turn workspace")
    return real, info.st_size


def _mime_of(path):
    try:
        with open(path, "rb") as handle:
            head = handle.read(16)
    except OSError as error:
        raise VisualHandleError("cannot read image: {}".format(error))
    for magic, mime, suffix in _MIME_BY_MAGIC:
        if head.startswith(magic):
            return mime, suffix
    if head[:4] == b"RIFF" and head[8:12] == b"WEBP":
        return "image/webp", ".webp"
    raise VisualHandleError(
        "unsupported image format; expected PNG, JPEG, WebP or GIF")


def _sha256(path):
    digest = hashlib.sha256()
    try:
        with open(path, "rb") as handle:
            for chunk in iter(lambda: handle.read(1024 * 1024), b""):
                digest.update(chunk)
    except OSError as error:
        raise VisualHandleError("cannot hash image: {}".format(error))
    return digest.hexdigest()


def _sips_available():
    return shutil.which("sips") is not None


def _sips(*arguments, timeout=SIPS_TIMEOUT_SECONDS):
    binary = shutil.which("sips")
    if not binary:
        raise VisualHandleError("sips is not available on this host")
    try:
        completed = subprocess.run(
            [binary] + list(arguments),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=timeout, check=False)
    except (OSError, subprocess.SubprocessError) as error:
        raise VisualHandleError("sips failed: {}".format(error))
    if completed.returncode != 0:
        message = (completed.stderr or completed.stdout).decode(
            "utf-8", "replace").strip()
        raise VisualHandleError(
            "sips rejected the image: {}".format(message[-300:]))
    return completed.stdout.decode("utf-8", "replace")


def _dimensions(path):
    output = _sips("-g", "pixelWidth", "-g", "pixelHeight", path)
    width = height = None
    for line in output.splitlines():
        line = line.strip()
        if line.startswith("pixelWidth:"):
            width = int(line.split(":", 1)[1].strip())
        elif line.startswith("pixelHeight:"):
            height = int(line.split(":", 1)[1].strip())
    if not width or not height:
        raise VisualHandleError("could not read image dimensions")
    return width, height


def _resize(source, destination, max_edge):
    if not isinstance(max_edge, int) or isinstance(max_edge, bool):
        raise VisualHandleError("max_edge must be an integer")
    if not 64 <= max_edge <= MAX_MAX_EDGE:
        raise VisualHandleError(
            "max_edge must be between 64 and {}".format(MAX_MAX_EDGE))
    directory = os.path.dirname(destination)
    os.makedirs(directory, mode=0o700, exist_ok=True)
    temporary = destination + ".tmp"
    try:
        _sips("-Z", str(max_edge), "-s", "format", "jpeg",
              "-s", "formatOptions", "72", source, "--out", temporary)
        os.replace(temporary, destination)
        os.chmod(destination, 0o600)
    finally:
        try:
            os.unlink(temporary)
        except OSError:
            pass
    return os.path.getsize(destination)


def _read_bytes(path, limit):
    try:
        with open(path, "rb") as handle:
            data = handle.read(limit + 1)
    except OSError as error:
        raise VisualHandleError("cannot read preview: {}".format(error))
    if len(data) > limit:
        raise VisualHandleError("preview exceeds the returned byte budget")
    return data


def _metadata_path(store, handle):
    return os.path.join(store, handle, "metadata.json")


def _atomic_json(path, payload):
    temporary = "{}.{}.tmp".format(path, uuid.uuid4().hex)
    descriptor = os.open(temporary,
                         os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            json.dump(payload, handle, ensure_ascii=False, indent=2)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, path)
    finally:
        try:
            os.unlink(temporary)
        except OSError:
            pass


def _usage(store):
    count = 0
    total = 0
    try:
        entries = os.scandir(store)
    except OSError as error:
        raise VisualHandleError("cannot list tool-results: {}".format(error))
    with entries:
        for entry in entries:
            if not entry.is_dir(follow_symlinks=False):
                continue
            if not _HANDLE_RE.match(entry.name):
                continue
            count += 1
            with os.scandir(entry.path) as children:
                for child in children:
                    if child.is_file(follow_symlinks=False):
                        total += child.stat(follow_symlinks=False).st_size
    return count, total


def _audit(store, event, **fields):
    record = {"ts": _now(), "event": event}
    record.update(fields)
    path = os.path.join(store, ".audit.jsonl")
    try:
        descriptor = os.open(path,
                             os.O_WRONLY | os.O_APPEND | os.O_CREAT,
                             0o600)
        try:
            os.write(descriptor,
                     (json.dumps(record, ensure_ascii=False) + "\n")
                     .encode("utf-8"))
        finally:
            os.close(descriptor)
    except OSError:
        pass


def cleanup(workspace=None, ttl_seconds=DEFAULT_TTL_SECONDS):
    """Remove expired handles. Never touches anything outside tool-results."""
    try:
        store = _store_root(_workspace_root(workspace))
    except (VisualHandleError, OSError):
        return 0
    removed = 0
    cutoff = _now() - max(60.0, float(ttl_seconds))
    try:
        entries = list(os.scandir(store))
    except OSError:
        return 0
    for entry in entries:
        if not entry.is_dir(follow_symlinks=False):
            continue
        if not _HANDLE_RE.match(entry.name):
            continue
        metadata = _load_metadata_path(_metadata_path(store, entry.name))
        created = metadata.get("created_at") if metadata else None
        if not isinstance(created, (int, float)):
            continue
        if created > cutoff:
            continue
        shutil.rmtree(entry.path, ignore_errors=True)
        removed += 1
    if removed:
        _audit(store, "cleanup", removed=removed)
    return removed


def _load_metadata_path(path):
    try:
        with open(path, encoding="utf-8") as handle:
            value = json.load(handle)
    except (OSError, ValueError):
        return None
    return value if isinstance(value, dict) else None


def _handle_dir(store, handle):
    if not isinstance(handle, str) or not _HANDLE_RE.match(handle):
        raise VisualHandleError("invalid visual handle")
    directory = os.path.join(store, handle)
    try:
        info = os.lstat(directory)
    except OSError:
        raise VisualHandleError("handle_not_found; call visual_inspect again")
    if stat.S_ISLNK(info.st_mode) or not stat.S_ISDIR(info.st_mode):
        raise VisualHandleError("handle directory is not a real directory")
    if info.st_uid != os.getuid():
        raise VisualHandleError("handle directory is owned by another user")
    return directory


def _load_metadata(store, handle):
    directory = _handle_dir(store, handle)
    path = os.path.join(directory, "metadata.json")
    try:
        info = os.lstat(path)
    except OSError:
        raise VisualHandleError("handle_not_found; call visual_inspect again")
    if stat.S_ISLNK(info.st_mode) or not stat.S_ISREG(info.st_mode):
        raise VisualHandleError("handle metadata is not a regular file")
    metadata = _load_metadata_path(path)
    if metadata is None:
        raise VisualHandleError("handle metadata is unreadable")
    if metadata.get("handle") != handle:
        raise VisualHandleError("handle metadata does not match its directory")
    return metadata


def _handle_file(root, directory, relative):
    if not isinstance(relative, str) or not relative:
        raise VisualHandleError("handle path is missing")
    path = os.path.realpath(os.path.join(root, relative))
    try:
        common = os.path.commonpath([os.path.realpath(directory), path])
    except ValueError:
        raise VisualHandleError("handle path is outside its directory")
    if common != os.path.realpath(directory):
        raise VisualHandleError("handle path is outside its directory")
    try:
        info = os.lstat(path)
    except OSError:
        raise VisualHandleError("handle file is missing")
    if stat.S_ISLNK(info.st_mode) or not stat.S_ISREG(info.st_mode):
        raise VisualHandleError("handle file is not a regular file")
    if info.st_uid != os.getuid():
        raise VisualHandleError("handle file is owned by another user")
    return path


def inspect(path, workspace=None, max_edge=DEFAULT_MAX_EDGE):
    """Copy one workspace image into a handle and return metadata + preview."""
    root = _workspace_root(workspace)
    store = _store_root(root)
    cleanup(root)
    relative = path
    source, size = _check_source(root, relative)
    mime, suffix = _mime_of(source)
    width, height = _dimensions(source)
    count, total = _usage(store)
    if count >= MAX_HANDLES_PER_TURN:
        raise VisualHandleError(
            "visual handle budget spent ({} per turn)".format(
                MAX_HANDLES_PER_TURN))
    if total + size > MAX_TOTAL_BYTES:
        raise VisualHandleError(
            "visual store budget spent ({} bytes per turn)".format(
                MAX_TOTAL_BYTES))
    handle = HANDLE_PREFIX + uuid.uuid4().hex[:16]
    directory = os.path.join(store, handle)
    os.makedirs(directory, mode=0o700)
    original = os.path.join(directory, "original" + suffix)
    try:
        shutil.copyfile(source, original)
        os.chmod(original, 0o400)
        digest = _sha256(original)
        preview = os.path.join(directory, "preview.jpg")
        preview_bytes = _resize(original, preview, max_edge)
    except Exception:
        shutil.rmtree(directory, ignore_errors=True)
        raise
    turn = _turn_metadata(root)
    metadata = {
        "schema": SCHEMA,
        "handle": handle,
        "kind": "image",
        "mime": mime,
        "width": width,
        "height": height,
        "original_bytes": size,
        "thumb_bytes": preview_bytes,
        "sha256": digest,
        "created_at": _now(),
        "expires_at": _now() + DEFAULT_TTL_SECONDS,
        "session_id": str(turn.get("session_id") or "")[:160],
        "turn_id": str(turn.get("turn_id") or "")[:160],
        "source": _relative(root, source),
        "original_path": os.path.relpath(original, root),
        "preview_path": os.path.relpath(preview, root),
        "regions": [],
    }
    _atomic_json(_metadata_path(store, handle), metadata)
    _audit(store, "inspect", handle=handle, original_bytes=size,
           preview_bytes=preview_bytes)
    return metadata, preview


def info(handle, workspace=None):
    root = _workspace_root(workspace)
    store = _store_root(root)
    metadata = _load_metadata(store, handle)
    return {
        "handle": metadata["handle"],
        "mime": metadata.get("mime"),
        "width": metadata.get("width"),
        "height": metadata.get("height"),
        "original_bytes": metadata.get("original_bytes"),
        "thumb_bytes": metadata.get("thumb_bytes"),
        "created_at": metadata.get("created_at"),
        "expires_at": metadata.get("expires_at"),
        "regions": len(metadata.get("regions") or []),
    }


def crop(handle, x, y, width, height, workspace=None,
         max_edge=DEFAULT_MAX_EDGE):
    root = _workspace_root(workspace)
    store = _store_root(root)
    metadata = _load_metadata(store, handle)
    if any(isinstance(value, bool) or not isinstance(value, int)
           for value in (x, y, width, height)):
        raise VisualHandleError("crop rectangle must be four integers")
    if x < 0 or y < 0 or width <= 0 or height <= 0:
        raise VisualHandleError("crop rectangle must be positive")
    image_width = metadata.get("width")
    image_height = metadata.get("height")
    if not isinstance(image_width, int) or not isinstance(image_height, int):
        raise VisualHandleError("handle has no recorded dimensions")
    if x + width > image_width or y + height > image_height:
        raise VisualHandleError(
            "crop rectangle exceeds the {}x{} image".format(
                image_width, image_height))
    handle_dir = _handle_dir(store, handle)
    original = _handle_file(root, handle_dir,
                            metadata.get("original_path"))
    if not os.path.isfile(original):
        raise VisualHandleError("original is missing; call visual_inspect again")
    region_id = uuid.uuid4().hex[:12]
    directory = os.path.join(store, handle, "regions")
    os.makedirs(directory, mode=0o700, exist_ok=True)
    cropped = os.path.join(directory, region_id + "-crop.jpg")
    preview = os.path.join(directory, region_id + ".jpg")
    try:
        _sips("-c", str(height), str(width),
              "--cropOffset", str(y), str(x), original, "--out", cropped)
        preview_bytes = _resize(cropped, preview, max_edge)
        os.unlink(cropped)
    except Exception:
        for path in (cropped, preview):
            try:
                os.unlink(path)
            except OSError:
                pass
        raise
    region = {
        "region_id": region_id,
        "x": x, "y": y, "width": width, "height": height,
        "bytes": preview_bytes,
        "path": os.path.relpath(preview, root),
        "created_at": _now(),
    }
    regions = list(metadata.get("regions") or [])
    regions.append(region)
    metadata["regions"] = regions[-64:]
    _atomic_json(_metadata_path(store, handle), metadata)
    _audit(store, "crop", handle=handle, region_id=region_id,
           width=width, height=height, preview_bytes=preview_bytes)
    return metadata, region, preview


def read_preview(metadata, path, limit=256 * 1024):
    data = _read_bytes(path, limit)
    if len(data) > limit:
        raise VisualHandleError("preview exceeds the returned byte budget")
    return data
