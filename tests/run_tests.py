#!/usr/bin/env python3
"""Run CTest and write machine-readable plus human-readable reports.

This is the project-level test entry point used by M1. It does not download
anything and does not execute arbitrary commands from test output.

Usage:
    python3 tests/run_tests.py --build-dir build-test-modules
    python3 tests/run_tests.py --build-dir build-test-app --output-dir /tmp/report
"""

import argparse
import json
import os
import platform
import subprocess
import sys
import xml.etree.ElementTree as ET
from datetime import datetime, timezone
from pathlib import Path


def compiler_from_cache(build_dir):
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return ""
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("CMAKE_CXX_COMPILER:"):
            return line.split("=", 1)[-1]
    return ""


def parse_junit(path):
    root = ET.parse(path).getroot()
    suites = [root] if root.tag == "testsuite" else root.findall("testsuite")
    cases = []
    for suite in suites:
        for case in suite.findall("testcase"):
            status = "passed"
            message = ""
            failure = case.find("failure")
            error = case.find("error")
            skipped = case.find("skipped")
            if failure is not None or error is not None:
                status = "failed"
                node = failure if failure is not None else error
                message = node.get("message") or (node.text or "").strip()
            elif skipped is not None:
                status = "skipped"
                message = skipped.get("message") or ""
            cases.append(
                {
                    "name": case.get("name", ""),
                    "classname": case.get("classname", ""),
                    "time_seconds": float(case.get("time", "0") or 0),
                    "status": status,
                    "message": message[:2000],
                }
            )
    return cases


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--output-dir", default="")
    parser.add_argument("--label", default="")
    parser.add_argument(
        "--publish", action="store_true",
        help="also write a timestamped copy to "
             "$KLINA_RUNTIME_DIR/test-reports for the Console Test Center")
    args = parser.parse_args()

    build_dir = Path(args.build_dir).resolve()
    if not build_dir.is_dir():
        print(f"build directory not found: {build_dir}", file=sys.stderr)
        return 2

    output_dir = (
        Path(args.output_dir).resolve()
        if args.output_dir
        else build_dir / "test-report"
    )
    output_dir.mkdir(parents=True, exist_ok=True)
    junit = output_dir / "junit.xml"

    command = [
        "ctest",
        "--test-dir",
        str(build_dir),
        "--output-on-failure",
        "--output-junit",
        str(junit),
    ]
    if args.label:
        command.extend(["-L", args.label])

    started = datetime.now(timezone.utc)
    result = subprocess.run(command)
    finished = datetime.now(timezone.utc)

    cases = parse_junit(junit) if junit.exists() else []
    passed = sum(1 for case in cases if case["status"] == "passed")
    failed = sum(1 for case in cases if case["status"] == "failed")
    skipped = sum(1 for case in cases if case["status"] == "skipped")
    if not cases:
        # No discovered tests is NOT_AVAILABLE, never a pass.
        status = "not_available"
    elif failed > 0 or result.returncode != 0:
        status = "failed"
    else:
        status = "passed"
    failures = [
        "{}: {}".format(case["name"], case["message"])
        for case in cases if case["status"] == "failed"
    ][:10]
    create = subprocess.run(
        ["cmake", "--version"], capture_output=True, text=True)
    cmake_version = create.stdout.splitlines()[0] if create.returncode == 0 \
        else ""
    suite = {
        "name": args.label or "ctest",
        "status": status,
        "total": len(cases),
        "passed": passed,
        "failed": failed,
        "skipped": skipped,
        "not_available": 1 if status == "not_available" else 0,
    }
    summary = {
        # The Test Center contract; schema_version stays for existing readers.
        "schema": "klina.test-report.v1",
        "created_at": finished.isoformat(),
        "status": "partial" if status == "not_available" else status,
        "environment": {
            "os": platform.platform(),
            "arch": platform.machine(),
            "host": platform.node(),
            "compiler": compiler_from_cache(build_dir),
            "cmake": cmake_version,
            "python": platform.python_version(),
            "build": str(build_dir),
        },
        "commands": [" ".join(command)],
        "suites": [suite],
        "failures": failures,
        "schema_version": 1,
        "started_at": started.isoformat(),
        "finished_at": finished.isoformat(),
        "duration_seconds": round((finished - started).total_seconds(), 3),
        "build_dir": str(build_dir),
        "command": command,
        "exit_code": result.returncode,
        "totals": {
            "tests": len(cases),
            "passed": passed,
            "failed": failed,
            "skipped": skipped,
        },
        "cases": cases,
    }
    serialized = json.dumps(summary, ensure_ascii=False, indent=2) + "\n"
    (output_dir / "summary.json").write_text(serialized, encoding="utf-8")
    if args.publish:
        runtime = os.environ.get("KLINA_RUNTIME_DIR", "")
        if not runtime:
            print("--publish requires KLINA_RUNTIME_DIR", file=sys.stderr)
            return 2
        publish_dir = Path(runtime) / "test-reports"
        publish_dir.mkdir(parents=True, exist_ok=True)
        stamp = finished.strftime("%Y%m%dT%H%M%SZ")
        destination = publish_dir / (stamp + ".json")
        temporary = publish_dir / ("." + stamp + ".tmp")
        temporary.write_text(serialized, encoding="utf-8")
        os.replace(temporary, destination)
        print(f"published: {destination}")

    lines = [
        "# Klina test report",
        "",
        f"- Started: {started.isoformat()}",
        f"- Finished: {finished.isoformat()}",
        f"- Build directory: `{build_dir}`",
        f"- Command: `{' '.join(command)}`",
        f"- Result: {'PASS' if result.returncode == 0 else 'FAIL'}",
        "",
        "| Total | Passed | Failed | Skipped |",
        "| --- | --- | --- | --- |",
        f"| {len(cases)} | {passed} | {failed} | {skipped} |",
        "",
    ]
    failures = [case for case in cases if case["status"] == "failed"]
    if failures:
        lines.append("## Failures")
        lines.append("")
        for case in failures:
            lines.append(f"- `{case['name']}`: {case['message']}")
        lines.append("")
    lines.append(f"Machine-readable report: `{output_dir / 'summary.json'}`")
    (output_dir / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")

    print(f"report: {output_dir / 'summary.json'}")
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
