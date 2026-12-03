#!/usr/bin/env python3
"""Bounded per-turn workspace for the Claude Code executor.

The workspace is a private directory shared by two processes:

  bridge (parent)                 Claude Code CLI + klina MCP (children)
  ----------------                ---------------------------------------
  creates the turn directory      cwd == the turn directory
  owns the lifetime lock          reads/writes input, work and output
  records metrics                 imports output files by relative path

Layout:

    <root>/turns/<name>/
        input/          user-originated files (never auto-deleted)
        work/           scratch files
        output/         finished files that may be imported for publishing
        metadata.json   lifecycle state, owner and timestamps
        .lock           held for the life of an active turn

Cleanup is deliberately conservative.  A turn is removed only when all of
these hold: it is owned by this bridge, its process lock is no longer held,
it is older than the retention window, and its input/ directory is empty.
Anything that may contain a user original is kept and audited instead.  The
root, every turn directory and the lock are private (0700/0600).
"""

import calendar
import errno
import fcntl
import hashlib
import json
import os
import re
import shutil
import stat
import sys
import time
import uuid

SCHEMA = "klina.turn_workspace.v1"
OWNER = "klina-bridge"
DEFAULT_RETENTION_SECONDS = 24 * 60 * 60
DEFAULT_MAX_TURNS = 200
MAX_SCOPE_LENGTH = 160
MAX_PATH_DEPTH = 32


class WorkspaceError(Exception):
    """The workspace could not be created or is not safe to use."""


def _env_int(name, default, minimum=1):
    try:
        value = int(os.environ.get(name, str(default)))
    except (TypeError, ValueError):
        return default
    return max(minimum, value)


def retention_seconds():
    return _env_int("KLINA_TURN_WORKSPACE_RETENTION_SECONDS",
                    DEFAULT_RETENTION_SECONDS, 60)


def max_turns():
    return _env_int("KLINA_TURN_WORKSPACE_MAX_TURNS", DEFAULT_MAX_TURNS, 1)


def default_root():
    explicit = os.environ.get("KLINA_TURN_WORKSPACE_ROOT", "").strip()
    if explicit:
        return os.path.abspath(explicit)
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "").strip()
    if runtime:
        return os.path.join(runtime, "workspace")
    home = os.path.expanduser("~")
    if home and home != "~":
        return os.path.join(home, "Library", "Application Support", "Klina",
                            "workspace")
    return "/tmp/klina-workspace"


def _now():
    return time.time()


def _iso(value):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(value))


def _parse_iso(value, fallback):
    if not isinstance(value, str):
        return fallback
    try:
        return calendar.timegm(time.strptime(value, "%Y-%m-%dT%H:%M:%SZ"))
    except (OverflowError, ValueError):
        return fallback


def _safe_component(value):
    """A filesystem-safe, bounded name derived from a turn/session id."""
    text = str(value or "turn")
    text = re.sub(r"[^A-Za-z0-9_.-]+", "-", text).strip(".-")
    if not text:
        text = "turn"
    if len(text) > 72:
        text = text[:48] + "-" + hashlib.sha256(
            value.encode("utf-8", "replace")).hexdigest()[:16]
    return text


def _audit(root, event, **fields):
    """Append a content-free lifecycle record. Never raises."""
    record = {"ts": _iso(_now()), "event": event}
    record.update(fields)
    path = os.path.join(root, ".audit.jsonl")
    try:
        descriptor = os.open(path,
                             os.O_WRONLY | os.O_APPEND | os.O_CREAT,
                             0o600)
        try:
            line = json.dumps(record, ensure_ascii=False,
                              separators=(",", ":")) + "\n"
            os.write(descriptor, line.encode("utf-8"))
        finally:
            os.close(descriptor)
    except OSError as error:
        sys.stderr.write("[workspace] audit write failed: {}\n".format(error))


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


def _read_meta(directory):
    path = os.path.join(directory, "metadata.json")
    try:
        with open(path, encoding="utf-8") as handle:
            value = json.load(handle)
        return value if isinstance(value, dict) else None
    except (OSError, ValueError):
        return None


def _write_meta(workspace, **updates):
    metadata = dict(workspace.metadata)
    metadata.update(updates)
    metadata["updated_at"] = _iso(_now())
    workspace.metadata = metadata
    _atomic_json(os.path.join(workspace.path, "metadata.json"), metadata)


def _open_private_dir(path):
    os.makedirs(path, mode=0o700, exist_ok=True)
    info = os.lstat(path)
    if not stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode):
        raise WorkspaceError("workspace path is not a real directory")
    os.chmod(path, 0o700)
    return path


def _prepare_root(root):
    if not isinstance(root, str) or not os.path.isabs(root):
        raise WorkspaceError("workspace root must be an absolute path")
    root = os.path.abspath(root)
    if root in ("/", os.path.expanduser("~"), "/tmp", "/private/tmp"):
        raise WorkspaceError("workspace root is too broad")
    _open_private_dir(root)
    turns = os.path.join(root, "turns")
    _open_private_dir(turns)
    return root, turns


def _lock_held(path):
    """True when another process holds the turn's lifetime lock."""
    lock_path = os.path.join(path, ".lock")
    try:
        descriptor = os.open(lock_path, os.O_RDWR)
    except OSError:
        return False
    try:
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            if error.errno in (errno.EACCES, errno.EAGAIN):
                return True
            return False
        try:
            fcntl.flock(descriptor, fcntl.LOCK_UN)
        except OSError:
            pass
        return False
    finally:
        os.close(descriptor)


def _has_entries(path):
    try:
        with os.scandir(path) as entries:
            return any(True for _ in entries)
    except OSError:
        return False


def _tree_stats(path):
    files = 0
    total = 0
    try:
        for base, directories, names in os.walk(path, followlinks=False):
            # Never descend into a symlink, even if os.walk offers it.
            directories[:] = [
                name for name in directories
                if not os.path.islink(os.path.join(base, name))
            ]
            for name in names:
                target = os.path.join(base, name)
                try:
                    info = os.lstat(target)
                except OSError:
                    continue
                if stat.S_ISREG(info.st_mode):
                    files += 1
                    total += info.st_size
    except OSError:
        pass
    return {"files": files, "bytes": total}


def _owns(metadata):
    return isinstance(metadata, dict) and metadata.get("owner") == OWNER


def _remove_turn(root, directory, metadata):
    stats = _tree_stats(directory)
    try:
        shutil.rmtree(directory)
    except OSError as error:
        _audit(root, "workspace_cleanup_failed",
               directory=os.path.basename(directory),
               error=error.strerror or "unknown")
        return False
    _audit(root, "workspace_cleanup",
           directory=os.path.basename(directory),
           turn_id=metadata.get("turn_id"),
           files=stats["files"], bytes=stats["bytes"],
           retention_seconds=metadata.get("retention_seconds"))
    return True


def sweep(root=None, now=None, retention=None, maximum=None):
    """Recover abandoned turns and bound retained workspace size.

    Returns a summary dict.  It never deletes a turn whose input/ has any
    entry, an active lock, or metadata not written by this bridge.
    """
    root, turns = _prepare_root(root or default_root())
    now = _now() if now is None else now
    retention = retention_seconds() if retention is None else max(60, retention)
    maximum = max_turns() if maximum is None else max(1, maximum)
    summary = {"scanned": 0, "recovered": 0, "deleted": 0, "kept": 0,
               "user_originals": 0, "failed": 0}
    try:
        names = sorted(os.listdir(turns))
    except OSError:
        names = []
    for name in names:
        directory = os.path.join(turns, name)
        try:
            info = os.lstat(directory)
        except OSError:
            continue
        if not stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode):
            continue
        metadata = _read_meta(directory)
        if not _owns(metadata):
            continue
        summary["scanned"] += 1
        if _lock_held(directory):
            summary["kept"] += 1
            continue
        if metadata.get("status") == "active":
            metadata["status"] = "abandoned"
            metadata["recovered_at"] = _iso(now)
            metadata["updated_at"] = _iso(now)
            try:
                _atomic_json(os.path.join(directory, "metadata.json"),
                             metadata)
            except OSError:
                pass
            summary["recovered"] += 1
            _audit(root, "workspace_recovered",
                   directory=name, turn_id=metadata.get("turn_id"))
            # Give an abandoned turn the full retention window from now.
            metadata["updated_at"] = _iso(now)
        updated = _parse_iso(metadata.get("updated_at"), info.st_mtime)
        if now - updated < retention:
            summary["kept"] += 1
            continue
        if _has_entries(os.path.join(directory, "input")):
            summary["user_originals"] += 1
            _audit(root, "workspace_cleanup_skipped",
                   directory=name, turn_id=metadata.get("turn_id"),
                   reason="user_originals")
            continue
        if _remove_turn(root, directory, metadata):
            summary["deleted"] += 1
        else:
            summary["failed"] += 1

    # Hard cap, oldest first.  This is what prevents unbounded growth; user
    # originals still win over the cap and are reported instead of deleted.
    remaining = []
    try:
        for name in os.listdir(turns):
            directory = os.path.join(turns, name)
            try:
                info = os.lstat(directory)
            except OSError:
                continue
            if not stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode):
                continue
            metadata = _read_meta(directory)
            if _owns(metadata):
                remaining.append((info.st_mtime, directory, metadata))
    except OSError:
        remaining = []
    need = len(remaining) - maximum
    if need > 0:
        # Keep walking after a skipped user original: skipping one must not
        # stop the cap from removing other empty turns.
        for _, directory, metadata in sorted(remaining):
            if need <= 0:
                break
            if _lock_held(directory):
                continue
            if _has_entries(os.path.join(directory, "input")):
                summary["user_originals"] += 1
                _audit(root, "workspace_quota_skip",
                       directory=os.path.basename(directory),
                       turn_id=metadata.get("turn_id"),
                       reason="user_originals")
                continue
            if _remove_turn(root, directory, metadata):
                summary["deleted"] += 1
                need -= 1
            else:
                summary["failed"] += 1
    return summary


class TurnWorkspace:
    """One live turn.  The lock is held until finish() is called."""

    def __init__(self, root, path, metadata, lock_descriptor):
        self.root = root
        self.path = path
        self.metadata = metadata
        self._lock_descriptor = lock_descriptor
        self._finished = False

    @property
    def input_dir(self):
        return os.path.join(self.path, "input")

    @property
    def work_dir(self):
        return os.path.join(self.path, "work")

    @property
    def output_dir(self):
        return os.path.join(self.path, "output")

    def snapshot(self):
        return {
            "input": _tree_stats(self.input_dir),
            "work": _tree_stats(self.work_dir),
            "output": _tree_stats(self.output_dir),
        }

    def finish(self, status="completed", error=None):
        """Record the terminal state and release the active lock once."""
        if self._finished:
            return
        self._finished = True
        updates = {"status": status, "finished_at": _iso(_now())}
        if error:
            updates["error"] = str(error)[:200]
        try:
            _write_meta(self, **updates)
        except OSError:
            pass
        _audit(self.root, "workspace_finish", turn_id=self.metadata.get(
            "turn_id"), session_id=self.metadata.get("session_id"),
            status=status, directory=os.path.basename(self.path))
        descriptor = self._lock_descriptor
        self._lock_descriptor = None
        if descriptor is not None:
            try:
                fcntl.flock(descriptor, fcntl.LOCK_UN)
            except OSError:
                pass
            try:
                os.close(descriptor)
            except OSError:
                pass

    def __enter__(self):
        return self

    def __exit__(self, kind, value, traceback):
        self.finish("failed" if kind is not None else "completed",
                    type(value).__name__ if value is not None else None)
        return False


def create(root=None, scope="", session_id="", turn_id="",
           retention=None):
    """Create one private turn directory and hold its lifetime lock."""
    root, turns = _prepare_root(root or default_root())
    sweep(root)
    scope = str(scope or turn_id or "turn")
    if len(scope) > MAX_SCOPE_LENGTH:
        scope = scope[:MAX_SCOPE_LENGTH]
    base = _safe_component(scope)
    directory = None
    for attempt in range(8):
        name = base if attempt == 0 else "{}-{}".format(
            base, uuid.uuid4().hex[:8])
        candidate = os.path.join(turns, name)
        try:
            os.mkdir(candidate, 0o700)
            directory = candidate
            break
        except FileExistsError:
            continue
        except OSError as error:
            raise WorkspaceError(
                "workspace directory could not be created: {}".format(
                    error.strerror or "unknown"))
    if directory is None:
        raise WorkspaceError("workspace directory name is already in use")
    os.chmod(directory, 0o700)
    lock_descriptor = None
    try:
        lock_path = os.path.join(directory, ".lock")
        lock_descriptor = os.open(
            lock_path, os.O_RDWR | os.O_CREAT | os.O_EXCL, 0o600)
        try:
            fcntl.flock(lock_descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            raise WorkspaceError(
                "workspace lifetime lock is unavailable: {}".format(
                    error.strerror or "unknown"))
        for name in ("input", "work", "output"):
            os.mkdir(os.path.join(directory, name), 0o700)
        now = _now()
        metadata = {
            "schema": SCHEMA,
            "owner": OWNER,
            "turn_id": str(turn_id or scope)[:MAX_SCOPE_LENGTH],
            "session_id": str(session_id)[:MAX_SCOPE_LENGTH],
            "created_at": _iso(now),
            "updated_at": _iso(now),
            "status": "active",
            "pid": os.getpid(),
            "retention_seconds": (
                retention_seconds() if retention is None
                else max(60, retention)),
            "paths": {"input": "input", "work": "work", "output": "output"},
        }
        workspace = TurnWorkspace(root, directory, metadata,
                                  lock_descriptor)
        _atomic_json(os.path.join(directory, "metadata.json"), metadata)
        _audit(root, "workspace_create",
               turn_id=metadata["turn_id"],
               session_id=metadata["session_id"],
               directory=os.path.basename(directory))
        return workspace
    except BaseException:
        if lock_descriptor is not None:
            try:
                os.close(lock_descriptor)
            except OSError:
                pass
        shutil.rmtree(directory, ignore_errors=True)
        raise


def workspace_only_path(root, relative):
    """Cheap containment check used by callers before opening.

    The import path in klina_mcp.py additionally walks every component with
    O_NOFOLLOW; this function is not the security boundary by itself.
    """
    if not isinstance(relative, str) or not relative:
        return False
    if relative.startswith("/") or "\\" in relative or "\x00" in relative:
        return False
    parts = relative.split("/")
    if len(parts) > MAX_PATH_DEPTH:
        return False
    if any(part in ("", ".", "..") for part in parts):
        return False
    try:
        resolved = os.path.realpath(os.path.join(root, relative))
        return os.path.commonpath([os.path.realpath(root), resolved]) == \
            os.path.realpath(root)
    except (OSError, ValueError):
        return False
