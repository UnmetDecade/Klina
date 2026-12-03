#!/usr/bin/env python3
"""Visual Project Library: a rebuildable index over published artifacts.

The library is not a second file store. Artifact directories and their
``display.manifest.json`` stay the authoritative, immutable record; this module
only derives a searchable SQLite index from them. The index never lives inside
``klina.db`` and never replaces or edits artifact files.

Single-writer rule: only this module writes ``visual_project_index.sqlite3``.
The publisher calls :func:`record_publication` after a successful commit; read
paths call :meth:`VisualProjectLibrary.sync` to upsert manifests that appeared
outside this process. MCP handlers and future adapters call this service; they
do not maintain their own index.

Protocol identifier: ``klina.visual-project.v1``.
"""

import fcntl
import hashlib
import json
import os
import sqlite3
import sys
import time
from contextlib import contextmanager

PROTOCOL = "klina.visual-project.v1"
METADATA_SCHEMA = "klina.visual-project.v1"
INDEX_SCHEMA_VERSION = 2
AVAILABILITY_NOTE = (
    "available means the artifact manifest is readable. File bytes are not "
    "trusted from the index: visual_project_read_file re-verifies every "
    "listed file's path, symlinks, size and SHA-256.")

MAX_MANIFEST_BYTES = 32 * 1024
MAX_SUMMARY = 400
MAX_DESCRIPTION = 2000
MAX_TAG_ITEMS = 12
MAX_TAG_LENGTH = 48
MAX_LIST_LIMIT = 50
LIFECYCLE_ACTIONS = ("archive", "restore", "trash", "restore_from_trash")
LIFECYCLE_STATES = ("active", "archived", "trashed", "purging", "purged")
# How long a writer waits for the cross-process index lock before reporting
# index_busy. Reindex reads every manifest, so a publication can briefly wait.
WRITE_LOCK_TIMEOUT_SECONDS = 30.0


def display_root():
    """Mirror artifacts::DefaultDisplayRoot and the MCP display tools."""
    explicit = os.environ.get("KLINA_DISPLAY_ROOT", "").strip()
    if explicit:
        return explicit
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "").strip()
    if runtime:
        return os.path.join(runtime, "display")
    home = os.path.expanduser("~")
    if home and home != "~":
        return os.path.join(home, "Library", "Application Support", "Klina",
                            "display")
    return "/tmp/klina-display"


def index_path():
    """The derived index never shares storage with klina.db or artifacts."""
    explicit = os.environ.get("KLINA_VISUAL_INDEX", "").strip()
    if explicit:
        return explicit
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "").strip()
    if runtime:
        return os.path.join(runtime, "visual_project_index.sqlite3")
    home = os.path.expanduser("~")
    if home and home != "~":
        return os.path.join(home, "Library", "Application Support", "Klina",
                            "visual_project_index.sqlite3")
    return "/tmp/klina-visual-project-index.sqlite3"


def _bounded(value, limit):
    if not isinstance(value, str):
        return ""
    # Control characters never belong in metadata and would break logs or
    # terminal output; they are stripped rather than escaped.
    cleaned = "".join(ch for ch in value
                      if ch >= " " and ch != "\x7f").strip()
    return cleaned[:limit]


def _string_list(value):
    if isinstance(value, str):
        value = [value]
    if not isinstance(value, list):
        return []
    result = []
    for item in value:
        text = _bounded(item, MAX_TAG_LENGTH)
        if text and text not in result:
            result.append(text)
        if len(result) >= MAX_TAG_ITEMS:
            break
    return result


MAX_THIRD_PARTY_ASSETS = 32


def _third_party_assets(manifest):
    """Bounded inventory copied from the manifest, never invented.

    Legacy manifests have no inventory; they report an empty list. The model's
    per-record license is a declaration, so verification is always
    ``unverified`` here regardless of what the manifest claims.
    """
    value = manifest.get("third_party_assets")
    if not isinstance(value, list):
        return []
    records = []
    for item in value[:MAX_THIRD_PARTY_ASSETS]:
        if not isinstance(item, dict):
            continue
        record = {
            "name": _bounded(item.get("name"), 160),
            "kind": _bounded(item.get("kind"), 40),
            "source": _bounded(item.get("source"), 300),
            "license": _bounded(item.get("license"), 80),
            "version": _bounded(item.get("version"), 80),
            "sha256": _bounded(item.get("sha256"), 64).lower(),
            "modified": _bounded(item.get("modified"), 160),
            "usage": _bounded(item.get("usage"), 200),
            "verification": "unverified",
        }
        if record["name"] or record["source"]:
            records.append(record)
    return records


def _project_origin(manifest):
    value = manifest.get("project_origin")
    if not isinstance(value, dict):
        return {}
    origin = {}
    for key in ("declared_by", "project_source", "distribution_review",
                "verification"):
        text = _bounded(value.get(key), 80)
        if text:
            origin[key] = text
    if isinstance(value.get("includes_third_party_assets"), bool):
        origin["includes_third_party_assets"] = value[
            "includes_third_party_assets"]
    return origin


def _safe_artifact_id(value):
    if not isinstance(value, str) or not value or len(value) > 96:
        return ""
    if value.startswith("."):
        return ""
    for character in value:
        if not (character.isalnum() or character in "-_."):
            return ""
    return value


def _manifest_row(manifest, mtime=0.0):
    """Derive one index row from an authoritative manifest dictionary."""
    artifact_id = _safe_artifact_id(manifest.get("artifact_id"))
    if not artifact_id:
        return None
    files = manifest.get("files")
    if not isinstance(files, list):
        files = []
    total = 0
    for item in files:
        if isinstance(item, dict):
            size = item.get("bytes")
            if isinstance(size, int) and not isinstance(size, bool) and size > 0:
                total += size
    license_summary = manifest.get("license_summary")
    if not isinstance(license_summary, dict):
        license_summary = {}
    domain_tags = _string_list(manifest.get("domain_tags"))
    keywords = _string_list(manifest.get("keywords"))
    title = _bounded(manifest.get("title"), 120)
    summary = _bounded(manifest.get("summary"), MAX_SUMMARY)
    description = _bounded(manifest.get("description"), MAX_DESCRIPTION)
    search_text = " ".join(
        [title, summary, description] + domain_tags + keywords).lower()
    third_party = _third_party_assets(manifest)
    return {
        "artifact_id": artifact_id,
        "version": _bounded(manifest.get("version"), 32),
        "title": title,
        "summary": summary,
        "description": description,
        "kind": _bounded(manifest.get("kind"), 32),
        "backend": _bounded(manifest.get("backend"), 32),
        "technology": _bounded(manifest.get("technology"), 64),
        "domain_tags": json.dumps(domain_tags, ensure_ascii=False),
        "keywords": json.dumps(keywords, ensure_ascii=False),
        "source_model": _bounded(manifest.get("source_model"), 120),
        "source_executor": _bounded(manifest.get("source_executor"), 120),
        "task_id": _bounded(manifest.get("task_id"), 160),
        "original_request_ref": _bounded(
            manifest.get("original_request_ref"), 300),
        "parent_artifact_id": _safe_artifact_id(
            manifest.get("parent_artifact_id")),
        "parent_version": _bounded(manifest.get("parent_version"), 32),
        "content_hash": _bounded(manifest.get("content_hash"), 64),
        "entry": _bounded(manifest.get("entry"), 256),
        "file_count": len(files),
        "total_bytes": total,
        "created_at": (float(manifest.get("created_at"))
                       if isinstance(manifest.get("created_at"),
                                     (int, float))
                       and not isinstance(manifest.get("created_at"), bool)
                       else 0.0),
        "manifest_mtime": float(mtime),
        "visual_prompt_version": _bounded(
            manifest.get("visual_prompt_version"), 120),
        "visual_prompt_hash": _bounded(
            manifest.get("visual_prompt_hash"), 64),
        "license_status": _bounded(license_summary.get("status"), 32)
        or "unknown",
        "license_summary": _bounded(license_summary.get("summary"), 500),
        "metadata_schema": _bounded(
            manifest.get("metadata_schema"), 64) or "legacy",
        "third_party_json": json.dumps(third_party, ensure_ascii=False),
        "third_party_count": len(third_party),
        "search_text": search_text,
    }


def _public(row):
    """Return the low-token summary shape used by search and recent."""
    return {
        "artifact_id": row["artifact_id"],
        "version": row["version"],
        "title": row["title"],
        "summary": row["summary"],
        "domain_tags": json.loads(row["domain_tags"] or "[]"),
        "keywords": json.loads(row["keywords"] or "[]"),
        "technology": row["technology"],
        "backend": row["backend"],
        "kind": row["kind"],
        "created_at": row["created_at"],
        "last_used_at": row["last_used_at"],
        "parent_artifact_id": row["parent_artifact_id"],
        "visual_prompt_version": row["visual_prompt_version"],
        "license_status": row["license_status"],
        "third_party_count": row["third_party_count"],
        "lifecycle_state": (row["lifecycle_state"]
                            if "lifecycle_state" in row.keys()
                            else "active"),
        "available": row["available"],
    }


class VisualProjectLibrary:
    def __init__(self, root=None, path=None):
        self.root = root or display_root()
        self.path = path or index_path()

    # -- storage -----------------------------------------------------------
    def _connect(self):
        directory = os.path.dirname(self.path)
        if directory:
            os.makedirs(directory, mode=0o700, exist_ok=True)
        connection = sqlite3.connect(self.path, timeout=10.0)
        connection.row_factory = sqlite3.Row
        connection.execute("PRAGMA journal_mode=WAL")
        connection.execute("PRAGMA synchronous=NORMAL")
        connection.executescript(
            """
            CREATE TABLE IF NOT EXISTS meta (
                key TEXT PRIMARY KEY,
                value TEXT NOT NULL
            );
            CREATE TABLE IF NOT EXISTS projects (
                artifact_id TEXT PRIMARY KEY,
                version TEXT NOT NULL DEFAULT '',
                title TEXT NOT NULL DEFAULT '',
                summary TEXT NOT NULL DEFAULT '',
                description TEXT NOT NULL DEFAULT '',
                kind TEXT NOT NULL DEFAULT '',
                backend TEXT NOT NULL DEFAULT '',
                technology TEXT NOT NULL DEFAULT '',
                domain_tags TEXT NOT NULL DEFAULT '[]',
                keywords TEXT NOT NULL DEFAULT '[]',
                source_model TEXT NOT NULL DEFAULT 'unknown',
                source_executor TEXT NOT NULL DEFAULT 'unknown',
                task_id TEXT NOT NULL DEFAULT '',
                original_request_ref TEXT NOT NULL DEFAULT '',
                parent_artifact_id TEXT NOT NULL DEFAULT '',
                parent_version TEXT NOT NULL DEFAULT '',
                content_hash TEXT NOT NULL DEFAULT '',
                entry TEXT NOT NULL DEFAULT '',
                file_count INTEGER NOT NULL DEFAULT 0,
                total_bytes INTEGER NOT NULL DEFAULT 0,
                created_at REAL NOT NULL DEFAULT 0,
                last_used_at REAL NOT NULL DEFAULT 0,
                manifest_mtime REAL NOT NULL DEFAULT 0,
                visual_prompt_version TEXT NOT NULL DEFAULT '',
                visual_prompt_hash TEXT NOT NULL DEFAULT '',
                license_status TEXT NOT NULL DEFAULT 'unknown',
                license_summary TEXT NOT NULL DEFAULT '',
                metadata_schema TEXT NOT NULL DEFAULT 'legacy',
                third_party_json TEXT NOT NULL DEFAULT '[]',
                third_party_count INTEGER NOT NULL DEFAULT 0,
                search_text TEXT NOT NULL DEFAULT ''
            );
            CREATE INDEX IF NOT EXISTS projects_created
                ON projects(created_at DESC);
            CREATE INDEX IF NOT EXISTS projects_backend
                ON projects(backend);
            CREATE INDEX IF NOT EXISTS projects_technology
                ON projects(technology);
            CREATE TABLE IF NOT EXISTS usage (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                artifact_id TEXT NOT NULL,
                used_at REAL NOT NULL,
                turn_id TEXT NOT NULL DEFAULT '',
                session_id TEXT NOT NULL DEFAULT '',
                source TEXT NOT NULL DEFAULT ''
            );
            CREATE INDEX IF NOT EXISTS usage_artifact
                ON usage(artifact_id, used_at DESC);
            -- Lifecycle is durable management state, not a manifest
            -- projection: reindex must never delete or resurrect it. The
            -- projects.lifecycle_state column is only a read cache rebuilt
            -- from this table after every sync.
            CREATE TABLE IF NOT EXISTS lifecycle (
                artifact_id TEXT PRIMARY KEY,
                version TEXT NOT NULL DEFAULT '',
                state TEXT NOT NULL DEFAULT 'active',
                state_before_trash TEXT NOT NULL DEFAULT '',
                updated_at REAL NOT NULL DEFAULT 0,
                operation_id TEXT NOT NULL DEFAULT '',
                actor TEXT NOT NULL DEFAULT ''
            );
            CREATE TABLE IF NOT EXISTS lifecycle_operations (
                operation_id TEXT PRIMARY KEY,
                idempotency_key TEXT NOT NULL UNIQUE,
                request_hash TEXT NOT NULL,
                artifact_id TEXT NOT NULL,
                version TEXT NOT NULL DEFAULT '',
                action TEXT NOT NULL,
                from_state TEXT NOT NULL DEFAULT '',
                to_state TEXT NOT NULL DEFAULT '',
                actor TEXT NOT NULL DEFAULT '',
                created_at REAL NOT NULL DEFAULT 0,
                result_json TEXT NOT NULL DEFAULT '{}'
            );
            """
        )
        previous = connection.execute(
            "SELECT value FROM meta WHERE key = 'schema'").fetchone()
        try:
            previous_schema = int(previous["value"]) if previous else 0
        except (TypeError, ValueError):
            previous_schema = 0
        columns = {row["name"] for row in connection.execute(
            "PRAGMA table_info(projects)")}
        if "last_used_at" not in columns:
            connection.execute(
                "ALTER TABLE projects ADD COLUMN last_used_at REAL "
                "NOT NULL DEFAULT 0")
        if "third_party_json" not in columns:
            connection.execute(
                "ALTER TABLE projects ADD COLUMN third_party_json TEXT "
                "NOT NULL DEFAULT '[]'")
        if "third_party_count" not in columns:
            connection.execute(
                "ALTER TABLE projects ADD COLUMN third_party_count INTEGER "
                "NOT NULL DEFAULT 0")
        if "lifecycle_state" not in columns:
            connection.execute(
                "ALTER TABLE projects ADD COLUMN lifecycle_state TEXT "
                "NOT NULL DEFAULT 'active'")
        if previous_schema < INDEX_SCHEMA_VERSION:
            # The index is derived data: a schema upgrade drops rows and the
            # next sync repopulates them from authoritative manifests. Usage
            # history is preserved because it is not a manifest projection.
            connection.execute("DELETE FROM projects")
        connection.execute(
            "INSERT OR REPLACE INTO meta(key, value) VALUES('schema', ?)",
            (str(INDEX_SCHEMA_VERSION),))
        connection.execute(
            "INSERT OR REPLACE INTO meta(key, value) VALUES('protocol', ?)",
            (PROTOCOL,))
        try:
            os.chmod(self.path, 0o600)
        except OSError:
            pass
        return connection

    @contextmanager
    def _session(self):
        connection = self._connect()
        try:
            with connection:
                yield connection
        finally:
            connection.close()

    @contextmanager
    def _write_lock(self):
        """Serialise index writes across processes.

        ``reindex`` and ``record_publication`` run in different processes
        (bridge request thread vs. publisher) but write the same derived
        index. An advisory lock next to the index keeps a rebuild from racing
        a publication. The lock is bounded: a stuck writer surfaces as
        ``index_busy`` instead of blocking a request forever.
        """
        lock_path = self.path + ".lock"
        directory = os.path.dirname(lock_path)
        if directory:
            os.makedirs(directory, mode=0o700, exist_ok=True)
        handle = open(lock_path, "a+")
        try:
            try:
                os.chmod(lock_path, 0o600)
            except OSError:
                pass
            deadline = time.monotonic() + WRITE_LOCK_TIMEOUT_SECONDS
            while True:
                try:
                    fcntl.flock(handle.fileno(),
                                fcntl.LOCK_EX | fcntl.LOCK_NB)
                    break
                except OSError:
                    if time.monotonic() >= deadline:
                        raise TimeoutError(
                            "visual index is busy: another writer holds the "
                            "index lock")
                    time.sleep(0.05)
            yield
        finally:
            try:
                fcntl.flock(handle.fileno(), fcntl.LOCK_UN)
            except OSError:
                pass
            handle.close()

    @staticmethod
    def _upsert(connection, row):
        columns = [key for key in row if key != "artifact_id"]
        connection.execute(
            """
            INSERT INTO projects (artifact_id, {columns})
            VALUES (?, {placeholders})
            ON CONFLICT(artifact_id) DO UPDATE SET
                {updates}
            """.format(
                columns=", ".join(columns),
                placeholders=", ".join("?" for _ in columns),
                updates=", ".join(
                    "{0}=excluded.{0}".format(column)
                    for column in columns)),
            [row["artifact_id"]] + [row[column] for column in columns])

    def _read_manifest(self, artifact_id):
        directory = os.path.join(self.root, artifact_id)
        manifest_path = os.path.join(directory, "display.manifest.json")
        try:
            if os.path.islink(directory) or not os.path.isdir(directory):
                return None, 0.0
            if os.path.islink(manifest_path):
                return None, 0.0
            stat = os.stat(manifest_path)
            if not os.path.isfile(manifest_path):
                return None, 0.0
            if stat.st_size <= 0 or stat.st_size > MAX_MANIFEST_BYTES:
                return None, 0.0
            with open(manifest_path, "r", encoding="utf-8") as handle:
                manifest = json.load(handle)
        except (OSError, ValueError):
            return None, 0.0
        if not isinstance(manifest, dict):
            return None, 0.0
        if manifest.get("artifact_id") != artifact_id:
            return None, 0.0
        return manifest, stat.st_mtime

    def _sync_rows(self, connection):
        """Upsert changed manifests and drop vanished artifacts.

        Runs inside the caller's transaction so a rebuild can delete and
        repopulate atomically: readers keep seeing the previous committed
        snapshot until the whole rebuild commits.
        """
        names = []
        try:
            names = sorted(os.listdir(self.root))
        except OSError:
            names = []
        seen = set()
        changed = 0
        for name in names:
            if name.startswith("."):
                continue
            artifact_id = _safe_artifact_id(name)
            if not artifact_id:
                continue
            manifest, mtime = self._read_manifest(artifact_id)
            if manifest is None:
                continue
            row = _manifest_row(manifest, mtime)
            if row is None:
                continue
            seen.add(artifact_id)
            existing = connection.execute(
                "SELECT manifest_mtime, content_hash FROM projects "
                "WHERE artifact_id = ?", (artifact_id,)).fetchone()
            if (existing is not None
                    and abs(existing["manifest_mtime"] - mtime) < 1e-6
                    and existing["content_hash"] == row["content_hash"]):
                continue
            self._upsert(connection, row)
            changed += 1
        if seen:
            marks = ", ".join("?" for _ in seen)
            connection.execute(
                "DELETE FROM projects WHERE artifact_id NOT IN ({})".format(
                    marks), sorted(seen))
        else:
            connection.execute("DELETE FROM projects")
        connection.execute(
            "UPDATE projects SET lifecycle_state = COALESCE("
            "(SELECT state FROM lifecycle "
            "WHERE lifecycle.artifact_id = projects.artifact_id), 'active')")
        return changed

    def sync(self):
        """Upsert manifests that changed and drop artifacts that vanished.

        The index is entirely derived: deleting it and calling sync() restores
        the same rows from KLINA_DISPLAY_ROOT. Artifact files are never
        modified.
        """
        with self._write_lock():
            with self._session() as connection:
                return self._sync_rows(connection)

    def record_publication(self, manifest, source="display_publish"):
        """Called by the one publisher after a successful atomic commit.

        An index failure must never remove or invalidate the artifact; callers
        treat exceptions from this method as a warning.
        """
        if not isinstance(manifest, dict):
            return False
        mtime = time.time()
        try:
            manifest_path = os.path.join(
                self.root, str(manifest.get("artifact_id")),
                "display.manifest.json")
            mtime = os.stat(manifest_path).st_mtime
        except OSError:
            pass
        row = _manifest_row(manifest, mtime)
        if row is None:
            return False
        with self._write_lock():
            with self._session() as connection:
                self._upsert(connection, row)
                used = time.time()
                connection.execute(
                    "INSERT INTO usage(artifact_id, used_at, turn_id, "
                    "session_id, source) VALUES(?, ?, ?, ?, ?)",
                    (row["artifact_id"], used,
                     _bounded(os.environ.get("KLINA_TURN_ID", ""), 160),
                     _bounded(os.environ.get("KLINA_SESSION_ID", ""), 160),
                     source))
                connection.execute(
                    "UPDATE projects SET last_used_at = ? "
                    "WHERE artifact_id = ?",
                    (used, row["artifact_id"]))
        return True

    def record_use(self, artifact_id, source):
        artifact_id = _safe_artifact_id(artifact_id)
        if not artifact_id:
            return False
        with self._session() as connection:
            exists = connection.execute(
                "SELECT 1 FROM projects WHERE artifact_id = ?",
                (artifact_id,)).fetchone()
            if exists is None:
                return False
            used = time.time()
            connection.execute(
                "INSERT INTO usage(artifact_id, used_at, turn_id, session_id, "
                "source) VALUES(?, ?, ?, ?, ?)",
                (artifact_id, used,
                 _bounded(os.environ.get("KLINA_TURN_ID", ""), 160),
                 _bounded(os.environ.get("KLINA_SESSION_ID", ""), 160),
                 source))
            connection.execute(
                "UPDATE projects SET last_used_at = ? WHERE artifact_id = ?",
                (used, artifact_id))
        return True

    def lifecycle(self, action, artifact_id, idempotency_key,
                  operation_id="", expected_state="", actor="local_console"):
        """Apply one metadata-only lifecycle transition.

        Archive/restore/trash/restore_from_trash never touch artifact files.
        The durable ``lifecycle`` table survives reindex; ``projects`` only
        carries a read cache of its state. ``lifecycle_operations`` supplies
        the management audit and idempotency guarantee required by the M10
        spec, so a retried request cannot archive twice or change state under
        a reused key.
        """
        action = str(action or "").strip()
        if action not in LIFECYCLE_ACTIONS:
            return {"ok": False, "error_code": "invalid_argument",
                    "error": "unsupported lifecycle action: "
                             + action[:64]}
        artifact_id = _safe_artifact_id(artifact_id)
        if not artifact_id:
            return {"ok": False, "error_code": "invalid_argument",
                    "error": "artifact_id is missing or unsafe"}
        idempotency_key = _bounded(idempotency_key, 200)
        if not idempotency_key:
            return {"ok": False, "error_code": "invalid_argument",
                    "error": "idempotency_key is required"}
        operation_id = _bounded(operation_id, 100)
        if not operation_id:
            return {"ok": False, "error_code": "invalid_argument",
                    "error": "operation_id is required"}
        expected_state = _bounded(expected_state, 32)
        if expected_state and expected_state not in LIFECYCLE_STATES:
            return {"ok": False, "error_code": "invalid_argument",
                    "error": "expected_state is not a lifecycle state"}
        actor = _bounded(actor, 80) or "local_console"
        request_hash = hashlib.sha256(json.dumps(
            [action, artifact_id, expected_state],
            ensure_ascii=False, sort_keys=True).encode("utf-8")).hexdigest()

        with self._write_lock():
            with self._session() as connection:
                prior = connection.execute(
                    "SELECT request_hash, result_json FROM "
                    "lifecycle_operations WHERE idempotency_key = ?",
                    (idempotency_key,)).fetchone()
                if prior is not None:
                    if prior["request_hash"] != request_hash:
                        return {
                            "ok": False,
                            "error_code": "idempotency_conflict",
                            "error": "idempotency_key was already used for "
                                     "a different lifecycle request",
                        }
                    try:
                        replayed = json.loads(prior["result_json"])
                    except (TypeError, ValueError):
                        replayed = {"ok": True, "artifact_id": artifact_id,
                                    "action": action}
                    replayed["replayed"] = True
                    return replayed

                project = connection.execute(
                    "SELECT artifact_id, version, lifecycle_state "
                    "FROM projects WHERE artifact_id = ?",
                    (artifact_id,)).fetchone()
                if project is None:
                    return {"ok": False, "error_code": "not_found",
                            "error": "no published project named "
                                     + artifact_id}
                current = project["lifecycle_state"] or "active"
                if expected_state and expected_state != current:
                    return {
                        "ok": False,
                        "error_code": "state_conflict",
                        "error": "expected state {} but found {}".format(
                            expected_state, current),
                        "state": current,
                    }
                stored = connection.execute(
                    "SELECT state_before_trash FROM lifecycle "
                    "WHERE artifact_id = ?", (artifact_id,)).fetchone()
                before_trash = (stored["state_before_trash"]
                                if stored is not None else "")
                if action == "archive":
                    if current != "active":
                        return {"ok": False, "error_code": "invalid_state",
                                "error": "only active projects can be "
                                         "archived", "state": current}
                    target, before_trash = "archived", ""
                elif action == "restore":
                    if current != "archived":
                        return {"ok": False, "error_code": "invalid_state",
                                "error": "only archived projects can be "
                                         "restored", "state": current}
                    target, before_trash = "active", ""
                elif action == "trash":
                    if current not in ("active", "archived"):
                        return {"ok": False, "error_code": "invalid_state",
                                "error": "only active or archived projects "
                                         "can be trashed", "state": current}
                    target, before_trash = "trashed", current
                else:  # restore_from_trash
                    if current != "trashed":
                        return {"ok": False, "error_code": "invalid_state",
                                "error": "only trashed projects can be "
                                         "restored from trash",
                                "state": current}
                    if before_trash not in ("active", "archived"):
                        return {
                            "ok": False,
                            "error_code": "lifecycle_state_unavailable",
                            "error": "the pre-trash state is missing; "
                                     "refusing to guess",
                            "state": current,
                        }
                    target = before_trash
                    before_trash = ""

                updated_at = time.time()
                connection.execute(
                    "INSERT INTO lifecycle(artifact_id, version, state, "
                    "state_before_trash, updated_at, operation_id, actor) "
                    "VALUES(?, ?, ?, ?, ?, ?, ?) "
                    "ON CONFLICT(artifact_id) DO UPDATE SET "
                    "version=excluded.version, state=excluded.state, "
                    "state_before_trash=excluded.state_before_trash, "
                    "updated_at=excluded.updated_at, "
                    "operation_id=excluded.operation_id, "
                    "actor=excluded.actor",
                    (artifact_id, project["version"], target, before_trash,
                     updated_at, operation_id, actor))
                connection.execute(
                    "UPDATE projects SET lifecycle_state = ? "
                    "WHERE artifact_id = ?", (target, artifact_id))
                result = {
                    "ok": True,
                    "protocol": PROTOCOL,
                    "action": action,
                    "artifact_id": artifact_id,
                    "version": project["version"],
                    "state": target,
                    "state_before_trash": before_trash,
                    "previous_state": current,
                    "operation_id": operation_id,
                    "idempotency_key": idempotency_key,
                    "actor": actor,
                    "updated_at": updated_at,
                    "replayed": False,
                }
                connection.execute(
                    "INSERT INTO lifecycle_operations(operation_id, "
                    "idempotency_key, request_hash, artifact_id, version, "
                    "action, from_state, to_state, actor, created_at, "
                    "result_json) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    (operation_id, idempotency_key, request_hash,
                     artifact_id, project["version"], action, current,
                     target, actor, updated_at,
                     json.dumps(result, ensure_ascii=False)))
                return result

    def reindex(self):
        """Rebuild every derived row from manifests in one transaction.

        The delete and the repopulation share a single SQLite transaction
        under the cross-process write lock. WAL readers keep the previous
        committed snapshot until the rebuild commits, so a console page never
        observes a half-empty table. Publication is serialised on the same
        lock. Returns the number of changed rows.
        """
        with self._write_lock():
            with self._session() as connection:
                connection.execute("DELETE FROM projects")
                return self._sync_rows(connection)

    # -- reads -------------------------------------------------------------
    def _rows(self, sql, parameters):
        with self._session() as connection:
            rows = connection.execute(sql, parameters).fetchall()
        result = []
        for row in rows:
            item = dict(row)
            manifest, _ = self._read_manifest(item["artifact_id"])
            item["available"] = manifest is not None
            if item["available"] is False:
                item["available"] = 0
            else:
                item["available"] = 1
            result.append(item)
        return result

    def search(self, query="", domain="", technology="", tags=None,
               since=None, until=None, limit=10, available=None):
        limit = _limit(limit)
        self.sync()
        where = []
        parameters = []
        terms = [term for term in str(query or "").lower().split() if term]
        for term in terms[:8]:
            where.append("search_text LIKE ?")
            parameters.append("%" + term.replace("%", "").replace("_", "")
                              + "%")
        if domain:
            where.append("(search_text LIKE ? OR domain_tags LIKE ?)")
            value = "%" + str(domain).lower().replace("%", "") + "%"
            parameters.extend([value, value])
        if technology:
            where.append("technology LIKE ?")
            parameters.append("%" + str(technology).replace("%", "")
                              + "%")
        for tag in _string_list(tags)[:6]:
            where.append("(domain_tags LIKE ? OR keywords LIKE ?)")
            value = "%" + tag + "%"
            parameters.extend([value, value])
        if isinstance(since, (int, float)) and not isinstance(since, bool):
            where.append("created_at >= ?")
            parameters.append(float(since))
        if isinstance(until, (int, float)) and not isinstance(until, bool):
            where.append("created_at <= ?")
            parameters.append(float(until))
        clause = (" WHERE " + " AND ".join(where)) if where else ""
        # Availability comes from checking each manifest, not from an indexed
        # column. When the caller filters on it, read the matching set first
        # and apply the limit after filtering so the page is full.
        row_limit = None if isinstance(available, bool) else limit
        rows = self._rows(
            "SELECT * FROM projects" + clause
            + " ORDER BY created_at DESC"
            + (" LIMIT ?" if row_limit is not None else ""),
            parameters + ([row_limit] if row_limit is not None else []))
        projects = []
        for row in rows:
            if isinstance(available, bool) and bool(row["available"]) != available:
                continue
            if len(projects) >= limit:
                break
            item = _public(row)
            reasons = []
            haystack = row["search_text"]
            for term in terms:
                if term in row["title"].lower():
                    reasons.append("title:" + term)
                elif term in haystack:
                    reasons.append("text:" + term)
            if domain and domain.lower() in haystack:
                reasons.append("domain:" + domain)
            for tag in _string_list(tags)[:6]:
                if tag.lower() in (row["domain_tags"] + row["keywords"]).lower():
                    reasons.append("tag:" + tag)
            item["match_reasons"] = reasons[:6] or ["recent"]
            projects.append(item)
        return {"ok": True, "protocol": PROTOCOL, "projects": projects,
                "count": len(projects),
                "availability_note": AVAILABILITY_NOTE}

    def get(self, artifact_id):
        artifact_id = _safe_artifact_id(artifact_id)
        if not artifact_id:
            return {"ok": False, "error_code": "invalid_argument",
                    "error": "artifact_id is missing or unsafe"}
        self.sync()
        with self._session() as connection:
            row = connection.execute(
                "SELECT * FROM projects WHERE artifact_id = ?",
                (artifact_id,)).fetchone()
        if row is None:
            return {"ok": False, "error_code": "not_found",
                    "error": "no published project named " + artifact_id}
        manifest, _ = self._read_manifest(artifact_id)
        if manifest is None:
            return {"ok": False, "error_code": "unavailable",
                    "error": "project manifest is unavailable"}
        files = []
        for item in manifest.get("files", []):
            if isinstance(item, dict):
                files.append({
                    "path": _bounded(item.get("path"), 256),
                    "bytes": item.get("bytes", 0),
                    "sha256": _bounded(item.get("sha256"), 64),
                })
        # The manifest was read above, so this project is available; the
        # summary helper normally receives that column from _rows().
        project = _public(dict(row, available=1))
        project.update({
            "description": row["description"],
            "third_party_assets": _third_party_assets(manifest),
            "entry": row["entry"],
            "source_model": row["source_model"],
            "source_executor": row["source_executor"],
            "task_id": row["task_id"],
            "original_request_ref": row["original_request_ref"],
            "parent_version": row["parent_version"],
            "content_hash": row["content_hash"],
            "visual_prompt_hash": row["visual_prompt_hash"],
            "license": {
                "status": row["license_status"],
                "summary": row["license_summary"],
            },
            "metadata_schema": row["metadata_schema"],
            "project_origin": _project_origin(manifest),
            "files": files,
        })
        return {"ok": True, "protocol": PROTOCOL, "project": project,
                "availability_note": AVAILABILITY_NOTE}

    def recent(self, limit=10):
        limit = _limit(limit)
        self.sync()
        # "Recent" means created or used recently; use never drops a project
        # below a newer unused one just because it was published earlier.
        rows = self._rows(
            "SELECT * FROM projects "
            "ORDER BY MAX(created_at, last_used_at) DESC LIMIT ?",
            [limit])
        return {"ok": True, "protocol": PROTOCOL,
                "projects": [_public(row) for row in rows],
                "count": len(rows),
                "availability_note": AVAILABILITY_NOTE}


def _limit(value):
    if isinstance(value, bool) or not isinstance(value, int):
        return 10
    return max(1, min(value, MAX_LIST_LIMIT))


def handle_request(request, library=None):
    """Model-independent JSON request/response entry point.

    This is the contract an executor adapter calls; it knows nothing about
    MCP. Supported operations are the ones the library itself owns:

        {"op": "search", "query": ..., "domain": ..., "technology": ...,
         "tags": [...], "since": ..., "until": ..., "limit": ...}
        {"op": "get", "artifact_id": ...}
        {"op": "recent", "limit": ...}
        {"op": "lifecycle", "action": ..., "artifact_id": ...,
         "idempotency_key": ..., "operation_id": ...}
        {"op": "reindex"}

    ``read_file`` is a daemon IPC operation (ReadVisualProjectFile) because it
    must use the shared C++ verifier, and ``derive`` goes through the one
    publish path; both are deliberately not reimplemented here.
    """
    if not isinstance(request, dict):
        return {"ok": False, "protocol": PROTOCOL,
                "error_code": "invalid_argument",
                "error": "request must be an object"}
    operation = request.get("op")
    service = library or VisualProjectLibrary()
    if operation == "search":
        result = service.search(
            query=request.get("query", ""),
            domain=request.get("domain", ""),
            technology=request.get("technology", ""),
            tags=request.get("tags"),
            since=request.get("since"),
            until=request.get("until"),
            limit=_limit(request.get("limit")),
            available=(request.get("available")
                       if isinstance(request.get("available"), bool)
                       else None))
    elif operation == "get":
        result = service.get(request.get("artifact_id"))
    elif operation == "recent":
        result = service.recent(_limit(request.get("limit")))
    elif operation == "lifecycle":
        result = service.lifecycle(
            action=request.get("action"),
            artifact_id=request.get("artifact_id"),
            idempotency_key=request.get("idempotency_key"),
            operation_id=request.get("operation_id"),
            expected_state=request.get("expected_state", ""),
            actor=request.get("actor", "local_console"))
    elif operation == "reindex":
        try:
            changed = service.reindex()
        except TimeoutError as error:
            result = {"ok": False, "error_code": "index_busy",
                      "error": str(error)[:200]}
        except (OSError, sqlite3.Error) as error:
            result = {"ok": False, "error_code": "reindex_failed",
                      "error": str(error)[:200]}
        else:
            result = {"ok": True, "indexed": changed,
                      "index": service.path}
    else:
        result = {"ok": False, "error_code": "unsupported_op",
                  "error": "unsupported operation: "
                           + str(operation)[:64]}
    result.setdefault("protocol", PROTOCOL)
    return result


def _main(argv):
    """Tiny local adapter for non-MCP executors and manual inspection."""
    library = VisualProjectLibrary()
    command = argv[1] if len(argv) > 1 else "search"
    if command == "request":
        payload = argv[2] if len(argv) > 2 else sys.stdin.read()
        try:
            request = json.loads(payload)
        except ValueError as error:
            result = {"ok": False, "protocol": PROTOCOL,
                      "error_code": "invalid_request",
                      "error": str(error)}
        else:
            result = handle_request(request, library)
    elif command == "reindex":
        result = handle_request({"op": "reindex"}, library)
    elif command == "get" and len(argv) > 2:
        result = handle_request({"op": "get", "artifact_id": argv[2]},
                                library)
    elif command == "recent":
        result = handle_request(
            {"op": "recent",
             "limit": int(argv[2]) if len(argv) > 2 else 10}, library)
    else:
        query = " ".join(argv[2:]) if command == "search" else ""
        result = handle_request({"op": "search", "query": query}, library)
    sys.stdout.write(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(_main(sys.argv))
