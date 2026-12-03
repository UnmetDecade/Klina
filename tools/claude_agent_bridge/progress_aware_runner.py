"""Progress-aware waiting executor for one paid Agent turn.

This module is local-only: it starts or observes a CLI process, tails its
JSONL event stream, and decides when the turn is genuinely stuck.  It never
calls a model and never makes a network request by itself.

The runner separates three independent limits:

* 180 s without *effective* progress;
* 600 s of model thinking after ``model_turn_start`` (no assistant message,
  no tool activity), which is not treated as a deadlock at 180 s;
* 1200 s absolute wall clock, which cannot be extended by any event.

Heartbeats, repeated status lines, unknown events and events from another
turn never refresh the no-progress timer.  Timeouts terminate the CLI's
process group with SIGTERM, wait up to 15 s, then SIGKILL, and capture an
abort snapshot through :mod:`paid_evidence`.

All clocks, the process, the event source and the snapshot writer are
injectable for deterministic control.
"""

from __future__ import annotations

import json
import os
import queue
import re
import signal
import subprocess
import threading
import time
import uuid
from dataclasses import dataclass
from datetime import datetime, timezone
from enum import Enum
from hashlib import sha1
from typing import Callable, Iterable

import paid_evidence


EXECUTOR_VERSION = "1.0"
RESULT_SCHEMA = "klina.progress_runner_result.v1"
LOG_SCHEMA = "klina.runner_event.v1"


class TurnState(str, Enum):
    RUNNING = "RUNNING"
    THINKING_GRACE = "THINKING_GRACE"
    NO_PROGRESS_TIMEOUT = "NO_PROGRESS_TIMEOUT"
    ABSOLUTE_TIMEOUT = "ABSOLUTE_TIMEOUT"
    TERMINATING = "TERMINATING"
    ABORTED = "ABORTED"
    COMPLETED = "COMPLETED"
    FAILED = "FAILED"


class ProgressKind(str, Enum):
    PROGRESS = "progress"
    NO_PROGRESS = "no_progress"
    UNKNOWN = "unknown"


@dataclass(frozen=True)
class RunnerConfig:
    """Timeout budget. The defaults below are the production values."""

    no_progress_timeout_s: float = 180.0
    thinking_grace_s: float = 600.0
    absolute_timeout_s: float = 1200.0
    sigterm_wait_s: float = 15.0
    sigkill_wait_s: float = 5.0
    poll_interval_s: float = 1.0

    def validated(self) -> "RunnerConfig":
        for name in (
            "no_progress_timeout_s",
            "thinking_grace_s",
            "absolute_timeout_s",
            "sigterm_wait_s",
            "sigkill_wait_s",
            "poll_interval_s",
        ):
            value = float(getattr(self, name))
            if value <= 0:
                raise ValueError("{} must be positive".format(name))
        return self


@dataclass
class Classification:
    kind: ProgressKind
    event_type: str
    reason: str
    progress_type: str | None = None
    key: str | None = None
    current_turn: bool = True

    def as_dict(self) -> dict:
        return {
            "kind": self.kind.value,
            "event_type": self.event_type,
            "reason": self.reason,
            "progress_type": self.progress_type,
            "key": self.key,
            "current_turn": self.current_turn,
        }


# Events that represent new work by the current turn.  ``turn_start`` only
# establishes the turn; ``model_turn_start`` begins a model phase.
_PROGRESS_TYPES = {
    "turn_start": "turn_start",
    "model_turn_start": "model_turn_start",
    "first_token": "first_token",
    "assistant_message": "assistant_message",
    "tool_call": "tool_call",
    "tool_use": "tool_call",
    "tool_result": "tool_result",
    "result": "model_turn_complete",
    "display_publish": "artifact_published",
    "display_stage_begin": "artifact_staged",
    "display_stage_import": "artifact_staged",
    "display_stage_status": "artifact_staged",
    "display_commit": "artifact_committed",
    "display_abort": "display_changed",
    "display_show": "display_changed",
    "artifact_created": "artifact_created",
    "artifact_staged": "artifact_staged",
    "artifact_committed": "artifact_committed",
    "gate_required": "gate_changed",
    "gate_open": "gate_changed",
    "gate_failed": "gate_changed",
    "gate_paused": "gate_changed",
    "gate_resumed": "gate_changed",
    "first_frame": "gate_changed",
}

# Types that can never count as progress, even when a new line appears.
_NO_PROGRESS_TYPES = {
    "heartbeat",
    "keepalive",
    "tick",
    "idle",
    "noop",
    "status",
    "progress",
    "log",
    "poll",
    "waiting",
    "thinking",
}

_CONTROL_TYPES = {"cli_exit", "turn_end"}

# Progress types that end a model thinking phase.  ``first_token`` does not:
# a thinking delta still has no assistant message.
_CLEARS_THINKING = {
    "assistant_message",
    "tool_call",
    "tool_result",
    "model_turn_complete",
}


def event_type(event: dict) -> str:
    if not isinstance(event, dict):
        return ""
    return str(event.get("event") or event.get("type") or "").strip()


class ProgressClassifier:
    """Classify one event for one turn and deduplicate it.

    Identity is established by ``turn_id`` first, then ``trace_id``.  A
    session id alone is not enough to isolate a turn and is reported as
    unknown.  Events carrying another turn's id never become progress.
    """

    def __init__(self, turn_id: str, trace_id: str | None = None,
                 session_id: str | None = None):
        self.turn_id = str(turn_id or "")
        self.trace_id = str(trace_id) if trace_id else None
        self.session_id = str(session_id or "")
        self._seen: set[str] = set()

    def _foreign(self, etype: str, reason: str) -> Classification:
        return Classification(
            ProgressKind.NO_PROGRESS, etype, reason, current_turn=False)

    def _dedup_key(self, etype: str, event: dict) -> str | None:
        for field in ("event_id", "tool_use_id", "tool_call_id", "message_id"):
            value = event.get(field)
            if value not in (None, ""):
                # A tool_call and its tool_result share ``tool_use_id`` but
                # are different events; the type is part of the identity.
                return "{}:{}:{}".format(etype, field, value)
        identity = {}
        for field in (
            "index",
            "seq",
            "name",
            "path",
            "artifact_id",
            "version",
            "stage_id",
            "status",
            "state",
            "phase",
            "source",
        ):
            if event.get(field) not in (None, ""):
                identity[field] = event[field]
        data = event.get("data")
        if isinstance(data, dict):
            for field in ("index", "seq", "tool_use_id", "artifact_id",
                          "version", "stage_id", "state"):
                if data.get(field) not in (None, ""):
                    identity["data." + field] = data[field]
        if identity:
            digest = sha1(
                json.dumps(identity, sort_keys=True, default=str)
                .encode("utf-8")
            ).hexdigest()[:16]
            return "{}:{}".format(etype, digest)
        line_no = event.get("_line_no")
        if line_no is not None:
            return "line:{}:{}".format(
                event.get("_source_gen", 0), line_no)
        return None

    def classify(self, event: dict) -> Classification:
        if not isinstance(event, dict):
            return Classification(ProgressKind.UNKNOWN, "", "not an object")
        etype = event_type(event)

        eturn = str(event.get("turn_id") or "")
        etrace = str(event.get("trace_id") or "")
        esession = str(event.get("session_id") or "")

        # A turn_start may introduce the trace id.  Never adopt identity from
        # another turn: doing so would make the rest of the real turn foreign.
        if etype == "turn_start":
            if eturn and self.turn_id and eturn != self.turn_id:
                return self._foreign(
                    etype, "foreign turn_start for turn {}".format(eturn))
            if (etrace and self.trace_id and etrace != self.trace_id
                    and not (eturn and eturn == self.turn_id)):
                return self._foreign(
                    etype, "foreign turn_start for trace {}".format(etrace))
            if etrace:
                self.trace_id = etrace
            if eturn and not self.turn_id:
                self.turn_id = eturn

        if eturn:
            if self.turn_id and eturn != self.turn_id:
                return self._foreign(
                    etype, "turn_id {} is not current turn {}".format(
                        eturn, self.turn_id))
            if not self.turn_id:
                self.turn_id = eturn
        elif etrace:
            if self.trace_id and etrace != self.trace_id:
                return self._foreign(
                    etype, "trace_id {} is not current trace {}".format(
                        etrace, self.trace_id))
            if not self.trace_id:
                self.trace_id = etrace
        elif esession:
            # Session ids span turns, so they cannot prove current-turn
            # membership on their own.
            return Classification(
                ProgressKind.UNKNOWN, etype,
                "session-only identity cannot isolate a turn",
                current_turn=False)
        else:
            return Classification(
                ProgressKind.UNKNOWN, etype, "event has no turn identity",
                current_turn=False)

        if etype in _NO_PROGRESS_TYPES:
            return Classification(
                ProgressKind.NO_PROGRESS, etype,
                "event type is not effective progress")

        if etype in _CONTROL_TYPES:
            return Classification(
                ProgressKind.NO_PROGRESS, etype,
                "control event; does not refresh work progress")

        progress_type = _PROGRESS_TYPES.get(etype)
        if progress_type is None:
            return Classification(
                ProgressKind.UNKNOWN, etype,
                "unrecognised event type is not treated as progress")

        key = self._dedup_key(etype, event)
        if key is not None:
            if key in self._seen:
                return Classification(
                    ProgressKind.NO_PROGRESS, etype,
                    "duplicate event key", progress_type, key)
            self._seen.add(key)
        return Classification(
            ProgressKind.PROGRESS, etype, "new current-turn work",
            progress_type, key)


class StateMachine:
    def __init__(self, clock: Callable[[], float], started_at: float,
                 wall_started: float):
        self.clock = clock
        self.started_at = started_at
        self.wall_started = wall_started
        self.state = TurnState.RUNNING
        self.history = [
            {
                "state": TurnState.RUNNING.value,
                "at": _iso_from_wall(wall_started),
                "at_s": 0.0,
                "reason": "turn_started",
            }
        ]

    def transition(self, state: TurnState, reason: str):
        if state == self.state:
            return
        self.state = state
        self.history.append(
            {
                "state": state.value,
                "at": _iso_from_wall(self.wall_started + (
                    self.clock() - self.started_at)),
                "at_s": round(self.clock() - self.started_at, 3),
                "reason": reason,
            }
        )


class StructuredLogger:
    """Append-only JSONL logger keyed by session, turn and trace."""

    def __init__(self, path: str | None = None, sink=None,
                 session_id: str = "", turn_id: str = "",
                 trace_id: str | None = None,
                 clock: Callable[[], float] = time.monotonic):
        self.path = path
        self.sink = sink
        self.session_id = session_id
        self.turn_id = turn_id
        self.trace_id = trace_id
        self.clock = clock
        self.started_at = clock()

    def set_trace_id(self, trace_id: str | None):
        if trace_id:
            self.trace_id = trace_id

    def log(self, event: str, *, state: str | None = None,
            reason: str | None = None, **fields):
        record = {
            "schema": LOG_SCHEMA,
            "ts": _utc_now(),
            "monotonic_s": round(self.clock() - self.started_at, 3),
            "event": event,
            "session_id": self.session_id,
            "turn_id": self.turn_id,
            "trace_id": self.trace_id,
            "state": state,
            "reason": reason,
        }
        record.update(fields)
        if self.sink is not None:
            self.sink(record)
        if self.path:
            try:
                with open(self.path, "a", encoding="utf-8") as handle:
                    handle.write(
                        json.dumps(record, ensure_ascii=False, default=str)
                        + "\n"
                    )
            except OSError as exc:
                record["log_error"] = str(exc)


# How many source diagnostics to retain.  Kept small on purpose: errors are
# evidence for the snapshot, not an unbounded log.
_MAX_SOURCE_ERRORS = 20


class _ErrorTrackingSource:
    """Shared error bookkeeping for file-backed event sources."""

    def __init__(self, name: str):
        self.name = name
        self.errors: list[dict] = []

    def _record_error(self, kind: str, message: str, **fields) -> None:
        record = {"kind": kind, "message": str(message)}
        record.update(fields)
        if len(self.errors) >= _MAX_SOURCE_ERRORS:
            self.errors.pop(0)
            record["dropped"] = True
        self.errors.append(record)


class JsonlEventSource(_ErrorTrackingSource):
    """Tail complete JSONL lines from a per-turn offset.

    A file that is truncated or replaced behind the offset is reopened from
    the beginning instead of stalling forever.  Read and parse failures are
    recorded on ``errors`` so the runner can report them; they never silently
    look like "no new events".
    """

    def __init__(self, path: str, start_line: int = 0,
                 name: str = "trace"):
        super().__init__(name)
        self.path = path
        self.start_line = max(0, int(start_line or 0))
        # Zero-based line index of the next line to read.
        self._line_no = self.start_line - 1
        self._offset = 0
        self._pending = b""
        self._identity = None
        self._generation = 0
        if self.start_line and os.path.exists(self.path):
            with open(self.path, "rb") as handle:
                for _ in range(self.start_line):
                    if not handle.readline():
                        break
                self._offset = handle.tell()
        self._remember_identity()

    def _remember_identity(self) -> None:
        try:
            stat = os.stat(self.path)
        except OSError:
            self._identity = None
            return
        self._identity = (stat.st_dev, stat.st_ino)

    def _reset_to_start(self, kind: str, message: str) -> None:
        self._record_error(kind, message, offset=self._offset,
                           path=self.path)
        self._offset = 0
        self._pending = b""
        self._line_no = -1
        # The new file has no history behind it; re-derive line numbers.
        # Line numbers restart, so the dedup key also carries a generation:
        # otherwise a valid post-rotation event at line N collides with the
        # pre-rotation event that occupied line N.
        self._generation += 1
        self._identity = None

    def drain(self) -> list[dict]:
        if not self.path:
            return []
        if not os.path.exists(self.path):
            if self._offset:
                self._reset_to_start(
                    "rotated", "trace file disappeared behind the offset")
            return []
        try:
            stat = os.stat(self.path)
        except OSError as exc:
            self._record_error("stat_error", exc, path=self.path)
            return []
        identity = (stat.st_dev, stat.st_ino)
        first_seen = self._identity is None
        replaced = self._identity is not None and identity != self._identity
        self._identity = identity
        if first_seen and self.start_line:
            # The file did not exist at construction, so the skip offset was
            # never honoured; start from its first line.
            self._line_no = -1
        if replaced:
            self._reset_to_start(
                "rotated", "trace file was replaced behind the offset")
        elif stat.st_size < self._offset:
            self._reset_to_start(
                "truncated", "trace file shrank behind the read offset")
        try:
            with open(self.path, "rb") as handle:
                handle.seek(self._offset)
                chunk = handle.read()
        except OSError as exc:
            self._record_error("read_error", exc, path=self.path)
            return []
        if not chunk:
            return []
        self._offset += len(chunk)
        parts = (self._pending + chunk).split(b"\n")
        self._pending = parts.pop()
        events = []
        for raw in parts:
            self._line_no += 1
            line = raw.decode("utf-8", "replace").strip()
            if not line:
                continue
            try:
                value = json.loads(line)
            except json.JSONDecodeError as exc:
                self._record_error(
                    "malformed_line", exc, line_no=self._line_no,
                    path=self.path)
                continue
            if isinstance(value, dict):
                value.setdefault("_line_no", self._line_no)
                value.setdefault("_source_gen", self._generation)
                events.append(value)
        return events


class GateLogSource(_ErrorTrackingSource):
    """Turn gate lines from ``desktop.log`` as progress events.

    Only a state *change* is emitted: repeated "open" or repeated holding
    lines do not refresh the no-progress timer.  Lines naming another turn are
    ignored.  A line without a turn id (``failed``/``paused``/``resumed``)
    belongs to the last turn the log named: it is attributed to the expected
    turn only when no other turn was named since, so an older turn's failure
    cannot abort the current one.

    A truncated or replaced log is reopened from its first line, and read
    failures are recorded on ``errors`` instead of looking like silence.
    """

    _SIGNALS = (
        ("gate_open", "Visual gate: open after "),
        ("gate_failed", "Visual gate: failed at "),
        ("gate_paused", "Visual gate: first-frame deadline paused"),
        ("gate_resumed", "Visual gate: first-frame deadline resumed"),
        ("gate_required", "Visual gate: holding text and speech for turn "),
    )

    def __init__(self, path: str, turn_id: str, start_line: int = 0,
                 session_id: str = "", trace_id: str | None = None,
                 name: str = "desktop.log"):
        super().__init__(name)
        self.path = path
        self.turn_id = str(turn_id)
        self.start_line = max(0, int(start_line or 0))
        self.session_id = session_id
        self.trace_id = trace_id
        self._line_no = self.start_line - 1
        self._offset = 0
        self._pending = b""
        self._identity = None
        self._last_signal = None
        self._last_seen_turn = None
        self._generation = 0
        if self.start_line and os.path.exists(self.path):
            with open(self.path, "rb") as handle:
                for _ in range(self.start_line):
                    if not handle.readline():
                        break
                self._offset = handle.tell()
        try:
            stat = os.stat(self.path)
            self._identity = (stat.st_dev, stat.st_ino)
        except OSError:
            self._identity = None

    def _reset_to_start(self, kind: str, message: str) -> None:
        self._record_error(kind, message, offset=self._offset,
                           path=self.path)
        self._offset = 0
        self._pending = b""
        self._line_no = -1
        self._identity = None
        self._generation += 1
        # The same signal may legitimately appear again in the new file.
        self._last_signal = None
        self._last_seen_turn = None

    def drain(self) -> list[dict]:
        if not self.path:
            return []
        if not os.path.exists(self.path):
            if self._offset:
                self._reset_to_start(
                    "rotated", "gate log disappeared behind the offset")
            return []
        try:
            stat = os.stat(self.path)
        except OSError as exc:
            self._record_error("stat_error", exc, path=self.path)
            return []
        identity = (stat.st_dev, stat.st_ino)
        first_seen = self._identity is None
        replaced = self._identity is not None and identity != self._identity
        self._identity = identity
        if first_seen and self.start_line:
            # The file did not exist at construction; the skip offset was moot.
            self._line_no = -1
        if replaced:
            self._reset_to_start(
                "rotated", "gate log was replaced behind the offset")
        elif stat.st_size < self._offset:
            self._reset_to_start(
                "truncated", "gate log shrank behind the read offset")
        try:
            with open(self.path, "rb") as handle:
                handle.seek(self._offset)
                chunk = handle.read()
        except OSError as exc:
            self._record_error("read_error", exc, path=self.path)
            return []
        if not chunk:
            return []
        self._offset += len(chunk)
        parts = (self._pending + chunk).split(b"\n")
        self._pending = parts.pop()
        events = []
        for raw in parts:
            self._line_no += 1
            line = raw.decode("utf-8", "replace").strip()
            if "Visual gate:" not in line:
                continue
            match = paid_evidence.TURN_ID_RE.search(line)
            line_turn = match.group(1) if match else None
            if line_turn:
                self._last_seen_turn = line_turn
                if line_turn != self.turn_id:
                    continue
            elif (self._last_seen_turn is not None
                  and self._last_seen_turn != self.turn_id):
                # An unattributed failure/pause belongs to the last turn the
                # log named; do not charge another turn's failure to this one.
                continue
            signal = None
            stage = None
            first_frame_source = None
            for etype, marker in self._SIGNALS:
                if marker in line:
                    signal = etype
                    rest = line.split(marker, 1)[1].strip()
                    if etype == "gate_failed":
                        stage = rest.split(" ", 1)[0].strip() or None
                    elif etype == "gate_open":
                        # "open after <source> for turn <id>"
                        first_frame_source = (
                            rest.split(" for turn ", 1)[0].strip() or None)
                    break
            if signal is None:
                continue
            state = (signal, stage, first_frame_source)
            if state == self._last_signal:
                continue
            self._last_signal = state
            event = {
                "event": signal,
                "turn_id": self.turn_id,
                "session_id": self.session_id,
                "trace_id": self.trace_id,
                "source": "desktop.log",
                "_line_no": self._line_no,
                "_source_gen": self._generation,
            }
            if stage:
                event["stage"] = stage
            if first_frame_source:
                event["first_frame_source"] = first_frame_source
            events.append(event)
        return events


class CompositeEventSource(_ErrorTrackingSource):
    """Drain several real event sources and keep one failing source local."""

    def __init__(self, sources, name: str = "composite"):
        super().__init__(name)
        self.sources = list(sources)

    def drain(self) -> list[dict]:
        events = []
        for source in self.sources:
            try:
                events.extend(source.drain())
            except Exception as exc:  # one bad source must not stop the rest
                label = getattr(source, "name", type(source).__name__)
                self._record_error(
                    "source_error", exc, source=label,
                    exception=type(exc).__name__)
        return events


class SubprocessController:
    """POSIX CLI process group with SIGTERM/SIGKILL control.

    ``start_new_session=True`` puts the CLI and its children in a new process
    group, so signalling the group cannot hit the desktop, daemon or bridge.

    ``stream=True`` attaches pipes and pumps them on daemon threads.  The
    runner drains the stdout queue on every poll so the CLI never blocks on a
    full pipe, while the bridge can consume each line as it arrives and read
    the complete text after the turn.
    """

    def __init__(self, command, *, env=None, cwd=None,
                 stdout_path: str | None = None,
                 stderr_path: str | None = None,
                 stream: bool = False):
        self._stdout = None
        self._stderr = None
        self._stdout_queue = None
        self._stdout_sentinel = object()
        self._stdout_chunks: list[str] = []
        self._stderr_chunks: list[str] = []
        self._lock = threading.Lock()
        self._threads: list[threading.Thread] = []
        self._streams_joined = False
        popen_kwargs = {}
        if stream:
            stdout = subprocess.PIPE
            stderr = subprocess.PIPE
            popen_kwargs.update(text=True, bufsize=1)
        else:
            stdout = subprocess.DEVNULL
            stderr = subprocess.DEVNULL
            if stdout_path:
                self._stdout = open(stdout_path, "ab")
                stdout = self._stdout
            if stderr_path:
                self._stderr = open(stderr_path, "ab")
                stderr = self._stderr
        self.process = subprocess.Popen(
            command,
            env=env,
            cwd=cwd,
            stdout=stdout,
            stderr=stderr,
            start_new_session=True,
            **popen_kwargs,
        )
        self.pid = self.process.pid
        try:
            self.pgid = os.getpgid(self.pid)
        except OSError:
            self.pgid = self.pid
        if stream:
            self._stdout_queue = queue.Queue()
            self._start_pump(self.process.stdout, self._stdout_chunks,
                             self._stdout_queue, self._stdout_sentinel)
            self._start_pump(self.process.stderr, self._stderr_chunks,
                             None, None)

    def _start_pump(self, stream, chunks, out_queue, sentinel):
        def pump():
            try:
                for line in stream:
                    with self._lock:
                        chunks.append(line)
                    if out_queue is not None:
                        out_queue.put((time.monotonic(), line))
            except (OSError, ValueError):
                pass
            finally:
                if out_queue is not None:
                    out_queue.put((time.monotonic(), sentinel))

        thread = threading.Thread(target=pump, daemon=True)
        thread.start()
        self._threads.append(thread)

    def drain_stdout_lines(self) -> list[tuple[float, str]]:
        """Return complete stdout lines that arrived since the last drain."""
        if self._stdout_queue is None:
            return []
        lines = []
        while True:
            try:
                at, line = self._stdout_queue.get_nowait()
            except queue.Empty:
                break
            if line is self._stdout_sentinel:
                continue
            lines.append((at, line))
        return lines

    def join_streams(self, timeout: float = 2.0) -> None:
        if self._streams_joined:
            return
        self._streams_joined = True
        for thread in self._threads:
            thread.join(timeout=timeout)

    def stdout_text(self) -> str:
        self.join_streams()
        with self._lock:
            return "".join(self._stdout_chunks)

    def stderr_text(self) -> str:
        self.join_streams()
        with self._lock:
            return "".join(self._stderr_chunks)

    def poll(self):
        return self.process.poll()

    def group_alive(self) -> bool:
        """True while any process in the CLI's process group exists.

        The leader can exit before a child does; signalling only the leader
        would leave that child running.  Signal 0 probes the whole group.
        """
        try:
            os.killpg(self.pgid, 0)
        except ProcessLookupError:
            return False
        except PermissionError:
            return True
        return True

    def alive(self) -> bool:
        return self.process.poll() is None or self.group_alive()

    def terminate(self):
        self._signal_group(signal.SIGTERM)

    def kill(self):
        self._signal_group(signal.SIGKILL)

    def _signal_group(self, signum):
        # Do not gate on the leader: it may already have exited while a child
        # kept the group alive.  killpg on a gone group is harmless.
        if not self.group_alive():
            return
        try:
            os.killpg(self.pgid, signum)
        except ProcessLookupError:
            pass

    def close(self):
        self.join_streams(timeout=1.0)
        for handle in (self._stdout, self._stderr,
                       self.process.stdout, self.process.stderr):
            if handle is not None:
                try:
                    handle.close()
                except (OSError, ValueError):
                    pass


def _leader_alive(controller) -> bool:
    try:
        return controller.poll() is None
    except Exception:
        return False


def _group_alive(controller) -> bool:
    probe = getattr(controller, "group_alive", None)
    if not callable(probe):
        return False
    try:
        return bool(probe())
    except OSError:
        return False


def _process_alive(controller) -> bool:
    """A turn is alive while its leader or any child in its group is alive."""
    return _leader_alive(controller) or _group_alive(controller)


def _source_errors(source) -> list[tuple[str, dict]]:
    """Flatten diagnostics from a source and, for a composite, its children."""
    found: list[tuple[str, dict]] = []
    children = getattr(source, "sources", None)
    if isinstance(children, (list, tuple)):
        for child in children:
            label = getattr(child, "name", type(child).__name__)
            for error in getattr(child, "errors", []) or []:
                found.append((label, error))
    for error in getattr(source, "errors", []) or []:
        found.append((getattr(source, "name", type(source).__name__), error))
    return found


def _event_source_report(source) -> dict:
    reports = []
    children = getattr(source, "sources", None)
    if isinstance(children, (list, tuple)):
        for child in children:
            reports.append({
                "name": getattr(child, "name", type(child).__name__),
                "type": type(child).__name__,
                "errors": list(getattr(child, "errors", []) or []),
            })
    reports.append({
        "name": getattr(source, "name", type(source).__name__),
        "type": type(source).__name__,
        "errors": list(getattr(source, "errors", []) or []),
    })
    flattened = _source_errors(source)
    return {
        "sources": reports,
        "error_count": sum(len(item["errors"]) for item in reports),
        "last_error": (flattened[-1][1].get("message")
                       if flattened else None),
    }


def _utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def _iso_from_wall(wall: float) -> str:
    return datetime.fromtimestamp(wall, timezone.utc).isoformat()


def _unique_snapshot_path(base: str) -> str:
    if not os.path.exists(base):
        return base
    stem, ext = os.path.splitext(base)
    return "{}-{}{}".format(stem, uuid.uuid4().hex[:8], ext)


def _default_snapshot_path(runtime_dir: str, turn_id: str) -> str | None:
    if not runtime_dir:
        return None
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    safe_turn = "".join(
        char if char.isalnum() or char in "-_" else "_"
        for char in (turn_id or "turn")
    )[:80]
    return _unique_snapshot_path(
        os.path.join(runtime_dir, "abort-snapshots",
                     "{}-{}.json".format(safe_turn, stamp)))


def run_turn(
    *,
    session_id: str,
    turn_id: str,
    controller,
    event_source,
    config: RunnerConfig | None = None,
    trace_id: str | None = None,
    logger: StructuredLogger | None = None,
    snapshotter: Callable[..., dict] | None = None,
    snapshot_kwargs: dict | None = None,
    cap_usd: float | None = None,
    line_observer: Callable[[float, str], None] | None = None,
    clock: Callable[[], float] = time.monotonic,
    sleep: Callable[[float], None] = time.sleep,
) -> dict:
    """Wait for one turn and return a structured result.

    The caller owns the process and event source; this function never starts
    a model turn by itself.  On timeout it terminates *controller* and writes
    an abort snapshot.  Unknown cost stays unknown.

    When the controller streams, the runner drains its stdout on every poll
    and calls ``line_observer(at, line)`` for each line.  This keeps the pipe
    empty and lets the bridge record or forward a line at its arrival time;
    the runner still owns the lifecycle and the timeout decision.
    """
    config = (config or RunnerConfig()).validated()
    if not turn_id:
        raise ValueError("turn_id is required")

    classifier = ProgressClassifier(turn_id, trace_id, session_id)
    started_at = clock()
    started_wall = time.time()
    workspace_before = (snapshot_kwargs or {}).get("workspace_before")
    workspace_dir = (snapshot_kwargs or {}).get("workspace_dir")
    if workspace_before is None and workspace_dir:
        # File names, sizes and mtimes only; contents are never read.
        workspace_before = paid_evidence._workspace_summary(workspace_dir)
    machine = StateMachine(clock, started_at, started_wall)
    if logger is None:
        logger = StructuredLogger(clock=clock)
    logger.session_id = session_id
    logger.turn_id = turn_id

    counts = {
        "events": 0,
        "progress": 0,
        "ignored": 0,
        "unknown": 0,
        "duplicates": 0,
        "source_errors": 0,
        "stdout_lines": 0,
    }
    last_progress_at = started_at
    last_progress_type = "turn_start"
    last_progress_event: dict | None = None
    observed_events: list[dict] = []
    pending_model_turn = False
    # First ``model_turn_start`` of the current thinking cycle.  The 600 s
    # grace is anchored here, not at the latest progress event: a thinking
    # delta (``first_token``) refreshes the no-progress timer but must not
    # move the grace deadline.  Repeated ``model_turn_start`` inside the same
    # cycle is downgraded before this point and leaves the anchor alone.
    model_turn_started_at = None
    saw_result = False
    result_is_error = False
    saw_turn_end = False
    sigterm_sent = False
    sigkill_sent = False
    process_exited_at = None
    source_error_seen = 0
    group_reap = {
        "children_found": False,
        "sigterm_sent": False,
        "sigkill_sent": False,
        "alive_after_exit": False,
    }

    logger.log("turn_started", state=machine.state.value,
               reason="turn_started", executor_version=EXECUTOR_VERSION,
               config={
                   "no_progress_timeout_s": config.no_progress_timeout_s,
                   "thinking_grace_s": config.thinking_grace_s,
                   "absolute_timeout_s": config.absolute_timeout_s,
                   "sigterm_wait_s": config.sigterm_wait_s,
                   "poll_interval_s": config.poll_interval_s,
               })

    def pump_stdout() -> None:
        """Move buffered stdout lines to the observer without blocking."""
        drain = getattr(controller, "drain_stdout_lines", None)
        if not callable(drain):
            return
        for at, line in drain():
            counts["stdout_lines"] += 1
            if line_observer is None:
                continue
            try:
                line_observer(at, line)
            except Exception as exc:  # observer errors must not end the turn
                logger.log("line_observer_failed", state=machine.state.value,
                           reason="line_observer_error",
                           error="{}: {}".format(type(exc).__name__, exc))

    def drain_events() -> list[dict]:
        """Drain the source and surface any new diagnostics exactly once."""
        nonlocal source_error_seen
        events = event_source.drain()
        errors = _source_errors(event_source)
        if len(errors) > source_error_seen:
            for label, error in errors[source_error_seen:]:
                counts["source_errors"] += 1
                logger.log(
                    "event_source_error",
                    state=machine.state.value,
                    reason=error.get("kind", "source_error"),
                    source=label,
                    message=error.get("message", ""),
                )
            source_error_seen = len(errors)
        return events

    def consume(events: Iterable[dict], now: float):
        nonlocal last_progress_at, last_progress_type, last_progress_event
        nonlocal pending_model_turn, model_turn_started_at
        nonlocal saw_result, result_is_error, saw_turn_end
        for event in events:
            counts["events"] += 1
            classification = classifier.classify(event)
            logger.set_trace_id(classifier.trace_id)

            if (classification.kind == ProgressKind.PROGRESS
                    and classification.progress_type == "model_turn_start"
                    and pending_model_turn):
                classification = Classification(
                    ProgressKind.NO_PROGRESS,
                    classification.event_type,
                    "repeated model_turn_start inside the same thinking phase",
                    classification.progress_type,
                    classification.key,
                    classification.current_turn,
                )

            if classification.current_turn:
                observed_events.append(event)

            if classification.kind == ProgressKind.PROGRESS:
                counts["progress"] += 1
                last_progress_at = now
                last_progress_type = classification.progress_type or classification.event_type
                last_progress_event = _event_summary(event)
                ptype = classification.progress_type
                if ptype == "model_turn_start":
                    # Only the first start of a cycle is progress, so this is
                    # the cycle anchor.  A repeat is downgraded above.
                    pending_model_turn = True
                    if model_turn_started_at is None:
                        model_turn_started_at = now
                elif ptype in _CLEARS_THINKING:
                    pending_model_turn = False
                    model_turn_started_at = None
                if ptype == "model_turn_complete":
                    saw_result = True
                    result_is_error = bool(event.get("is_error"))
                if machine.state == TurnState.THINKING_GRACE:
                    machine.transition(
                        TurnState.RUNNING, "progress_after_thinking")
                    logger.log("thinking_grace_exited",
                               state=machine.state.value,
                               reason="progress_after_thinking",
                               progress_type=ptype)
                logger.log("progress_detected", state=machine.state.value,
                           reason=classification.reason,
                           event_type=classification.event_type,
                           progress_type=ptype,
                           key=classification.key,
                           pending_model_turn=pending_model_turn)
            else:
                if classification.kind == ProgressKind.UNKNOWN:
                    counts["unknown"] += 1
                else:
                    counts["ignored"] += 1
                    if "duplicate" in classification.reason:
                        counts["duplicates"] += 1
                logger.log("progress_ignored", state=machine.state.value,
                           reason=classification.reason,
                           kind=classification.kind.value,
                           event_type=classification.event_type,
                           key=classification.key)

            if event_type(event) == "turn_end" and classification.current_turn:
                saw_turn_end = True

    def collect_result(final_state: TurnState, reason: str, exit_code,
                       snapshot_path=None, snapshot_error=None) -> dict:
        ended_at = clock()
        ended_wall = time.time()
        evidence = _collect_evidence(
            snapshot_kwargs or {}, turn_id, reason)
        # The runner's own current-turn view is authoritative for this
        # process; the trace file remains the durable snapshot source.
        usage = paid_evidence.usage_for_events(observed_events, reason)
        evidence["usage"] = usage
        budget = paid_evidence.budget_guard([usage], cap_usd)
        process = {
            "pid": getattr(controller, "pid", None),
            "pgid": getattr(controller, "pgid", None),
            "returncode": exit_code,
            "sigterm_sent": sigterm_sent,
            "sigkill_sent": sigkill_sent,
            "exited_at": (_iso_from_wall(process_exited_at)
                          if process_exited_at else None),
            "group_alive": _group_alive(controller),
            "group_reap": dict(group_reap),
        }
        runner_info = {
            "executor_version": EXECUTOR_VERSION,
            "started_at": _iso_from_wall(started_wall),
            "ended_at": _iso_from_wall(ended_wall),
            "final_state": final_state.value,
            "termination_reason": reason,
            "state_history": machine.history,
            "last_progress": {
                "type": last_progress_type,
                "event": last_progress_event,
                "at": _iso_from_wall(started_wall + (
                    last_progress_at - started_at)),
                "age_s": round(ended_at - last_progress_at, 3),
            },
            "pending_model_turn": pending_model_turn,
            "model_turn_started_at": (
                _iso_from_wall(started_wall + (
                    model_turn_started_at - started_at))
                if model_turn_started_at is not None else None),
            "counts": counts,
            "process": process,
        }
        return {
            "schema": RESULT_SCHEMA,
            "executor_version": EXECUTOR_VERSION,
            "session_id": session_id,
            "turn_id": turn_id,
            "trace_id": classifier.trace_id,
            "state": final_state.value,
            "termination_reason": reason,
            "exit_code": exit_code,
            "started_at": _iso_from_wall(started_wall),
            "ended_at": _iso_from_wall(ended_wall),
            "wall_s": round(ended_at - started_at, 3),
            "last_progress_type": last_progress_type,
            "last_progress_age_s": round(ended_at - last_progress_at, 3),
            "state_history": machine.history,
            "counts": counts,
            "sigterm_sent": sigterm_sent,
            "sigkill_sent": sigkill_sent,
            "snapshot_path": snapshot_path,
            "snapshot_error": snapshot_error,
            "event_source": _event_source_report(event_source),
            "runner": runner_info,
            "usage": evidence["usage"],
            "metrics": evidence["metrics"],
            "gate": evidence["gate"],
            "budget": budget,
            "evidence": evidence,
        }

    def capture(final_state: TurnState, reason: str, exit_code):
        nonlocal process_exited_at
        process_exited_at = process_exited_at or clock()
        path, error = _capture_snapshot(
            snapshotter=snapshotter,
            snapshot_kwargs=snapshot_kwargs,
            turn_id=turn_id,
            session_id=session_id,
            trace_id=classifier.trace_id,
            reason=reason,
            exit_code=exit_code,
            machine=machine,
            started_wall=started_wall,
            last_progress_at=last_progress_at,
            last_progress_type=last_progress_type,
            last_progress_event=last_progress_event,
            pending_model_turn=pending_model_turn,
            counts=counts,
            sigterm_sent=sigterm_sent,
            sigkill_sent=sigkill_sent,
            process_exited_at=process_exited_at,
            controller=controller,
            logger=logger,
            workspace_before=workspace_before,
            event_source=event_source,
            group_reap=dict(group_reap),
        )
        return collect_result(
            final_state, reason, exit_code, snapshot_path=path,
            snapshot_error=error)

    def reap_group() -> None:
        """Stop children that outlived a normally-exiting CLI leader."""
        if not _group_alive(controller):
            return
        group_reap["children_found"] = True
        logger.log("group_reap_started", state=machine.state.value,
                   reason="children_outlived_leader",
                   pgid=getattr(controller, "pgid", None))
        try:
            controller.terminate()
            group_reap["sigterm_sent"] = True
        except OSError as exc:
            logger.log("group_reap_sigterm_failed",
                       state=machine.state.value, reason=str(exc))
        deadline = clock() + config.sigkill_wait_s
        while _group_alive(controller) and clock() < deadline:
            sleep(min(config.poll_interval_s, max(0.01, deadline - clock())))
        if _group_alive(controller):
            try:
                controller.kill()
                group_reap["sigkill_sent"] = True
            except OSError as exc:
                logger.log("group_reap_sigkill_failed",
                           state=machine.state.value, reason=str(exc))
            deadline = clock() + config.sigkill_wait_s
            while _group_alive(controller) and clock() < deadline:
                sleep(min(config.poll_interval_s,
                          max(0.01, deadline - clock())))
        group_reap["alive_after_exit"] = _group_alive(controller)
        logger.log("group_reap_finished", state=machine.state.value,
                   reason="children_outlived_leader",
                   alive=group_reap["alive_after_exit"],
                   sigterm_sent=group_reap["sigterm_sent"],
                   sigkill_sent=group_reap["sigkill_sent"])

    def terminate(reason: str):
        nonlocal sigterm_sent, sigkill_sent, process_exited_at
        machine.transition(TurnState.TERMINATING, reason)
        logger.log("terminating", state=machine.state.value, reason=reason,
                   pid=getattr(controller, "pid", None),
                   pgid=getattr(controller, "pgid", None))

        if _process_alive(controller):
            try:
                controller.terminate()
                sigterm_sent = True
                logger.log("sigterm_sent", state=machine.state.value,
                           reason=reason, pid=getattr(controller, "pid", None),
                           pgid=getattr(controller, "pgid", None))
            except OSError as exc:
                logger.log("sigterm_failed", state=machine.state.value,
                           reason=str(exc))
        if not _leader_alive(controller):
            process_exited_at = process_exited_at or clock()

        deadline = clock() + config.sigterm_wait_s
        while _process_alive(controller) and clock() < deadline:
            sleep(min(config.poll_interval_s, max(0.01, deadline - clock())))

        if _process_alive(controller):
            try:
                controller.kill()
                sigkill_sent = True
                logger.log("sigkill_sent", state=machine.state.value,
                           reason=reason, pid=getattr(controller, "pid", None),
                           pgid=getattr(controller, "pgid", None))
            except OSError as exc:
                logger.log("sigkill_failed", state=machine.state.value,
                           reason=str(exc))
            kill_deadline = clock() + config.sigkill_wait_s
            while _process_alive(controller) and clock() < kill_deadline:
                sleep(min(config.poll_interval_s,
                          max(0.01, kill_deadline - clock())))

        pump_stdout()
        exit_code = controller.poll()
        if exit_code is not None and process_exited_at is None:
            process_exited_at = clock()
        group_alive = _group_alive(controller)
        if group_alive:
            logger.log("group_leftover", state=machine.state.value,
                       reason=reason,
                       pgid=getattr(controller, "pgid", None))
        machine.transition(TurnState.ABORTED, reason)
        logger.log("turn_aborted", state=machine.state.value, reason=reason,
                   exit_code=exit_code, sigterm_sent=sigterm_sent,
                   sigkill_sent=sigkill_sent, group_alive=group_alive)
        return capture(TurnState.ABORTED, reason, exit_code)

    while True:
        pump_stdout()
        now = clock()
        consume(drain_events(), now)

        exit_code = controller.poll()
        if exit_code is not None:
            # Children must not survive the CLI leader; stop them first so the
            # final drain sees a quiet file set.
            reap_group()
            pump_stdout()
            consume(drain_events(), clock())
            process_exited_at = process_exited_at or clock()
            if saw_result and not result_is_error and exit_code == 0:
                machine.transition(TurnState.COMPLETED, "result")
                logger.log("turn_completed", state=machine.state.value,
                           reason="result", exit_code=exit_code)
                return collect_result(TurnState.COMPLETED, "result", exit_code)
            if saw_result and result_is_error:
                reason = "result_is_error"
            elif exit_code != 0:
                reason = "cli_nonzero_exit"
            elif saw_turn_end:
                machine.transition(TurnState.COMPLETED, "turn_end")
                logger.log("turn_completed", state=machine.state.value,
                           reason="turn_end", exit_code=exit_code)
                return collect_result(TurnState.COMPLETED, "turn_end",
                                      exit_code)
            else:
                reason = "cli_exit_without_result"
            machine.transition(TurnState.FAILED, reason)
            logger.log("turn_completed", state=machine.state.value,
                       reason=reason, exit_code=exit_code)
            return capture(TurnState.FAILED, reason, exit_code)

        now = clock()
        elapsed = now - started_at
        since_progress = now - last_progress_at

        if elapsed >= config.absolute_timeout_s:
            machine.transition(
                TurnState.ABSOLUTE_TIMEOUT, "absolute_wall_clock")
            logger.log("absolute_timeout", state=machine.state.value,
                       reason="absolute_wall_clock",
                       elapsed_s=round(elapsed, 3))
            return terminate("absolute_timeout")

        if machine.state == TurnState.RUNNING:
            if since_progress >= config.no_progress_timeout_s:
                if pending_model_turn:
                    origin = (model_turn_started_at
                              if model_turn_started_at is not None
                              else last_progress_at)
                    grace_deadline = origin + config.thinking_grace_s
                    machine.transition(
                        TurnState.THINKING_GRACE,
                        "model_turn_start_without_assistant_message")
                    logger.log(
                        "thinking_grace_entered",
                        state=machine.state.value,
                        reason="model_turn_start_without_assistant_message",
                        grace_deadline_s=round(
                            grace_deadline - started_at, 3),
                        grace_origin_s=round(origin - started_at, 3),
                        pending_model_turn=True)
                else:
                    machine.transition(
                        TurnState.NO_PROGRESS_TIMEOUT, "no_effective_progress")
                    logger.log("no_progress_timeout",
                               state=machine.state.value,
                               reason="no_effective_progress",
                               since_progress_s=round(since_progress, 3))
                    return terminate("no_progress_timeout")
        elif machine.state == TurnState.THINKING_GRACE:
            origin = (model_turn_started_at
                      if model_turn_started_at is not None
                      else last_progress_at)
            grace_deadline = origin + config.thinking_grace_s
            if now >= grace_deadline:
                machine.transition(
                    TurnState.NO_PROGRESS_TIMEOUT,
                    "thinking_grace_expired")
                logger.log("no_progress_timeout",
                           state=machine.state.value,
                           reason="thinking_grace_expired",
                           since_progress_s=round(since_progress, 3))
                return terminate("thinking_grace_timeout")

        sleep(config.poll_interval_s)


def _event_summary(event: dict) -> dict:
    keep = (
        "event",
        "turn_id",
        "trace_id",
        "tool_use_id",
        "name",
        "index",
        "source",
        "artifact_id",
        "status",
        "seq",
        "stage",
        "first_frame_source",
        "_line_no",
    )
    return {key: event.get(key) for key in keep if event.get(key) is not None}


def _collect_evidence(snapshot_kwargs: dict, turn_id: str, reason: str):
    return paid_evidence.collect_turn_evidence(
        trace_path=snapshot_kwargs.get("trace_path", ""),
        metrics_path=snapshot_kwargs.get("metrics_path", ""),
        desktop_log=snapshot_kwargs.get("desktop_log", ""),
        turn_id=turn_id,
        trace_start_line=snapshot_kwargs.get("trace_start_line", 0),
        trace_end_line=snapshot_kwargs.get("trace_end_line"),
        gate_start_line=snapshot_kwargs.get("gate_start_line", 0),
        gate_end_line=snapshot_kwargs.get("gate_end_line"),
        termination_reason=reason,
    )


def _capture_snapshot(
    *,
    snapshotter,
    snapshot_kwargs,
    turn_id,
    session_id,
    trace_id,
    reason,
    exit_code,
    machine,
    started_wall,
    last_progress_at,
    last_progress_type,
    last_progress_event,
    pending_model_turn,
    counts,
    sigterm_sent,
    sigkill_sent,
    process_exited_at,
    controller,
    logger,
    workspace_before,
    event_source=None,
    group_reap=None,
):
    kwargs = dict(snapshot_kwargs or {})
    for name in ("runtime_dir", "workspace_dir", "display_dir", "trace_path",
                 "metrics_path", "desktop_log"):
        kwargs.setdefault(name, "")
    runtime_dir = kwargs.get("runtime_dir", "")
    output_path = kwargs.get("output_path")
    if output_path is None:
        output_path = _default_snapshot_path(runtime_dir, turn_id)
    else:
        output_path = _unique_snapshot_path(output_path)
    kwargs.update(
        {
            "turn_id": turn_id,
            "session_id": session_id,
            "trace_id": trace_id,
            "termination_reason": reason,
            "process_returncode": exit_code,
            "output_path": output_path,
            "workspace_before": workspace_before,
            "runner_info": {
                "executor_version": EXECUTOR_VERSION,
                "started_at": _iso_from_wall(started_wall),
                "final_state": machine.state.value,
                "termination_reason": reason,
                "state_history": machine.history,
                "last_progress": {
                    "type": last_progress_type,
                    "event": last_progress_event,
                    "age_s": round(
                        (process_exited_at or last_progress_at)
                        - last_progress_at, 3),
                },
                "pending_model_turn": pending_model_turn,
                "counts": counts,
                "process": {
                    "pid": getattr(controller, "pid", None),
                    "pgid": getattr(controller, "pgid", None),
                    "returncode": exit_code,
                    "sigterm_sent": sigterm_sent,
                    "sigkill_sent": sigkill_sent,
                    "exited_at": (_iso_from_wall(process_exited_at)
                                  if process_exited_at else None),
                    "group_alive": _group_alive(controller),
                    "group_reap": dict(group_reap or {}),
                },
                "event_source": (_event_source_report(event_source)
                                 if event_source is not None else None),
            },
        }
    )

    logger.log("abort_snapshot_started", state=machine.state.value,
               reason=reason, output_path=output_path)
    write = snapshotter or paid_evidence.capture_abort_snapshot
    try:
        snapshot = write(**kwargs)
        path = None
        if isinstance(snapshot, dict):
            path = snapshot.get("snapshot_path")
        path = path or output_path
        logger.log("abort_snapshot_completed", state=machine.state.value,
                   reason=reason, output_path=path)
        return path, None
    except Exception as exc:  # snapshot failure must stay visible
        logger.log("abort_snapshot_failed", state=machine.state.value,
                   reason=reason, error="{}: {}".format(
                       type(exc).__name__, exc), output_path=output_path)
        return output_path, "{}: {}".format(type(exc).__name__, exc)
