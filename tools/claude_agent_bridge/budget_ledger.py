#!/usr/bin/env python3
"""Durable paid-call budget ledger for the Claude bridge.

A per-turn ``budget_guard`` snapshot alone never enforces a total: each
request starts a paid CLI process and the cap is only visible afterwards.
This module makes the total an input to the decision:

  * an authorization total may be configured explicitly
    (``KLINA_BUDGET_TOTAL_USD``); an unset total means unlimited: calls are
    allowed and still recorded, but no cap is enforced;
  * every paid request must take a reservation (hold) against the same
    on-disk ledger, under an exclusive file lock, so concurrent requests and
    separate bridge processes share one remaining amount;
  * a finished request replaces its hold with the CLI-reported cost; a
    request whose cost is unknown becomes an unsettled reservation that keeps
    counting against the budget, so "unknown" can never be spent as "free";
  * a request that exceeds its reservation still records the real cost, and
    the next preflight refuses to start once the total is exhausted.

The ledger is a plain JSON file. Reconciliation is explicit: an operator who
learns the real cost of an unsettled turn calls ``reconcile`` (or edits the
ledger while the bridge is stopped) and records what was actually charged.

Schema: klina.budget_ledger.v1
"""

import argparse
import datetime
import fcntl
import json
import os
import sys
import uuid

SCHEMA = "klina.budget_ledger.v1"
DEFAULT_TURN_RESERVE_USD = 0.50


class BudgetBlocked(Exception):
    """A paid call was refused before any CLI process was started."""

    def __init__(self, reason, detail, view):
        super().__init__(detail)
        self.reason = reason
        self.detail = detail
        self.view = view


def _now_iso():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def _empty(total_usd, baseline_usd):
    return {
        "schema": SCHEMA,
        "total_usd": total_usd,
        "baseline_usd": float(baseline_usd or 0.0),
        "charges": [],
        "holds": [],
        "unsettled": [],
        "history": [{"at": _now_iso(), "total_usd": total_usd}],
    }


def _number(value):
    if value is None:
        return None
    try:
        number = float(value)
    except (TypeError, ValueError):
        return None
    if number != number or number < 0.0:  # NaN or negative
        return None
    return number


def _view(state, remaining=None):
    charges = sum(_number(item.get("usd")) or 0.0
                  for item in state.get("charges", []))
    unsettled = sum(_number(item.get("reserved_usd")) or 0.0
                    for item in state.get("unsettled", []))
    holds = sum(_number(item.get("reserve_usd")) or 0.0
                for item in state.get("holds", []))
    baseline = _number(state.get("baseline_usd")) or 0.0
    total = _number(state.get("total_usd"))
    spent = baseline + charges
    committed = spent + unsettled + holds
    if remaining is None:
        remaining = None if total is None else total - committed
    return {
        "schema": SCHEMA,
        "total_usd": total,
        "baseline_usd": baseline,
        "charged_usd": charges,
        "unsettled_usd": unsettled,
        "held_usd": holds,
        "spent_usd": spent,
        "committed_usd": committed,
        "remaining_usd": remaining,
        "hold_count": len(state.get("holds", [])),
        "unsettled_count": len(state.get("unsettled", [])),
        "budget_complete": not state.get("unsettled"),
        "within_cap": (None if total is None
                       else spent + unsettled <= total + 1e-9),
    }


class BudgetLedger:
    def __init__(self, path, total_usd, baseline_usd=0.0):
        self.path = os.path.abspath(path)
        self.total_usd = _number(total_usd)
        self.baseline_usd = _number(baseline_usd) or 0.0
        self._lock_path = self.path + ".lock"

    # -- storage -----------------------------------------------------------
    def _locked_state(self):
        directory = os.path.dirname(self.path)
        if directory:
            os.makedirs(directory, exist_ok=True)
        descriptor = os.open(self._lock_path,
                             os.O_RDWR | os.O_CREAT, 0o600)
        fcntl.flock(descriptor, fcntl.LOCK_EX)
        try:
            state = None
            try:
                with open(self.path, "r", encoding="utf-8") as handle:
                    state = json.load(handle)
            except FileNotFoundError:
                state = _empty(self.total_usd, self.baseline_usd)
            except (OSError, ValueError):
                # A corrupt ledger must fail closed, not reset to zero spend.
                raise BudgetBlocked(
                    "budget_ledger_unreadable",
                    "预算台账无法读取，已拒绝付费调用：{}".format(self.path),
                    {"path": self.path})
            if not isinstance(state, dict) or state.get("schema") != SCHEMA:
                raise BudgetBlocked(
                    "budget_ledger_unreadable",
                    "预算台账格式不正确，已拒绝付费调用：{}".format(self.path),
                    {"path": self.path})
            for key in ("charges", "holds", "unsettled", "history"):
                if not isinstance(state.get(key), list):
                    state[key] = []
            return descriptor, state
        except Exception:
            fcntl.flock(descriptor, fcntl.LOCK_UN)
            os.close(descriptor)
            raise

    def _unlock(self, descriptor):
        fcntl.flock(descriptor, fcntl.LOCK_UN)
        os.close(descriptor)

    def _write(self, state):
        directory = os.path.dirname(self.path)
        if directory:
            os.makedirs(directory, exist_ok=True)
        temporary = self.path + ".tmp.{}".format(os.getpid())
        descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC,
                             0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            json.dump(state, handle, ensure_ascii=False, indent=2,
                      sort_keys=True)
            handle.write("\n")
        os.replace(temporary, self.path)

    # -- public API --------------------------------------------------------
    def status(self):
        descriptor, state = self._locked_state()
        try:
            return _view(state)
        finally:
            self._unlock(descriptor)

    def preflight(self, *, reserve_usd, turn_id="", token=None):
        """Take a reservation or raise BudgetBlocked before any spend.

        An unset total means unlimited: the hold is recorded for accounting,
        but no cap, exhaustion, or unsettled-cost check is applied.
        """
        reserve = _number(reserve_usd)
        if reserve is None or reserve <= 0.0:
            raise BudgetBlocked(
                "budget_reserve_invalid",
                "单次调用预留金额无效，已拒绝付费调用",
                _view(_empty(self.total_usd, 0.0)))
        unlimited = self.total_usd is None
        descriptor, state = self._locked_state()
        try:
            if state.get("total_usd") != self.total_usd:
                state["history"].append(
                    {"at": _now_iso(), "total_usd": self.total_usd})
                state["total_usd"] = self.total_usd
            view = _view(state)
            if not unlimited:
                if view["unsettled_count"]:
                    raise BudgetBlocked(
                        "budget_unsettled",
                        "存在费用未知的未结算回合（{} 笔，预留 ${:.6f}）；"
                        "未知费用不得当作 0，需先对账".format(
                            view["unsettled_count"], view["unsettled_usd"]),
                        view)
                remaining = view["remaining_usd"]
                if remaining is None or remaining <= 0.0:
                    raise BudgetBlocked(
                        "budget_exhausted",
                        "已授权预算已用尽（已承诺 ${:.6f} / 总预算 ${:.6f}）".format(
                            view["committed_usd"], view["total_usd"]),
                        view)
                if reserve > remaining + 1e-9:
                    raise BudgetBlocked(
                        "budget_reserve_exceeds_remaining",
                        "剩余预算 ${:.6f} 小于单次预留 ${:.6f}，已拒绝付费调用".format(
                            remaining, reserve),
                        view)
            token = token or uuid.uuid4().hex
            state["holds"].append({
                "token": token,
                "reserve_usd": reserve,
                "turn_id": str(turn_id or ""),
                "at": _now_iso(),
            })
            self._write(state)
            after = _view(state)
            return {"allowed": True, "token": token, "reserve_usd": reserve,
                    "view": after}
        finally:
            self._unlock(descriptor)

    def settle(self, token, *, cost_usd=None, status="unknown",
               turn_id="", reason=""):
        """Replace a hold with the reported cost or an unsettled reservation."""
        descriptor, state = self._locked_state()
        try:
            hold = None
            for index, item in enumerate(state["holds"]):
                if item.get("token") == token:
                    hold = state["holds"].pop(index)
                    break
            if hold is None:
                return {"settled": False, "reason": "hold_missing",
                        "view": _view(state)}
            cost = _number(cost_usd)
            reported = status == "reported" and cost is not None
            if reported:
                state["charges"].append({
                    "id": uuid.uuid4().hex,
                    "usd": cost,
                    "status": status,
                    "turn_id": str(turn_id or hold.get("turn_id") or ""),
                    "at": _now_iso(),
                })
            else:
                state["unsettled"].append({
                    "id": uuid.uuid4().hex,
                    "token": token,
                    "reserved_usd": _number(hold.get("reserve_usd")) or 0.0,
                    "status": status,
                    "reason": str(reason or "")[:500],
                    "turn_id": str(turn_id or hold.get("turn_id") or ""),
                    "at": _now_iso(),
                })
            self._write(state)
            return {"settled": True, "charged_usd": cost if reported else None,
                    "unsettled": not reported, "view": _view(state)}
        finally:
            self._unlock(descriptor)

    def reconcile(self, unsettled_id, *, cost_usd, note=""):
        """Record the real cost of a previously unsettled turn."""
        cost = _number(cost_usd)
        if cost is None:
            raise ValueError("cost_usd must be a non-negative number")
        descriptor, state = self._locked_state()
        try:
            record = None
            for index, item in enumerate(state["unsettled"]):
                if item.get("id") == unsettled_id:
                    record = state["unsettled"].pop(index)
                    break
            if record is None:
                return {"reconciled": False, "reason": "unsettled_missing",
                        "view": _view(state)}
            state["charges"].append({
                "id": uuid.uuid4().hex,
                "usd": cost,
                "status": "reconciled",
                "turn_id": record.get("turn_id", ""),
                "note": str(note or "")[:500],
                "at": _now_iso(),
            })
            self._write(state)
            return {"reconciled": True, "charged_usd": cost,
                    "view": _view(state)}
        finally:
            self._unlock(descriptor)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--path", required=True, help="ledger JSON path")
    parser.add_argument("--total-usd", type=float, default=None)
    parser.add_argument("--baseline-usd", type=float, default=0.0)
    sub = parser.add_subparsers(dest="command")
    sub.add_parser("status")
    reconcile = sub.add_parser("reconcile")
    reconcile.add_argument("unsettled_id")
    reconcile.add_argument("--usd", type=float, required=True)
    reconcile.add_argument("--note", default="")
    args = parser.parse_args(argv)
    ledger = BudgetLedger(args.path, args.total_usd, args.baseline_usd)
    if args.command == "reconcile":
        result = ledger.reconcile(args.unsettled_id, cost_usd=args.usd,
                                  note=args.note)
    else:
        result = ledger.status()
    json.dump(result, sys.stdout, ensure_ascii=False, indent=2,
              sort_keys=True)
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
