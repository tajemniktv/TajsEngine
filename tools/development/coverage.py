"""Collect first-party CPU line coverage from isolated LLVM-instrumented builds."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from .source_state import capture_source_state
from .artifact_store import artifact_root, checked_directory, retain_binary, raw_retention_plan, apply_raw_plan
from .build_lifecycle import run_managed

ROOT = Path(__file__).resolve().parents[2]

from .native_testing import build_directory, ctest_command, discover, test_result, write_report

SCOPE = "windows-native-cpu"
TARGET = "TajsEngine"
FIXTURE_TARGET = "tajs_render_fixture"
BUILD_TARGETS = (TARGET, FIXTURE_TARGET)


def cache_value(cache: Path, key: str) -> str:
    for line in cache.read_text(encoding="utf-8").splitlines():
        if line.startswith(key + ":"):
            return line.split("=", 1)[1]
    raise ValueError(f"{key} missing from {cache}")


def run_command(command: list[str], log: Path, *, env: dict[str, str] | None = None) -> None:
    print("+ " + json.dumps(command, ensure_ascii=False), file=sys.stderr)
    print(f"  log: {log}", file=sys.stderr)
    with log.open("w", encoding="utf-8") as output:
        result = subprocess.run(command, cwd=ROOT, env=env, stdout=output, stderr=subprocess.STDOUT, check=False, shell=False)
    if result.returncode:
        tail = log.read_text(encoding="utf-8", errors="replace").splitlines()[-25:]
        print("\n".join(tail), file=sys.stderr)
        raise RuntimeError(f"{command[0]} exited {result.returncode}; see {log}")


def llvm_tools(cache: Path) -> tuple[str, str]:
    compiler_name = cache_value(cache, "CMAKE_CXX_COMPILER")
    compiler_path = shutil.which(compiler_name)
    if compiler_path is None:
        raise ValueError(f"Configured compiler not found: {compiler_name}")
    compiler = Path(compiler_path).absolute()
    suffix = ".exe" if os.name == "nt" else ""
    tools = tuple(str(compiler.with_name(name + suffix)) for name in ("llvm-profdata", "llvm-cov"))
    for tool in tools:
        if not Path(tool).is_file():
            raise ValueError(f"Matching LLVM tool not found beside {compiler}: {tool}")

    def major(executable: str) -> str:
        text = subprocess.check_output([executable, "--version"], text=True, errors="replace")
        match = re.search(r"\bversion\s+(\d+)", text)
        if not match:
            raise ValueError(f"Unable to identify LLVM version: {executable}")
        return match.group(1)

    if any(major(tool) != major(str(compiler)) for tool in tools):
        raise ValueError("LLVM coverage tools must match the compiler major version.")
    return tools


def first_party_source(lines: list[str]) -> str | None:
    source = next((line[3:] for line in lines if line.startswith("SF:")), None)
    if source is None:
        return None
    try:
        path = Path(source).resolve().relative_to(ROOT)
    except ValueError:
        return None
    if not path.parts or path.parts[0] not in {"application", "engine", "editor", "tools"}:
        return None
    if {"thirdparty", "generated"}.intersection(path.parts):
        return None
    if path.as_posix() == "application/native_tests.cpp":
        return None
    if not (ROOT / path).is_file():
        raise ValueError(f"Coverage refers to missing source: {path}")
    return path.as_posix()


def add_line_counts(lines: list[str], data: dict[int, int]) -> None:
    for line in lines:
        if not line.startswith("DA:"):
            continue
        number, hits, *_ = line[3:].split(",")
        number, hits = int(number), int(hits)
        if number < 1 or hits < 0:
            raise ValueError(f"Invalid LCOV data: {line}")
        data[number] = data.get(number, 0) + hits


def read_lcov_lines(raw: Path, files: dict[str, dict[int, int]]) -> None:
    for record in raw.read_text(encoding="utf-8").split("end_of_record"):
        lines = record.strip().splitlines()
        source = first_party_source(lines)
        if source is not None:
            add_line_counts(lines, files.setdefault(source, {}))


def filter_line_coverage(raw: Path, destination: Path) -> dict[str, int]:
    """Keep first-party production line mappings, including engine headers used from tests."""
    files: dict[str, dict[int, int]] = {}
    read_lcov_lines(raw, files)
    records = []
    lines_found = lines_hit = 0
    for source, data in sorted(files.items()):
        if not data:
            continue
        found = len(data)
        hit = sum(count > 0 for count in data.values())
        lines_found += found
        lines_hit += hit
        records.append("\n".join(["TN:", "SF:" + source,
                                   *(f"DA:{number},{count}" for number, count in sorted(data.items())),
                                   f"LF:{found}", f"LH:{hit}", "end_of_record"]) + "\n")
    if not records or not lines_found or not lines_hit:
        raise ValueError("No executed first-party lines in coverage report.")
    destination.write_text("".join(records), encoding="utf-8", newline="\n")
    return {"files": len(records), "lines_found": lines_found, "lines_hit": lines_hit}


def collect(scope: str, jobs: int, configure_args: list[str], *, keep_build: bool = False,
            keep_raw_profiles: bool = False) -> int:
    if scope != SCOPE or os.name != "nt":
        raise ValueError(f"Unsupported coverage scope/platform: {scope} ({os.name})")
    build = build_directory("coverage", root=ROOT)
    report_dir = artifact_root(ROOT) / "coverage"
    def operation() -> int:
        report_dir.mkdir(exist_ok=True)
        checked_directory(report_dir)
        return collect_locked(scope, jobs, configure_args, "coverage", build, report_dir,
                              keep_raw_profiles=keep_raw_profiles)

    return run_managed(ROOT, "coverage", operation, temporary=True, keep=keep_build)


def validate_configure_args(configure_args: list[str]) -> None:
    allowed = {"-DTAJS_GRAPHICS_TOOLCHAIN_DIR", "-DTAJS_GRAPHICS_DOWNLOADS", "-DTAJS_FSR"}
    for arg in configure_args:
        name, separator, value = arg.partition("=")
        if not separator or name.split(":", 1)[0] not in allowed:
            raise ValueError("Only TAJS_GRAPHICS_TOOLCHAIN_DIR, TAJS_GRAPHICS_DOWNLOADS and TAJS_FSR overrides are supported.")
        if not value:
            raise ValueError(f"Empty CMake override: {name}")


def binary_digest(binary: Path) -> str:
    with binary.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def validate_discovered_tests(tests: list[dict], binary: Path) -> None:
    if not tests:
        raise ValueError("CTest selected zero tests with both the native and cpu labels.")
    for test in tests:
        executable = Path(test["command"][0]).resolve()
        if executable != binary:
            raise ValueError(f"CTest CPU test {test['name']!r} launches {executable}; "
                             f"expected instrumented executable {binary}.")


def run_coverage_steps(report: dict, jobs: int, configure_args: list[str], build: Path,
                       run_dir: Path, final_lcov: Path) -> None:
    report["stage"] = "configure"
    validate_configure_args(configure_args)
    run_command(["cmake", "--preset", report["preset"], *configure_args], run_dir / "configure.log")
    cache = build / "CMakeCache.txt"
    if cache_value(cache, "TAJS_COVERAGE") != "ON" or cache_value(cache, "BUILD_TESTING") != "ON":
        raise ValueError("Coverage requires a test-enabled instrumented build.")
    profdata, cov = llvm_tools(cache)
    report["stage"] = "build"
    env = os.environ.copy()
    env.pop("TAJS_COVERAGE_PROFILE_DIR", None)
    env["LLVM_PROFILE_FILE"] = str(run_dir / "fixture-%p.profraw")
    run_command(["cmake", "--build", str(build), "--parallel", str(jobs), "--target", *BUILD_TARGETS],
                run_dir / "build.log", env=env)
    manifest = build / "coverage-targets.tsv"
    shutil.copyfile(manifest, run_dir / manifest.name)
    objects = dict(line.split("\t", 1) for line in manifest.read_text(encoding="utf-8").splitlines() if line)
    binary = Path(objects[TARGET]).resolve(strict=True)
    digest = binary_digest(binary)
    report["binary"] = {"path": str(binary), "sha256": digest}

    report["stage"] = "discover"
    env["LLVM_PROFILE_FILE"] = str(run_dir / "discovery-%p.profraw")
    command = ctest_command(build, ["native", "cpu"])
    tests = discover(command, env, evidence_dir=run_dir)
    validate_discovered_tests(tests, binary)
    print(f"CTest selected {len(tests)} native CPU tests from {binary}.", file=sys.stderr)

    report["stage"] = "test"
    raw_dir = run_dir / "profiles"
    raw_dir.mkdir()
    env["TAJS_COVERAGE_PROFILE_DIR"] = str(raw_dir)
    result = test_result(command, tests, run_dir, env=env, jobs=jobs)
    report["test_run"] = result
    report["requested_tests"] = result["requested_tests"]
    report["passed_tests"] = [name for name, case in result["cases"].items() if case["status"] == "passed"]
    if result["status"] == "interrupted":
        raise KeyboardInterrupt
    if len(report["passed_tests"]) != len(tests) or result["status"] != "passed":
        raise ValueError(f"Some requested CPU tests did not pass. See {run_dir / 'test.log'}.")

    report["stage"] = "merge"
    profiles = sorted(raw_dir.glob("*.profraw"))
    expected_ids = {hashlib.sha256(test["name"].encode("utf-8")).hexdigest() for test in tests}
    profile_ids = {profile.name.split("-", 1)[0] for profile in profiles}
    if len(profiles) != len(tests) or profile_ids != expected_ids:
        raise ValueError(f"Expected one fresh profile for each of {len(tests)} selected tests, found {len(profiles)} profiles "
                         f"and {len(expected_ids - profile_ids)} missing test identities.")
    merged = run_dir / "coverage.profdata"
    # Use an input list to stay below the Windows command-line length limit.
    merge_log = run_dir / "merge.log"
    inputs = run_dir / "profile-inputs.txt"
    inputs.write_text("".join(str(path) + "\n" for path in profiles), encoding="utf-8")
    run_command([profdata, "merge", "-sparse", f"--input-files={inputs}", "-o", str(merged)], merge_log)
    if re.search(r"warning:|error:|mismatch", merge_log.read_text(encoding="utf-8", errors="replace"), re.IGNORECASE):
        raise ValueError(f"LLVM profile merge reported a diagnostic; see {merge_log}")

    report["stage"] = "export"
    raw_lcov = run_dir / "raw.lcov"
    export_log = run_dir / "export.log"
    with raw_lcov.open("w", encoding="utf-8") as output, export_log.open("w", encoding="utf-8") as log:
        subprocess.run([cov, "export", "-format=lcov", f"-instr-profile={merged}", str(binary)],
                       cwd=ROOT, stdout=output, stderr=log, check=True, shell=False)
    diagnostic = export_log.read_text(encoding="utf-8", errors="replace")
    if re.search(r"warning:|error:|mismatch", diagnostic, re.IGNORECASE):
        raise ValueError(f"LLVM coverage export reported a diagnostic; see {export_log}")
    if binary_digest(binary) != digest:
        raise ValueError("The instrumented executable changed during test execution or export.")
    report["metrics"] = filter_line_coverage(raw_lcov, final_lcov)
    report["lcov"] = str(final_lcov)
    report["profile_count"] = len(profiles)


def record_failure(report: dict, stage: str, error: Exception) -> None:
    report["status"] = "failed"
    if "failed_stage" not in report:
        report["failed_stage"] = stage
        report["error"] = str(error)
        return
    report.setdefault("additional_errors", []).append({"stage": stage, "error": str(error)})


def verify_source_state(report: dict, before: dict | None) -> None:
    report["source_state_verified"] = False
    if before is None:
        return
    try:
        after = capture_source_state(ROOT)
        report["source_state_end"] = after
        if before != after:
            raise ValueError("HEAD or visible working-tree content changed during coverage collection.")
        report["source_state_verified"] = True
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        record_failure(report, "source_identity_end", error)


def preserve_success(report: dict, run_dir: Path, report_dir: Path, final_lcov: Path) -> None:
    binary = report["binary"]
    archived = retain_binary(Path(binary["path"]), binary["sha256"], report_dir)
    binary["retained_path"] = str(archived)
    run_lcov = run_dir / "coverage.lcov"
    shutil.copyfile(final_lcov, run_lcov)
    report["run_lcov"] = str(run_lcov)


def persist_and_prune(report: dict, run_dir: Path, latest: Path, report_dir: Path) -> None:
    # Persist complete evidence first. A failed write must never remove raw profiles.
    write_report(run_dir / "result.json", report)
    write_report(latest, report)
    try:
        plan = raw_retention_plan([report_dir])
        removed = apply_raw_plan(plan)
        report["raw_retention"] = {"status": "passed", "removed_bytes": removed}
    except (OSError, ValueError) as error:
        # Cleanup failure must not turn a verified test result into a test failure.
        report["raw_retention"] = {"status": "incomplete", "error": str(error)}
        print(f"Coverage raw-profile cleanup incomplete: {error}", file=sys.stderr)
    write_report(run_dir / "result.json", report)
    write_report(latest, report)


def collect_locked(scope: str, jobs: int, configure_args: list[str], preset: str, build: Path, report_dir: Path,
                   *, keep_raw_profiles: bool = False) -> int:
    final_lcov = report_dir / "coverage.lcov"
    final_lcov.unlink(missing_ok=True)
    latest = report_dir / "latest.json"
    latest.unlink(missing_ok=True)
    published_junit = report_dir / "tests.xml"
    published_junit.unlink(missing_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix="run-", dir=report_dir))
    report: dict = {"schema_version": 2, "scope": scope, "preset": preset, "targets": list(BUILD_TARGETS),
                    "requested_tests": [], "passed_tests": [], "status": "unavailable",
                    "run_directory": str(run_dir), "coverage_kind": "cpu_source_lines",
                    "shader_coverage": "not_requested", "revision": None, "dirty": None,
                    "keep_raw_profiles": keep_raw_profiles, "stage": "source_identity_start"}
    started = time.monotonic()
    before = None
    try:
        before = capture_source_state(ROOT)
        report["source_state_start"] = before
        report["revision"] = before["revision"]
        report["dirty"] = before["dirty"]
        run_coverage_steps(report, jobs, configure_args, build, run_dir, final_lcov)
        report["status"] = "passed"
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError, KeyError, ET.ParseError) as error:
        record_failure(report, report["stage"], error)
    except KeyboardInterrupt:
        report.update(status="interrupted", failed_stage=report["stage"], error="Coverage collection interrupted.")
    verify_source_state(report, before)
    try:
        if report.get("test_run", {}).get("junit") and report["source_state_verified"]:
            shutil.copyfile(report["test_run"]["junit"], published_junit)
        if report["status"] == "passed":
            preserve_success(report, run_dir, report_dir, final_lcov)
    except (OSError, ValueError, KeyError) as error:
        record_failure(report, "preserve_evidence", error)
        # Keep raw data if we could not preserve the matching binary and reports.
        report["keep_raw_profiles"] = True
    if report["status"] != "passed":
        final_lcov.unlink(missing_ok=True)
        for key in ("lcov", "metrics", "profile_count", "run_lcov"):
            report.pop(key, None)
    report.pop("stage")
    report["duration_seconds"] = round(time.monotonic() - started, 3)
    persist_and_prune(report, run_dir, latest, report_dir)
    if report["status"] == "passed":
        metrics = report["metrics"]
        print(f"Coverage {scope}: {len(report['passed_tests'])}/{len(report['requested_tests'])} tests passed; "
              f"{metrics['lines_hit']}/{metrics['lines_found']} mapped source lines executed.",
              file=sys.stderr)
    else:
        print(f"Coverage {scope}: {report['status']} at {report['failed_stage']}: {report.get('error', '')}", file=sys.stderr)
    print(json.dumps(report, indent=2))
    return 0 if report["status"] == "passed" else 1
