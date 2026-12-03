"""Turn-scoped evidence helpers for paid Klina runs.

Attributing evidence by "last row" leaks across turns: a timed-out turn with
no metrics row inherits the previous turn's metrics, usage comes only from
``result`` events, and gate counts are cumulative over the whole desktop log.
These helpers make every fact a turn must carry explicit:

* metrics are matched by ``turn_id`` only, and missing rows stay missing;
* usage without a ``result`` event is incomplete, never zero;
* gate events are read from a per-turn log offset window (and any turn id in
  the line must match);
* an aborted turn produces a readable snapshot without touching the Agent
  workspace or the published display artifacts.

Only the Python standard library is used.  These helpers never call a model,
start the bridge, or write to a workspace.
"""

from __future__ import annotations

import json
import os
import re
import stat
import time
from datetime import datetime, timezone

SCHEMA_METRICS = "klina.turn_metrics.v1"
SCHEMA_ABORT = "klina.abort_snapshot.v1"

# Peak prices (USD per token).
PEAK_INPUT_MISS_USD = 0.30 / 1_000_000.0
PEAK_INPUT_HIT_USD = 0.006 / 1_000_000.0
PEAK_OUTPUT_USD = 1.20 / 1_000_000.0

TURN_ID_RE = re.compile(r"\bturn ([0-9a-fA-F][0-9a-fA-F-]{7,})")
ADOPTED_TURN_RE = re.compile(r"adopted turn ([0-9a-fA-F][0-9a-fA-F-]{7,})")


def _utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def _as_int(value):
    if value is None or isinstance(value, bool):
        return None
    try:
        return int(value)
    except (TypeError, ValueError):
        return None


def _as_float(value):
    if value is None or isinstance(value, bool):
        return None
    try:
        return float(value)
    except (TypeError, ValueError):
        return None


def line_count(path: str) -> int:
    """Number of newline-terminated or final unterminated lines in *path*."""
    if not path or not os.path.exists(path):
        return 0
    count = 0
    with open(path, "rb") as handle:
        for _ in handle:
            count += 1
    return count


def read_lines(path: str, start: int = 0, end: int | None = None):
    """Read lines ``[start, end)`` without reading the whole file first."""
    if not path or not os.path.exists(path):
        return []
    start = max(0, int(start or 0))
    if end is not None:
        end = max(start, int(end))
    out = []
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        for index, line in enumerate(handle):
            if index < start:
                continue
            if end is not None and index >= end:
                break
            out.append(line.rstrip("\n"))
    return out


def read_jsonl(path: str):
    rows = []
    for line in read_lines(path):
        line = line.strip()
        if not line:
            continue
        try:
            value = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(value, dict):
            rows.append(value)
    return rows


def find_adopted_turn(desktop_log: str, start_line: int = 0):
    """Return the first turn id the desktop adopted after *start_line*."""
    for line in read_lines(desktop_log, start_line):
        match = ADOPTED_TURN_RE.search(line)
        if match:
            return match.group(1)
    return None


def metrics_for_turn(metrics_path: str, turn_id: str):
    """Return the metrics row for exactly *turn_id*.

    Never falls back to an earlier row.  A turn without a row is marked
    ``missing`` / ``incomplete``; a caller cannot mistake it for success.
    """
    if not turn_id:
        return {
            "turn_id": None,
            "metrics_status": "unknown",
            "metrics_incomplete": True,
            "reason": "no turn_id",
            "record": None,
        }
    match = None
    rows_seen = 0
    for row in read_jsonl(metrics_path):
        rows_seen += 1
        if str(row.get("turn_id") or "") == str(turn_id):
            match = row
    if match is None:
        return {
            "turn_id": str(turn_id),
            "metrics_status": "missing",
            "metrics_incomplete": True,
            "reason": "no metrics row for this turn",
            "rows_seen": rows_seen,
            "record": None,
        }
    return {
        "turn_id": str(turn_id),
        "metrics_status": "complete",
        "metrics_incomplete": False,
        "rows_seen": rows_seen,
        "record": match,
    }


def trace_window(trace_path: str, start_line: int = 0, end_line: int | None = None):
    """Events from a per-turn offset window, narrowed to one trace id.

    ``start_line`` must be taken before the turn is submitted.  If the window
    contains a ``turn_start`` event its ``trace_id`` wins; otherwise the
    window is reported as ``missing_turn_start`` rather than silently mixing
    traces.
    """
    # read_jsonl loses line positions, so read the window explicitly.
    lines = read_lines(trace_path, start_line, end_line)
    events = []
    for line in lines:
        line = line.strip()
        if not line:
            continue
        try:
            row = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(row, dict):
            events.append(row)

    trace_id = None
    for event in events:
        if event.get("event") == "turn_start" and event.get("trace_id"):
            trace_id = str(event["trace_id"])
            break
    status = "window"
    if trace_id is None:
        status = "missing_turn_start"
    else:
        events = [
            event for event in events
            if str(event.get("trace_id") or "") == trace_id
        ]
    return {
        "trace_id": trace_id,
        "trace_status": status,
        "start_line": start_line,
        "end_line": end_line,
        "events": events,
    }


def peak_cost_usd(input_tokens, cache_read_input_tokens, output_tokens):
    """Peak-price cost for the token counters, or None when any is absent."""
    input_tokens = _as_int(input_tokens)
    cache_hit = _as_int(cache_read_input_tokens)
    output_tokens = _as_int(output_tokens)
    if input_tokens is None or output_tokens is None:
        return None
    if cache_hit is None:
        cache_hit = 0
    return (
        input_tokens * PEAK_INPUT_MISS_USD
        + cache_hit * PEAK_INPUT_HIT_USD
        + output_tokens * PEAK_OUTPUT_USD
    )


def usage_for_events(events, termination_reason: str = "result"):
    """Usage for one turn, with an explicit incomplete/unknown branch.

    A killed CLI has no ``result`` event.  Its cost is unknown, not zero; the
    last token counters seen in the trace are kept as ``last_known_*``.
    """
    results = [event for event in events if event.get("event") == "result"]
    if results:
        result = results[-1]
        input_tokens = _as_int(result.get("input_tokens"))
        output_tokens = _as_int(result.get("output_tokens"))
        cache_hit = _as_int(result.get("cache_read_input_tokens"))
        cache_create = _as_int(result.get("cache_creation_input_tokens"))
        cli_cost = _as_float(result.get("total_cost_usd"))
        derived = peak_cost_usd(input_tokens, cache_hit, output_tokens)
        complete = input_tokens is not None and output_tokens is not None
        if complete:
            cost_status = "reported" if cli_cost is not None else "derived"
        else:
            cost_status = "unknown"
        return {
            "usage_status": "complete" if complete else "incomplete",
            "usage_incomplete": not complete,
            "termination_reason": termination_reason,
            "input_tokens": input_tokens,
            "output_tokens": output_tokens,
            "cache_read_input_tokens": cache_hit,
            "cache_creation_input_tokens": cache_create,
            "last_known_input_tokens": input_tokens,
            "last_known_output_tokens": output_tokens,
            "last_known_cost_usd": cli_cost,
            "cli_reported_cost_usd": cli_cost,
            "peak_cost_usd": derived,
            "cost_status": cost_status,
            "budget_charge_usd": derived,
            "budget_settled": bool(complete and derived is not None),
            "budget_unsettled": not (complete and derived is not None),
        }

    last = None
    for event in reversed(events):
        if any(
            key in event
            for key in (
                "input_tokens",
                "output_tokens",
                "cache_read_input_tokens",
                "total_cost_usd",
            )
        ):
            last = event
            break
    return {
        "usage_status": "incomplete",
        "usage_incomplete": True,
        "termination_reason": termination_reason,
        "input_tokens": None,
        "output_tokens": None,
        "cache_read_input_tokens": None,
        "cache_creation_input_tokens": None,
        "last_known_input_tokens": _as_int(last.get("input_tokens")) if last else None,
        "last_known_output_tokens": (
            _as_int(last.get("output_tokens")) if last else None
        ),
        "last_known_cost_usd": (
            _as_float(last.get("total_cost_usd")) if last else None
        ),
        "cli_reported_cost_usd": None,
        "peak_cost_usd": None,
        "cost_status": "unknown",
        "budget_charge_usd": None,
        "budget_settled": False,
        "budget_unsettled": True,
    }


def _gate_is_open(line: str) -> bool:
    return "Visual gate: open after " in line


def _gate_is_failed(line: str) -> bool:
    return "Visual gate: failed at " in line


def _gate_is_paused(line: str) -> bool:
    return "Visual gate: first-frame deadline paused" in line


def _gate_is_resumed(line: str) -> bool:
    return "Visual gate: first-frame deadline resumed" in line


def _gate_is_required(line: str) -> bool:
    return "Visual gate: holding text and speech for turn " in line


def _gate_stage(line: str):
    marker = "Visual gate: failed at "
    if marker not in line:
        return None
    rest = line.split(marker, 1)[1]
    return rest.split(" ", 1)[0].strip() or None


def gate_window(
    desktop_log: str,
    start_line: int = 0,
    end_line: int | None = None,
    expected_turn_id: str | None = None,
):
    """Gate events inside ``[start_line, end_line)`` only.

    A missing log, a reversed window, or a window without a turn start is
    ``unknown`` with ``None`` counts --- never a PASS with zero.  An empty but
    valid window is a known zero.  Lines that carry a turn id are additionally
    checked against *expected_turn_id*; foreign turn ids are reported and do
    not count as this turn's open.
    """
    if not desktop_log or not os.path.exists(desktop_log):
        return {
            "gate_status": "unknown",
            "reason": "desktop log missing",
            "start_line": start_line,
            "end_line": end_line,
            "gate_required": None,
            "gate_open": None,
            "gate_failed": None,
            "gate_timeout": None,
            "gate_pause": None,
            "gate_resume": None,
            "gate_turn_ids": [],
            "gate_foreign_turn_ids": [],
            "gate_failed_stages": {},
            "gate_attribution": "unknown",
            "gate_state": "unknown",
        }
    total = line_count(desktop_log)
    start_line = int(start_line or 0)
    effective_end = total if end_line is None else int(end_line)
    if start_line < 0 or effective_end < start_line or start_line > total:
        return {
            "gate_status": "unknown",
            "reason": "invalid log window",
            "start_line": start_line,
            "end_line": end_line,
            "gate_required": None,
            "gate_open": None,
            "gate_failed": None,
            "gate_timeout": None,
            "gate_pause": None,
            "gate_resume": None,
            "gate_turn_ids": [],
            "gate_foreign_turn_ids": [],
            "gate_failed_stages": {},
            "gate_attribution": "unknown",
            "gate_state": "unknown",
        }

    counts = {
        "gate_required": 0,
        "gate_open": 0,
        "gate_failed": 0,
        "gate_timeout": 0,
        "gate_pause": 0,
        "gate_resume": 0,
    }
    turn_ids = []
    foreign_turn_ids = []
    stages = {}
    last_gate_line = None
    expected = str(expected_turn_id) if expected_turn_id else None
    for line in read_lines(desktop_log, start_line, effective_end):
        if "Visual gate:" not in line:
            continue
        line_turn = None
        match = TURN_ID_RE.search(line)
        if match:
            line_turn = match.group(1)
        if line_turn:
            if line_turn not in turn_ids:
                turn_ids.append(line_turn)
            if expected and line_turn != expected:
                if line_turn not in foreign_turn_ids:
                    foreign_turn_ids.append(line_turn)

        # A line naming another turn belongs to that turn, not this window.
        if expected and line_turn and line_turn != expected:
            continue
        last_gate_line = line
        if _gate_is_required(line):
            counts["gate_required"] += 1
        if _gate_is_open(line):
            counts["gate_open"] += 1
        if _gate_is_failed(line):
            counts["gate_failed"] += 1
            stage = _gate_stage(line)
            if stage:
                stages[stage] = stages.get(stage, 0) + 1
                if "timeout" in stage or stage == "window_not_visible":
                    counts["gate_timeout"] += 1
        if _gate_is_paused(line):
            counts["gate_pause"] += 1
        if _gate_is_resumed(line):
            counts["gate_resume"] += 1

    if expected and foreign_turn_ids and not turn_ids.count(expected):
        attribution = "mismatch"
    elif expected:
        attribution = "turn_id+window"
    else:
        attribution = "window"
    state = "unknown"
    if last_gate_line:
        if _gate_is_open(last_gate_line):
            state = "open"
        elif _gate_is_failed(last_gate_line):
            state = "failed"
        elif _gate_is_paused(last_gate_line):
            state = "paused"
        elif _gate_is_resumed(last_gate_line):
            state = "resumed"
        elif _gate_is_required(last_gate_line):
            state = "holding"
        else:
            state = "other"
    return {
        "gate_status": "window",
        "reason": None,
        "start_line": start_line,
        "end_line": effective_end,
        "gate_required": counts["gate_required"],
        "gate_open": counts["gate_open"],
        "gate_failed": counts["gate_failed"],
        "gate_timeout": counts["gate_timeout"],
        "gate_pause": counts["gate_pause"],
        "gate_resume": counts["gate_resume"],
        "gate_turn_ids": turn_ids,
        "gate_foreign_turn_ids": foreign_turn_ids,
        "gate_failed_stages": stages,
        "gate_attribution": attribution,
        "gate_state": state,
        "last_gate_line": last_gate_line,
    }


def collect_turn_evidence(
    trace_path: str,
    metrics_path: str,
    desktop_log: str,
    turn_id: str,
    trace_start_line: int = 0,
    trace_end_line: int | None = None,
    gate_start_line: int = 0,
    gate_end_line: int | None = None,
    termination_reason: str = "result",
):
    """Metrics, usage and gate facts for one turn, never shared across turns."""
    window = trace_window(trace_path, trace_start_line, trace_end_line)
    return {
        "turn_id": turn_id,
        "trace_id": window["trace_id"],
        "trace_status": window["trace_status"],
        "trace_start_line": trace_start_line,
        "trace_end_line": trace_end_line,
        "gate_start_line": gate_start_line,
        "gate_end_line": gate_end_line,
        "metrics": metrics_for_turn(metrics_path, turn_id),
        "usage": usage_for_events(window["events"], termination_reason),
        "gate": gate_window(
            desktop_log,
            gate_start_line,
            gate_end_line,
            expected_turn_id=turn_id,
        ),
        "last_event": _last_event(window["events"]),
        "last_tool_result": _last_tool_result(window["events"]),
        "last_model_message": _last_model_message(window["events"]),
        "cli_exit": _last_event_named(window["events"], "cli_exit"),
        "turn_end": _last_event_named(window["events"], "turn_end"),
    }


def _last_event(events):
    if not events:
        return None
    event = events[-1]
    return {
        "ts": event.get("ts"),
        "event": event.get("event"),
        "t_ms": event.get("t_ms"),
        "trace_id": event.get("trace_id"),
    }


def _last_event_named(events, name):
    for event in reversed(events):
        if event.get("event") == name:
            return {
                "ts": event.get("ts"),
                "event": name,
                "t_ms": event.get("t_ms"),
                "raw": event,
            }
    return None


def _last_tool_result(events):
    for event in reversed(events):
        if event.get("event") != "tool_result":
            continue
        return {
            "ts": event.get("ts"),
            "name": event.get("name"),
            "tool_use_id": event.get("tool_use_id"),
            "duration_ms": event.get("duration_ms"),
            "result_bytes": event.get("result_bytes"),
            "is_error": event.get("is_error"),
            "input_in_trace": False,
        }
    return None


def _last_model_message(events):
    for event in reversed(events):
        if event.get("event") != "assistant_message":
            continue
        kinds = []
        if event.get("tool_calls"):
            kinds.append("tool_calls")
        if _as_int(event.get("text_chars")):
            kinds.append("text")
        if _as_int(event.get("thinking_chars")):
            kinds.append("thinking")
        return {
            "ts": event.get("ts"),
            "index": event.get("index"),
            "kinds": kinds or ["empty"],
            "text_chars": event.get("text_chars"),
            "thinking_chars": event.get("thinking_chars"),
            "tool_call_count": len(event.get("tool_calls") or []),
        }
    return None


def _workspace_summary(workspace_dir: str):
    if not workspace_dir or not os.path.isdir(workspace_dir):
        return {
            "path": workspace_dir,
            "available": False,
            "files": [],
            "file_count": 0,
            "total_bytes": 0,
        }
    files = []
    total = 0
    for root, dirs, names in os.walk(workspace_dir):
        dirs[:] = sorted(d for d in dirs if d not in (".git",))
        for name in sorted(names):
            path = os.path.join(root, name)
            rel = os.path.relpath(path, workspace_dir)
            try:
                info = os.lstat(path)
            except OSError:
                files.append({"path": rel, "kind": "unreadable"})
                continue
            if stat.S_ISLNK(info.st_mode):
                files.append({"path": rel, "kind": "symlink"})
                continue
            files.append(
                {
                    "path": rel,
                    "kind": "file",
                    "bytes": info.st_size,
                    "mtime": info.st_mtime,
                }
            )
            total += info.st_size
    return {
        "path": workspace_dir,
        "available": True,
        "files": files,
        "file_count": len(files),
        "total_bytes": total,
    }


def workspace_changes(before, after):
    """Created / modified / deleted files between two workspace summaries.

    Neither summary is changed.  Only file names, sizes and mtimes are used;
    file contents are never read into the snapshot.
    """

    def entries(value):
        if isinstance(value, dict):
            value = value.get("files") or []
        result = {}
        for item in value or []:
            if isinstance(item, dict) and item.get("path"):
                result[item["path"]] = {
                    "bytes": item.get("bytes"),
                    "mtime": item.get("mtime"),
                }
        return result

    old = entries(before)
    new = entries(after)
    created = sorted(path for path in new if path not in old)
    deleted = sorted(path for path in old if path not in new)
    modified = []
    for path in sorted(set(old) & set(new)):
        old_item = old[path]
        new_item = new[path]
        if (
            old_item.get("bytes") != new_item.get("bytes")
            or old_item.get("mtime") != new_item.get("mtime")
        ):
            modified.append(
                {
                    "path": path,
                    "bytes_before": old_item.get("bytes"),
                    "bytes_after": new_item.get("bytes"),
                    "mtime_before": old_item.get("mtime"),
                    "mtime_after": new_item.get("mtime"),
                }
            )
    return {
        "created": created,
        "modified": modified,
        "deleted": deleted,
        "changed": bool(created or modified or deleted),
    }


def _artifact_summary(display_dir: str):
    if not display_dir or not os.path.isdir(display_dir):
        return {
            "path": display_dir,
            "available": False,
            "artifacts": [],
            "staging": {"present": False, "stages": []},
        }
    artifacts = []
    for name in sorted(os.listdir(display_dir)):
        path = os.path.join(display_dir, name)
        if not os.path.isdir(path) or name.startswith("."):
            continue
        manifest_path = os.path.join(path, "display.manifest.json")
        entry = {"artifact_id": name, "path": path}
        if os.path.exists(manifest_path):
            try:
                with open(manifest_path, "r", encoding="utf-8") as handle:
                    manifest = json.load(handle)
            except (OSError, json.JSONDecodeError):
                manifest = None
            if isinstance(manifest, dict):
                entry.update(
                    {
                        "manifest_status": "present",
                        "artifact_id": manifest.get("artifact_id") or name,
                        "version": manifest.get("version"),
                        "kind": manifest.get("kind"),
                        "backend": manifest.get("backend"),
                        "entry": manifest.get("entry"),
                        "turn_id": manifest.get("turn_id"),
                        "session_id": manifest.get("session_id"),
                        "content_hash": manifest.get("content_hash"),
                        "files": manifest.get("files") or [],
                    }
                )
            else:
                entry["manifest_status"] = "unreadable"
        else:
            entry["manifest_status"] = "missing"
        artifacts.append(entry)

    staging_dir = os.path.join(display_dir, ".staging")
    stages = []
    if os.path.isdir(staging_dir):
        for name in sorted(os.listdir(staging_dir)):
            stage_path = os.path.join(staging_dir, name)
            file_count = 0
            total = 0
            if os.path.isdir(stage_path):
                for root, _dirs, names in os.walk(stage_path):
                    for file_name in names:
                        file_count += 1
                        try:
                            total += os.path.getsize(os.path.join(root, file_name))
                        except OSError:
                            pass
            stages.append(
                {"stage": name, "file_count": file_count, "total_bytes": total}
            )
    return {
        "path": display_dir,
        "available": True,
        "artifacts": artifacts,
        "staging": {"present": bool(stages), "stages": stages},
    }


def _last_display_status(path: str, turn_id: str | None = None):
    """Last display status row, preferring the row this turn wrote.

    ``display-status.jsonl`` is append-only across turns.  When *turn_id* is
    given, a later row for another turn must not be presented as this turn's
    display state.  Older logs without ``task_id`` fall back to the last row.
    """
    if not path or not os.path.exists(path):
        return None
    rows = []
    for line in read_lines(path):
        line = line.strip()
        if not line:
            continue
        try:
            row = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(row, dict):
            rows.append(row)
    if not rows:
        return None
    last = rows[-1]
    if turn_id:
        own = [row for row in rows if row.get("task_id") == turn_id]
        if own:
            last = own[-1]
        elif any("task_id" in row for row in rows):
            return None
    keys = (
        "ts",
        "session_id",
        "instance_id",
        "task_id",
        "artifact_id",
        "artifact_version",
        "instance_role",
        "switch_basis",
        "real_first_frame",
        "state",
        "visible",
        "first_frame_source",
        "first_frame_ms",
        "first_frame_evidence",
    )
    return {key: last.get(key) for key in keys if key in last}


def capture_abort_snapshot(
    *,
    runtime_dir: str,
    workspace_dir: str,
    display_dir: str,
    trace_path: str,
    metrics_path: str,
    desktop_log: str,
    turn_id: str,
    termination_reason: str,
    trace_id: str | None = None,
    session_id: str | None = None,
    process_returncode=None,
    trace_start_line: int = 0,
    trace_end_line: int | None = None,
    gate_start_line: int = 0,
    gate_end_line: int | None = None,
    display_status_path: str | None = None,
    workspace_before=None,
    output_path: str | None = None,
    runner_info: dict | None = None,
):
    """Capture enough evidence to explain an aborted turn.

    Reads only.  The workspace, display artifacts and staging directories are
    never cleaned, rewritten or completed.  If *output_path* is given the
    snapshot is written atomically inside the runtime directory.  *runner_info*
    is optional executor/state-machine detail supplied by the progress-aware
    runner; it never replaces the evidence collected here.
    """
    evidence = collect_turn_evidence(
        trace_path=trace_path,
        metrics_path=metrics_path,
        desktop_log=desktop_log,
        turn_id=turn_id,
        trace_start_line=trace_start_line,
        trace_end_line=trace_end_line,
        gate_start_line=gate_start_line,
        gate_end_line=gate_end_line,
        termination_reason=termination_reason,
    )
    artifacts = _artifact_summary(display_dir)
    workspace = _workspace_summary(workspace_dir)
    if workspace_before is not None:
        workspace["changes"] = workspace_changes(workspace_before, workspace)
    else:
        workspace["changes"] = {"available": False}
    display_status = _last_display_status(
        display_status_path or "", turn_id=turn_id)
    metrics = evidence["metrics"]
    usage = evidence["usage"]

    resolved_trace_id = trace_id or evidence.get("trace_id")
    resolved_session_id = session_id
    if resolved_session_id is None and metrics.get("record"):
        resolved_session_id = metrics["record"].get("session_id")
    if resolved_session_id is None and display_status:
        resolved_session_id = display_status.get("session_id")

    active = None
    if display_status:
        active = {
            "artifact_id": display_status.get("artifact_id"),
            "version": display_status.get("artifact_version"),
            "task_id": display_status.get("task_id"),
            "state": display_status.get("state"),
            "visible": display_status.get("visible"),
            "real_first_frame": display_status.get("real_first_frame"),
            "first_frame_source": display_status.get("first_frame_source"),
            "last_status_ts": display_status.get("ts"),
        }
    snapshot = {
        "schema": SCHEMA_ABORT,
        "captured_at": _utc_now(),
        "runtime_dir": runtime_dir,
        "turn_id": turn_id,
        "trace_id": resolved_trace_id,
        "session_id": resolved_session_id,
        "termination_reason": termination_reason,
        "process_returncode": process_returncode,
        "trace_status": evidence["trace_status"],
        "last_event": evidence["last_event"],
        "last_event_age_s": _event_age_seconds(evidence["last_event"]),
        "last_tool_call": evidence["last_tool_result"],
        "last_tool_result": evidence["last_tool_result"],
        "last_model_message": evidence["last_model_message"],
        "cli_exit": evidence["cli_exit"],
        "turn_end": evidence["turn_end"],
        "workspace": workspace,
        "artifacts": artifacts,
        "staging": artifacts["staging"],
        "display": {
            "last_status": display_status,
            "active": active,
        },
        "gate": evidence["gate"],
        "metrics": {
            "status": metrics["metrics_status"],
            "incomplete": metrics["metrics_incomplete"],
            "reason": metrics.get("reason"),
            "record": metrics.get("record"),
        },
        "usage": usage,
        "as_of": {
            "metrics_status": metrics["metrics_status"],
            "usage_status": usage["usage_status"],
            "cost_status": usage["cost_status"],
            "gate_status": evidence["gate"]["gate_status"],
            "gate_state": evidence["gate"]["gate_state"],
            "gate_open": evidence["gate"]["gate_open"],
        },
    }
    if runner_info is not None:
        snapshot["runner"] = runner_info
    if output_path:
        _write_atomic(output_path, snapshot)
        snapshot["snapshot_path"] = output_path
    return snapshot


def _event_age_seconds(last_event):
    if not last_event or not last_event.get("ts"):
        return None
    try:
        stamp = datetime.fromisoformat(str(last_event["ts"]))
    except ValueError:
        return None
    # Bridge timestamps are local, naive ISO strings; timestamp() already
    # interprets a naive value in local time.
    return max(0.0, time.time() - stamp.timestamp())


def _write_atomic(path: str, value):
    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as handle:
        json.dump(value, handle, ensure_ascii=False, indent=2, sort_keys=True)
        handle.write("\n")
    os.replace(tmp, path)


def budget_guard(usages, cap_usd):
    """Budget view that keeps unsettled turns visible.

    Settled usage is summed.  Unsettled turns contribute no guessed cost, but
    are counted so a caller cannot treat "unknown" as "free".
    """
    settled = 0.0
    unsettled = []
    for usage in usages:
        if usage.get("budget_settled") and usage.get("budget_charge_usd") is not None:
            settled += float(usage["budget_charge_usd"])
        else:
            unsettled.append(
                {
                    "termination_reason": usage.get("termination_reason"),
                    "last_known_cost_usd": usage.get("last_known_cost_usd"),
                }
            )
    # An unsettled turn has no trustworthy cost. It must not be counted as
    # zero: the upper bound is unknown, so the remaining amount is unknown and
    # the cap cannot be declared satisfied until the turn is reconciled.
    return {
        "cap_usd": cap_usd,
        "settled_usd": settled,
        "remaining_usd": (None if cap_usd is None or unsettled
                          else cap_usd - settled),
        "within_cap": (None if cap_usd is None
                       else settled <= cap_usd and not unsettled),
        "unsettled_turns": unsettled,
        "unsettled_count": len(unsettled),
        "budget_complete": not unsettled,
    }
