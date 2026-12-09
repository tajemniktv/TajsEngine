"""Collect first-party CPU line coverage from isolated LLVM-instrumented builds."""
from __future__ import annotations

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

ROOT = Path(__file__).resolve().parents[2]

# These are explicit partial scopes, not whole-engine or shader coverage.
PORTABLE_TESTS = {"ecs.core": "tajs_ecs_core_test"}
WINDOWS_TESTS = {
    **PORTABLE_TESTS,
    "ecs.world": "tajs_ecs_world_test",
    "core.log_history": "tajs_log_history_test",
    "assets.material_parameters": "tajs_material_parameters_test",
    "scene.ray_acceleration": "tajs_ray_acceleration_test",
    "assets.codecs": "tajs_asset_codecs_test",
}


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


def first_party_source(lines: list[str], portable: bool) -> str | None:
    source = next((line[3:] for line in lines if line.startswith("SF:")), None)
    if source is None:
        return None
    try:
        path = Path(source).resolve().relative_to(ROOT)
    except ValueError:
        return None
    if not path.parts or path.parts[0] not in {"engine", "editor", "tools"}:
        return None
    if {"thirdparty", "generated"}.intersection(path.parts):
        return None
    if portable and path.parts[:2] != ("engine", "ecs"):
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


def read_lcov_lines(raw: Path, portable: bool, files: dict[str, dict[int, int]]) -> None:
    for record in raw.read_text(encoding="utf-8").split("end_of_record"):
        lines = record.strip().splitlines()
        source = first_party_source(lines, portable)
        if source is not None:
            add_line_counts(lines, files.setdefault(source, {}))


def merge_line_coverage(raw_reports: list[Path], destination: Path, portable: bool) -> dict[str, int]:
    """Merge matching-binary LCOV line records; never combine LLVM profiles from distinct binaries.

    Function and branch IDs may differ across instantiations/binaries. Preserve them in the
    raw reports, and publish an explicit union of first-party executable source lines only.
    """
    files: dict[str, dict[int, int]] = {}
    for raw in raw_reports:
        read_lcov_lines(raw, portable, files)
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


MAX_JUNIT_BYTES = 16 * 1024 * 1024


def verify_test_result(junit: Path, expected: str) -> None:
    # CTest creates this local UTF-8 artifact. Bound parsing and reject DTDs/entities
    # even if the build/test process writes a malformed report. No external XML input.
    with junit.open("rb") as stream:
        raw = stream.read(MAX_JUNIT_BYTES + 1)
    if len(raw) > MAX_JUNIT_BYTES:
        raise ValueError(f"JUnit report exceeds {MAX_JUNIT_BYTES} bytes: {junit}")
    text = raw.decode("utf-8-sig")
    if "<!DOCTYPE" in text or "<!ENTITY" in text:
        raise ValueError(f"DTD/entity declarations are not allowed in JUnit reports: {junit}")
    cases = ET.fromstring(text).findall(".//testcase")
    if len(cases) != 1 or cases[0].get("name") != expected:
        raise ValueError(f"Expected exactly one test named {expected} in {junit}")
    if cases[0].get("status") != "run" or any(cases[0].find(tag) is not None for tag in ("failure", "error", "skipped")):
        raise ValueError(f"Test did not execute successfully: {expected}")


def scope_configuration(scope: str) -> tuple[str, Path, dict[str, str]]:
    if scope == "ecs-portable":
        platform = "windows" if os.name == "nt" else "linux"
        preset = f"ecs-coverage-{platform}"
        return preset, ROOT / f"cmake-build-{preset}", PORTABLE_TESTS
    if scope == "windows-cpu" and os.name == "nt":
        return "coverage", ROOT / "cmake-build-clang-coverage", WINDOWS_TESTS
    raise ValueError(f"Unsupported coverage scope/platform: {scope} ({os.name})")


def collect(scope: str, jobs: int, configure_args: list[str]) -> int:
    preset, build, tests = scope_configuration(scope)
    report_dir = build / "coverage"
    report_dir.mkdir(parents=True, exist_ok=True)
    lock = report_dir / "running.lock"
    try:
        with lock.open("x", encoding="utf-8") as f:
            f.write(str(os.getpid()) + "\n")
    except FileExistsError as error:
        raise ValueError(f"Coverage already running or interrupted: {lock}. Remove only after confirming the old process has stopped.") from error
    try:
        return collect_locked(scope, jobs, configure_args, preset, tests, build, report_dir)
    finally:
        lock.unlink(missing_ok=True)


def validate_configure_args(configure_args: list[str]) -> None:
    allowed = {"-DTAJS_GRAPHICS_TOOLCHAIN_DIR", "-DTAJS_GRAPHICS_DOWNLOADS", "-DTAJS_FSR"}
    for arg in configure_args:
        name, separator, value = arg.partition("=")
        if not separator or name.split(":", 1)[0] not in allowed:
            raise ValueError("Only TAJS_GRAPHICS_TOOLCHAIN_DIR, TAJS_GRAPHICS_DOWNLOADS and TAJS_FSR overrides are supported.")
        if not value:
            raise ValueError(f"Empty CMake override: {name}")


def collect_test(report: dict, test: str, target: str, obj: str, build: Path, run_dir: Path,
                 profdata: str, cov: str) -> tuple[Path, int]:
    report["stage"] = f"test:{test}"
    test_dir = run_dir / target
    test_dir.mkdir()
    raw_dir = test_dir / "profiles"
    raw_dir.mkdir()
    env = os.environ.copy()
    env["LLVM_PROFILE_FILE"] = str(raw_dir / "%m-%p.profraw")
    junit = test_dir / "tests.xml"
    run_command(["ctest", "--test-dir", str(build), "--no-tests=error", "--output-on-failure",
                 "--output-junit", str(junit), "-R", "^" + re.escape(test) + "$"],
                test_dir / "test.log", env=env)
    verify_test_result(junit, test)
    report["passed_tests"].append(test)
    report["stage"] = f"merge:{test}"
    profiles = sorted(raw_dir.glob("*.profraw"))
    if not profiles:
        raise ValueError(f"Instrumented test produced no LLVM profiles: {test}")
    merged = test_dir / "coverage.profdata"
    # Explicit file inputs work across LLVM versions and restrict the merge to
    # the enumerated raw profiles (directory inputs also work in LLVM 22).
    run_command([profdata, "merge", "-sparse", *(str(path) for path in profiles), "-o", str(merged)],
                test_dir / "merge.log")
    report["stage"] = f"export:{test}"
    if not Path(obj).is_file():
        raise ValueError(f"Instrumented test executable missing: {obj}")
    raw_lcov = test_dir / "raw.lcov"
    export_log = test_dir / "export.log"
    with raw_lcov.open("w", encoding="utf-8") as output, export_log.open("w", encoding="utf-8") as log:
        subprocess.run([cov, "export", "-format=lcov", f"-instr-profile={merged}", obj],
                       cwd=ROOT, stdout=output, stderr=log, check=True, shell=False)
    diagnostic = export_log.read_text(encoding="utf-8", errors="replace")
    if re.search(r"warning:|error:|mismatch", diagnostic, re.IGNORECASE):
        raise ValueError(f"LLVM coverage export reported a diagnostic; see {export_log}")
    return raw_lcov, len(profiles)


def run_coverage_steps(report: dict, jobs: int, configure_args: list[str], build: Path,
                       run_dir: Path, tests: dict[str, str], final_lcov: Path) -> None:
    report["stage"] = "configure"
    validate_configure_args(configure_args)
    run_command(["cmake", "--preset", report["preset"], *configure_args], run_dir / "configure.log")
    cache = build / "CMakeCache.txt"
    if cache_value(cache, "TAJS_COVERAGE") != "ON":
        raise ValueError("Build is not instrumented.")
    profdata, cov = llvm_tools(cache)
    report["stage"] = "build"
    run_command(["cmake", "--build", str(build), "--parallel", str(jobs), "--target", *tests.values()],
                run_dir / "build.log")
    objects = dict(line.split("\t", 1) for line in
                   (build / "coverage-targets.tsv").read_text(encoding="utf-8").splitlines() if line)
    raw_reports: list[Path] = []
    profile_count = 0
    # A template/function may have different coverage mappings in two executables.
    # Match each test to its own profile, object and export.
    for test, target in tests.items():
        raw, count = collect_test(report, test, target, objects[target], build, run_dir, profdata, cov)
        raw_reports.append(raw)
        profile_count += count
    report["stage"] = "merge_line_coverage"
    report["metrics"] = merge_line_coverage(raw_reports, final_lcov, report["scope"] == "ecs-portable")
    report["lcov"] = str(final_lcov)
    report["profile_count"] = profile_count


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


def write_result(report: dict, run_dir: Path, latest: Path) -> None:
    data = json.dumps(report, indent=2) + "\n"
    (run_dir / "result.json").write_text(data, encoding="utf-8")
    latest.write_text(data, encoding="utf-8")


def collect_locked(scope: str, jobs: int, configure_args: list[str], preset: str, tests: dict[str, str],
                   build: Path, report_dir: Path) -> int:
    final_lcov = report_dir / "coverage.lcov"
    final_lcov.unlink(missing_ok=True)
    latest = report_dir / "latest.json"
    latest.unlink(missing_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix="run-", dir=report_dir))
    report: dict = {"schema_version": 1, "scope": scope, "preset": preset, "targets": list(tests.values()),
                    "requested_tests": list(tests), "passed_tests": [], "status": "failed",
                    "run_directory": str(run_dir), "coverage_kind": "cpu_source_lines",
                    "shader_coverage": "not_measured", "revision": None, "dirty": None,
                    "stage": "source_identity_start"}
    started = time.monotonic()
    before = None
    try:
        before = capture_source_state(ROOT)
        report["source_state_start"] = before
        report["revision"] = before["revision"]
        report["dirty"] = before["dirty"]
        run_coverage_steps(report, jobs, configure_args, build, run_dir, tests, final_lcov)
        report["status"] = "passed"
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError, KeyError, ET.ParseError) as error:
        record_failure(report, report["stage"], error)
    verify_source_state(report, before)
    if report["status"] != "passed":
        final_lcov.unlink(missing_ok=True)
        for key in ("lcov", "metrics", "profile_count"):
            report.pop(key, None)
    report.pop("stage")
    report["duration_seconds"] = round(time.monotonic() - started, 3)
    write_result(report, run_dir, latest)
    if report["status"] == "passed":
        metrics = report["metrics"]
        print(f"Coverage {scope}: {len(report['passed_tests'])}/{len(tests)} tests passed; "
              f"{metrics['lines_hit']}/{metrics['lines_found']} mapped source lines executed.",
              file=sys.stderr)
    else:
        print(f"Coverage {scope}: failed at {report['failed_stage']}: {report.get('error', '')}", file=sys.stderr)
    print(json.dumps(report, indent=2))
    return 0 if report["status"] == "passed" else 1
