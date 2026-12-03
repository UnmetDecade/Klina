#!/usr/bin/env python3
"""Content-free per-turn metrics for the Klina Claude Code bridge.

The CLI's final ``result`` event is the only source of token totals.  This
module never sums per-message usage (that double-counts a turn) and never
stores prompts, replies, tool arguments or tool results.  A missing value is
reported as ``null`` plus an availability string, never as a fabricated zero.

Cost has two distinct fields:

* ``cli_reported_usd`` — the number the CLI printed for this turn;
* ``provider_billed_usd`` — left null: the bridge has no provider invoice.

They are not interchangeable.  G2's provider bill was never queried, so a
cost report that presents the CLI number as a bill is wrong.
"""

import json
import os
import sys
import time

SCHEMA = "klina.turn_metrics.v1"


def _positive_number(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    return value


def _metric(value, availability="reported"):
    return {"value": value,
            "availability": availability if value is not None
            else "unavailable"}


def _usage(document):
    value = document.get("usage") if isinstance(document, dict) else None
    return value if isinstance(value, dict) else {}


def _thinking(usage):
    details = usage.get("output_tokens_details")
    if isinstance(details, dict):
        return details.get("thinking_tokens")
    return None


def _total_path():
    explicit = os.environ.get("KLINA_TURN_METRICS_FILE", "").strip()
    if explicit:
        return os.path.abspath(explicit)
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "").strip()
    if runtime:
        return os.path.join(runtime, "context", "turn-metrics.jsonl")
    home = os.path.expanduser("~")
    if home and home != "~":
        return os.path.join(home, "Library", "Application Support", "Klina",
                            "context", "turn-metrics.jsonl")
    return "/tmp/klina-context/turn-metrics.jsonl"


def _runtime_context(value):
    """Normalize the desktop's runtime snapshot; never invent a viewport."""
    if not isinstance(value, dict):
        return {"availability": "unavailable", "revision": None,
                "viewport_css": None, "source": None, "status": None,
                "measured_at": None, "heartbeat_at": None,
                "context_id": None, "desktop_pid": None}
    viewport = value.get("viewport_css")
    if (not isinstance(viewport, dict)
            or not isinstance(viewport.get("width"), (int, float))
            or not isinstance(viewport.get("height"), (int, float))
            or viewport.get("width") <= 0
            or viewport.get("height") <= 0):
        viewport = None
    return {
        "availability": "reported",
        "revision": _positive_number(value.get("revision")),
        "viewport_css": viewport,
        "source": str(value.get("source"))[:32] if value.get("source") else None,
        "status": str(value.get("status"))[:24] if value.get("status") else None,
        "measured_at": (str(value.get("measured_at"))[:64]
                        if value.get("measured_at") else None),
        "heartbeat_at": (str(value.get("heartbeat_at"))[:64]
                         if value.get("heartbeat_at") else None),
        "context_id": (str(value.get("context_id"))[:96]
                       if value.get("context_id") else None),
        "desktop_pid": _positive_number(value.get("desktop_pid")),
    }


def build(document=None, trace=None, workspace=None, duration_ms=None,
          status="completed", error_type="", turn_id="", session_id="",
          visual_prompt_version="", visual_prompt_hash="",
          runtime_context=None):
    """Build one metrics record. ``duration_ms`` must be measured wall time."""
    document = document if isinstance(document, dict) else {}
    usage = _usage(document)
    trace = trace if isinstance(trace, dict) else (
        document.get("_klina_trace") or {})
    input_tokens = _positive_number(usage.get("input_tokens"))
    output_tokens = _positive_number(usage.get("output_tokens"))
    thinking_tokens = _positive_number(_thinking(usage))
    cache_read = _positive_number(usage.get("cache_read_input_tokens"))
    cache_creation = _positive_number(
        usage.get("cache_creation_input_tokens"))
    components = [input_tokens, output_tokens, cache_read, cache_creation]
    total_tokens = (sum(components)
                    if all(item is not None for item in components)
                    else None)

    cli_cost = _positive_number(document.get("total_cost_usd"))
    if cli_cost is None:
        cli_cost = _positive_number(trace.get("total_cost_usd"))

    snapshot = None
    if workspace is not None and hasattr(workspace, "snapshot"):
        try:
            snapshot = workspace.snapshot()
        except Exception:  # noqa: BLE001 - metrics must never break a turn
            snapshot = None

    extensions = None
    tool_types = trace.get("tool_result_types")
    if isinstance(tool_types, dict) and tool_types:
        extensions = {
            "tool_result_types": tool_types,
            "image_input_tokens": {
                "value": None,
                "availability": "unavailable",
                "source": "provider_not_reported",
                "note": ("Image token usage is not reported by the CLI; "
                         "never estimate it from image bytes."),
            },
        }
    record = {
        "schema": SCHEMA,
        "ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "turn_id": str(turn_id)[:160],
        "session_id": str(session_id)[:160],
        "status": status,
        "error_type": str(error_type)[:80] if error_type else None,
        "wall_ms": _positive_number(duration_ms),
        "cli_duration_ms": _positive_number(document.get("duration_ms")),
        "cli_duration_api_ms": _positive_number(
            document.get("duration_api_ms")),
        "api_turns": _positive_number(document.get("num_turns")),
        "tokens": {
            "input": _metric(input_tokens),
            "output": _metric(output_tokens),
            "thinking": _metric(thinking_tokens),
            "cache_read": _metric(cache_read),
            "cache_creation": _metric(cache_creation),
            "total": _metric(
                total_tokens,
                "derived" if total_tokens is not None else "unavailable"),
            "total_definition": (
                "input + output + cache_read + cache_creation; thinking is "
                "already included in output"),
        },
        "tools": {
            "calls": _metric(_positive_number(trace.get("tool_calls"))),
            "results": _metric(_positive_number(trace.get("tools"))),
            "input_bytes": _metric(
                _positive_number(trace.get("tool_input_bytes"))),
            "output_bytes": _metric(
                _positive_number(trace.get("tool_output_bytes"))),
            "by_name": trace.get("tool_calls_by_name") or {},
        },
        "files": snapshot,
        # Which visual prompt produced this turn. The hash is over the prompt
        # text, never the prompt itself; no source text is stored here.
        "visual_prompt": {
            "version": str(visual_prompt_version)[:120] or None,
            "sha256": str(visual_prompt_hash)[:64].lower() or None,
            "availability": ("reported"
                             if visual_prompt_version and visual_prompt_hash
                             else "unavailable"),
        },
        # The viewport the brain was given for this turn, recorded verbatim.
        # Missing/stale/unavailable stays unavailable, never a default 1280x720.
        "runtime_context": _runtime_context(runtime_context),
        "cost": {
            "cli_reported_usd": cli_cost,
            "cli_reported_source": (
                "cli_result.total_cost_usd" if cli_cost is not None
                else "unavailable"),
            "provider_billed_usd": None,
            "provider_billed_source": "not_queried",
            "note": ("CLI-reported cost is not a provider invoice; do not "
                     "treat it as billed cost without a provider query."),
        },
    }
    if extensions is not None:
        record["extensions"] = extensions
    return record


def record(entry=None, path=None):
    """Append one JSONL record. Never fails a turn."""
    if not isinstance(entry, dict):
        return False
    path = path or _total_path()
    try:
        parent = os.path.dirname(path)
        if parent:
            os.makedirs(parent, mode=0o700, exist_ok=True)
        descriptor = os.open(path,
                             os.O_WRONLY | os.O_APPEND | os.O_CREAT,
                             0o600)
        try:
            line = json.dumps(entry, ensure_ascii=False,
                              separators=(",", ":")) + "\n"
            os.write(descriptor, line.encode("utf-8"))
        finally:
            os.close(descriptor)
        return True
    except OSError as error:
        sys.stderr.write("[metrics] write failed: {}\n".format(error))
        return False
