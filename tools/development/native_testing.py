"""Discover, select and report the tests registered by CTest."""
from __future__ import annotations

import json
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
MAX_JUNIT_BYTES = 16 * 1024 * 1024


def build_directory(preset: str, *, root: Path | None = None) -> Path:
    root = ROOT if root is None else root
    config = json.loads((root / "CMakePresets.json").read_text(encoding="utf-8"))
    entry = next((entry for entry in config["configurePresets"] if entry["name"] == preset), None)
    if not entry or "binaryDir" not in entry:
        raise ValueError(f"No build directory in configure preset {preset}")
    return Path(entry["binaryDir"].replace("$" + "{sourceDir}", str(root)))


def ctest_command(build: Path, labels: list[str], pattern: str | None = None, *, skip_long: bool = False) -> list[str]:
    command = ["ctest", "--test-dir", str(build)]
    for label in labels:
        command.extend(["-L", "^" + re.escape(label) + "$"])
    if skip_long:
        command.extend(["-LE", "^long$"])
    if pattern:
        command.extend(["-R", pattern])
    return command


def discover(command: list[str], env: dict[str, str] | None = None,
             *, evidence_dir: Path | None = None) -> list[dict]:
    result = subprocess.run([*command, "--show-only=json-v1"], cwd=ROOT, env=env, encoding="utf-8",
                            errors="replace", stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if evidence_dir is not None:
        (evidence_dir / "ctest-discovery.json").write_text(result.stdout, encoding="utf-8")
        (evidence_dir / "ctest-discovery.log").write_text(result.stderr, encoding="utf-8")
    if result.returncode:
        raise RuntimeError(f"CTest discovery exited {result.returncode}: {result.stderr.strip()}")
    tests = json.loads(result.stdout)["tests"]
    if any(not test.get("command") for test in tests):
        raise ValueError("Selected CTest entries are unavailable. Build the configured targets before running tests.")
    if len({test["name"] for test in tests}) != len(tests):
        raise ValueError("CTest discovery returned duplicate test names.")
    return tests


def junit_results(junit: Path, expected: list[str]) -> dict[str, dict]:
    with junit.open("rb") as stream:
        raw = stream.read(MAX_JUNIT_BYTES + 1)
    if len(raw) > MAX_JUNIT_BYTES:
        raise ValueError(f"JUnit report exceeds {MAX_JUNIT_BYTES} bytes: {junit}")
    text = raw.decode("utf-8-sig")
    if "<!DOCTYPE" in text or "<!ENTITY" in text:
        raise ValueError(f"DTD/entity declarations are not allowed in JUnit reports: {junit}")
    root = ET.fromstring(text)
    if root.tag not in {"testsuite", "testsuites"}:
        raise ValueError(f"Invalid JUnit root in {junit}")
    cases = {}
    selected = set(expected)
    for case in root.findall(".//testcase"):
        full_name = case.get("name")
        if full_name not in selected:  # GoogleTest output separates the suite from the case name.
            full_name = f"{case.get('classname')}.{full_name}"
        if full_name not in selected or full_name in cases:
            raise ValueError(f"Unexpected or duplicate JUnit test name {full_name!r}")
        if case.find("failure") is not None or case.find("error") is not None:
            status = "failed"
        elif case.find("skipped") is not None:
            status = "skipped"
        elif case.get("status") in {"run", None} and case.get("result") in {"completed", None}:
            status = "passed"
        else:
            status = "unavailable"
        cases[full_name] = {"status": status, "seconds": float(case.get("time", "0"))}
    if set(cases) != selected:
        raise ValueError(f"JUnit report is missing {len(selected - set(cases))} selected cases.")
    return cases


def write_report(destination: Path, report: dict) -> None:
    temporary = destination.with_suffix(".writing")
    temporary.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    temporary.replace(destination)


def test_result(command: list[str], tests: list[dict], run_dir: Path, *, env: dict[str, str] | None = None,
                batch: bool = False, jobs: int = 1) -> dict:
    requested = [test["name"] for test in tests]
    junit = run_dir / "tests.xml"
    result = {"status": "unavailable", "requested_tests": requested, "cases": {}, "command": command}
    if not requested:
        return {**result, "reason": "No tests matched the requested selection."}
    if batch:
        executables = {test["command"][0] for test in tests}
        if len(executables) != 1 or any("--test-in-process" not in test["command"] for test in tests):
            raise ValueError("Batched execution requires an embedded native CTest selection.")
        filter_arg = "--gtest_filter=" + ":".join(requested)
        if len(filter_arg) > 24_000:
            raise ValueError("This selection exceeds the Windows command length for a single batch.")
        command = [executables.pop(), "--test", filter_arg, f"--gtest_output=xml:{junit}"]
    else:
        command = [*command, "--parallel", str(jobs), "--no-tests=error", "--output-on-failure", "--output-junit", str(junit)]
    result["command"] = command
    try:
        log_path = run_dir / "test.log"
        with log_path.open("w", encoding="utf-8") as log:
            completed = subprocess.run(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT, check=False)
        result["exit_code"] = completed.returncode
        result["status"] = "passed" if completed.returncode == 0 else "failed"
        if completed.returncode:
            print("\n".join(log_path.read_text(encoding="utf-8", errors="replace").splitlines()[-25:]), file=sys.stderr)
        result["cases"] = junit_results(junit, requested)
        result["junit"] = str(junit)
        statuses = {case["status"] for case in result["cases"].values()}
        if result["status"] == "passed":
            if "failed" in statuses:
                result["status"] = "failed"
            elif "unavailable" in statuses:
                result["status"] = "unavailable"
            elif statuses == {"skipped"}:
                result["status"] = "skipped"
    except KeyboardInterrupt:
        result.update(status="interrupted", reason="Stopped before the selected test run completed.")
    except (OSError, ValueError, ET.ParseError) as error:
        if result["status"] == "passed":
            result["status"] = "failed"
        result["reason"] = str(error)
    return result
