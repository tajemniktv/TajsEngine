#!/usr/bin/env python3
"""Build, test and qualify TajsEngine."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
from collections import Counter

from development.coverage import SCOPE, collect
from development.artifact_store import artifact_root
from development.build_lifecycle import PRESETS, clean, run_managed
from development.native_testing import ROOT, build_directory, ctest_command, discover, test_result, write_report

DEFAULT_JOBS = min(8, os.cpu_count() or 1)


def doctor(as_json: bool) -> int:
    required = ("git", "cmake", "ctest", "ninja", "clang-cl")
    optional = ("cl", "clang-format", "clang-tidy", "llvm-profdata", "llvm-cov", "semgrep")
    tools = {name: shutil.which(name) for name in (*required, *optional)}
    sdk_ready = all(os.environ.get(key) for key in ("INCLUDE", "LIB", "VCToolsInstallDir"))
    ready = os.name == "nt" and sdk_ready and all(tools[name] for name in required)
    health = {"status": "passed" if ready else "unavailable", "platform": sys.platform, "tools": tools,
              "x64_developer_shell": "available" if sdk_ready else "unavailable"}
    if as_json:
        print(json.dumps(health, indent=2))
    else:
        for name, location in tools.items():
            print(f"{name}: {location or 'unavailable'}")
        print(f"x64 Visual Studio developer shell: {health['x64_developer_shell']}")
        print(f"Windows clang-cl development tools: {health['status']}")
    return 0 if ready else 1


def build(args: argparse.Namespace, output=None) -> int:
    config = ["cmake", "--preset", args.preset, *args.cmake_arg]
    if args.command == "validate" and args.profile in {"desktop", "full"}:
        config.append("-DTAJS_INTERACTIVE_EDITOR_TESTS=ON")
    result = subprocess.call(config, cwd=ROOT, stdout=output, stderr=subprocess.STDOUT if output else None)
    if result:
        return result
    command = ["cmake", "--build", "--preset", args.preset, "--parallel", str(args.jobs)]
    if getattr(args, "target", None):
        command.extend(["--target", *args.target])
    return subprocess.call(command, cwd=ROOT, stdout=output, stderr=subprocess.STDOUT if output else None)


def selections(args: argparse.Namespace) -> list[str]:
    suite = None if args.suite == "all" else args.suite
    return [*args.label, *filter(None, (args.environment, args.subsystem, args.type, suite))]


def tests(args: argparse.Namespace) -> int:
    labels = selections(args)
    if args.command == "sanitizers":
        args.preset = "asan"
        labels.extend(["native", "cpu"])
    if args.command == "validate" and args.profile != "full":
        labels.append(args.profile)
    if args.batch and "native" not in labels:
        labels.append("native")
    command = ctest_command(build_directory(args.preset), labels, args.filter, skip_long=args.skip_long)
    if args.list:
        inventory = discover(command)
        if args.json:
            print(json.dumps(inventory, indent=2))
        else:
            for case in inventory:
                labels_value = next((p["value"] for p in case["properties"] if p["name"] == "LABELS"), [])
                print(f"{case['name']}  {' '.join(labels_value)}")
            print(f"{len(inventory)} registered tests")
        return 0 if inventory else 1

    report_root = artifact_root(ROOT) / "validation"
    report_root.mkdir(parents=True, exist_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix=f"{args.command}-{args.preset}-", dir=report_root))
    started = time.monotonic()
    report = {"schema_version": 1, "preset": args.preset, "selection": labels,
              "profile": getattr(args, "profile", None), "suite": args.suite, "skip_long": args.skip_long,
              "run_directory": str(run_dir),
              "build": {"status": "not_requested"}, "tests": {"status": "not_requested"},
              "coverage": {"status": "not_requested"}, "benchmarks": {"status": "not_requested"}}
    try:
        if args.command in {"validate", "sanitizers"}:
            log_path = run_dir / "build.log"
            with log_path.open("w", encoding="utf-8") as log:
                code = build(args, log)
            report["build"] = {"status": "failed" if code else "passed", "exit_code": code, "log": str(log_path)}
        if report["build"]["status"] != "failed":
            report["tests"] = test_result(command, discover(command), run_dir, batch=args.batch, jobs=args.jobs)
    except KeyboardInterrupt:
        phase = "tests" if report["build"]["status"] == "passed" or args.command == "test" else "build"
        report[phase] = {"status": "interrupted"}
    except (OSError, ValueError, RuntimeError) as error:
        phase = "build" if args.command != "test" and report["build"]["status"] == "not_requested" else "tests"
        report[phase] = {"status": "unavailable", "reason": str(error)}
    report["status"] = report["tests"]["status"] if report["build"]["status"] in {"passed", "not_requested"} else report["build"]["status"]
    report["duration_seconds"] = round(time.monotonic() - started, 3)
    write_report(run_dir / "result.json", report)
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        counts = Counter(case["status"] for case in report["tests"].get("cases", {}).values())
        print(f"{args.command} {report['status']} {dict(counts)}")
        print(run_dir / "result.json")
    return {"passed": 0, "skipped": 0, "interrupted": 130}.get(report["status"], 1)


def add_build_options(parser: argparse.ArgumentParser, default: str = "development") -> None:
    parser.add_argument("--preset", choices=PRESETS, default=default)
    parser.add_argument("--jobs", type=int, default=DEFAULT_JOBS)
    parser.add_argument("--cmake-arg", action="append", default=[], help="CMake cache argument, for example --cmake-arg=-DNAME=VALUE")


def add_test_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--list", action="store_true", help="List CTest cases and their labels without launching any case")
    parser.add_argument("--suite", choices=("regression", "qualification", "benchmark", "all"), default="all",
                        help="Select by test purpose (default: all)")
    parser.add_argument("--skip-long", action="store_true", help="Exclude cases with the long label")
    parser.add_argument("--filter", help="CTest test name regular expression")
    parser.add_argument("--subsystem", help="Subsystem label, for example ecs, renderer, or editor")
    parser.add_argument("--type", choices=("native", "python", "workflow"), help="Select by test type")
    parser.add_argument("--environment", choices=("cpu", "hardware", "desktop", "offscreen"))
    parser.add_argument("--label", action="append", default=[], help="Require a CTest label. May be repeated.")
    parser.add_argument("--batch", action="store_true", help="Run the selected native tests in one engine invocation")
    parser.add_argument("--json", action="store_true")


def build_qualification(args: argparse.Namespace) -> int:
    report_root = artifact_root(ROOT) / "validation"
    report_root.mkdir(parents=True, exist_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix=f"build-{args.preset}-", dir=report_root))
    log_path = run_dir / "build.log"
    started = time.monotonic()
    report = {"schema_version": 1, "preset": args.preset, "log": str(log_path)}
    try:
        with log_path.open("w", encoding="utf-8") as log:
            code = build(args, log)
        report.update(status="passed" if code == 0 else "failed", exit_code=code)
    except KeyboardInterrupt:
        code = 130
        report.update(status="interrupted", exit_code=code)
    except (OSError, ValueError, RuntimeError) as error:
        code = 1
        report.update(status="unavailable", reason=str(error), exit_code=code)
    report["duration_seconds"] = round(time.monotonic() - started, 3)
    write_report(run_dir / "result.json", report)
    print(f"Build qualification {report['status']}: {run_dir / 'result.json'}")
    return code


def print_cleanup(report: dict, as_json: bool) -> int:
    if as_json:
        print(json.dumps(report, indent=2))
    else:
        for item in report.get("builds", report.get("runs", [])):
            print(f"{item['path']}: {item['files']} files, {item['bytes'] / 1048576:.1f} MiB")
        verb = "Removed" if report["applied"] else "Would remove"
        size = report["removed_bytes"] if report["applied"] else report["candidate_bytes"]
        print(f"{verb} {size / 1048576:.1f} MiB of generated data.")
        if not report["applied"]:
            print("Preview only; pass --apply to execute cleanup while the selected builds are idle.")
    return 0


def add_lifetime_options(parser: argparse.ArgumentParser) -> None:
    options = parser.add_mutually_exclusive_group()
    options.add_argument("--keep-build", action="store_true", help="Retain the selected build tree for reuse.")
    options.add_argument("--temporary", action="store_true",
                         help="Discard a CLI-owned non-Development build after success.")


def add_clean_options(parser: argparse.ArgumentParser) -> None:
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--stale", dest="mode", action="store_const", const="stale",
                       help="Find obsolete Ninja objects and duplicate old test runtime DLLs.")
    modes.add_argument("--temporary", dest="mode", action="store_const", const="temporary",
                       help="Remove explicitly selected non-Development trees; defaults to ASan and coverage.")
    modes.add_argument("--reports", dest="mode", action="store_const", const="reports",
                       help="Prune redundant successful raw coverage and bound failed raw history.")
    parser.add_argument("--preset", choices=PRESETS, action="append", default=[])
    parser.add_argument("--older-than-days", type=float)
    parser.add_argument("--apply", action="store_true", help="Execute the previewed cleanup.")
    parser.add_argument("--json", action="store_true")


def run_selected(args: argparse.Namespace) -> int:
    if args.command == "coverage":
        return collect(args.scope, args.jobs, args.cmake_arg, keep_build=args.keep_build,
                       keep_raw_profiles=args.keep_raw_profiles)
    if args.command == "clean":
        return print_cleanup(clean(ROOT, args.mode, args.preset, apply=args.apply,
                                   older_than_days=args.older_than_days), args.json)
    if args.command == "validate" and args.instrumentation == "coverage":
        if (args.profile != "cpu" or args.preset not in {"development", "coverage"} or args.list or
                args.batch or args.filter or args.skip_long or selections(args)):
            raise ValueError("Coverage uses its complete Windows-native CPU scope; do not combine it with test selectors.")
        return collect(SCOPE, args.jobs, args.cmake_arg, keep_build=args.keep_build,
                       keep_raw_profiles=args.keep_raw_profiles)
    if args.command == "validate" and args.instrumentation == "address":
        if args.profile != "cpu" or args.preset not in {"development", "asan"}:
            raise ValueError("AddressSanitizer validation currently supports the native CPU profile.")
        args.command = "sanitizers"
        args.preset = "asan"
    if getattr(args, "keep_raw_profiles", False):
        raise ValueError("--keep-raw-profiles is only meaningful with coverage.")
    if args.command == "sanitizers":
        args.preset = "asan"
    if args.command == "build":
        operation = lambda: build_qualification(args) if args.temporary else build(args)
    else:
        operation = lambda: tests(args)
    temporary = not getattr(args, "list", False) and (
        getattr(args, "temporary", False) or args.command == "sanitizers")
    if temporary and any(not item.startswith("-D") or "=" not in item for item in args.cmake_arg):
        raise ValueError("Temporary builds require CMake cache -D arguments; use the preset directory.")
    return run_managed(ROOT, args.preset, operation, temporary=temporary,
                       keep=getattr(args, "keep_build", False) or (args.command == "build" and not temporary))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("doctor", help="Check development tool availability.").add_argument("--json", action="store_true")
    for name in ("format", "check-format", "analyze"):
        commands.add_parser(name, help="Delegate to pinned C++ quality tooling.", add_help=False)
    build_parser = commands.add_parser("build", help="Configure and build a preset.")
    add_build_options(build_parser)
    build_parser.add_argument("--target", action="append")
    add_lifetime_options(build_parser)
    test = commands.add_parser("test", help="Discover or run registered native, Python and workflow tests.")
    add_build_options(test)
    add_test_options(test)
    validate = commands.add_parser("validate", help="Build and run a CTest validation profile.")
    add_build_options(validate)
    add_test_options(validate)
    validate.add_argument("--profile", choices=("cpu", "hardware", "desktop", "full"), default="cpu")
    validate.add_argument("--instrumentation", choices=("none", "address", "coverage"), default="none")
    validate.add_argument("--keep-raw-profiles", action="store_true")
    add_lifetime_options(validate)
    sanitize = commands.add_parser("sanitizers", help="Build the AddressSanitizer preset and run its CPU-native suite.")
    add_build_options(sanitize, "asan")
    add_test_options(sanitize)
    add_lifetime_options(sanitize)
    coverage = commands.add_parser("coverage", help="Build and measure the Windows-native CPU scope.")
    coverage.add_argument("--scope", choices=(SCOPE,), default=SCOPE)
    coverage.add_argument("--jobs", type=int, default=DEFAULT_JOBS)
    coverage.add_argument("--cmake-arg", action="append", default=[])
    coverage.add_argument("--keep-build", action="store_true")
    coverage.add_argument("--keep-raw-profiles", action="store_true")
    add_clean_options(commands.add_parser("clean", help="Preview or remove generated build and coverage artifacts."))
    bench = commands.add_parser("benchmark", help="Run ECS, Lab, motion or renderer benchmarks.", add_help=False)
    bench.add_argument("suite", choices=("ecs", "lab", "lab_direct", "motion", "render"))
    add_build_options(bench)

    args, remainder = parser.parse_known_args()
    if args.command in ("format", "check-format", "analyze"):
        action = {"analyze": "tidy"}.get(args.command, args.command)
        return subprocess.call([sys.executable, str(ROOT / "tools/analysis/quality.py"), action, *remainder], cwd=ROOT)
    if args.command == "benchmark":
        try:
            if args.suite == "ecs":
                command = [str(build_directory(args.preset) / "TajsEngine.exe"), "--benchmark-ecs", *remainder]
                return run_managed(ROOT, args.preset, lambda: subprocess.call(command, cwd=ROOT))
            command = [sys.executable, str(ROOT / "tools" / "benchmarks" / f"{args.suite}.py")]
            if args.suite == "render":
                if args.preset in ("release", "msvc-release", "asan", "coverage"):
                    parser.error("The render suite uses native tests. Choose a test-enabled preset such as development.")
                command.extend(["--preset", args.preset])
                command.extend(remainder)
                command.extend(["--exe", str(build_directory(args.preset) / "TajsEngine.exe")])
                if any(option in remainder for option in ("--list", "--help", "-h")):
                    return subprocess.call(command, cwd=ROOT)
                if args.jobs < 1:
                    parser.error("--jobs must be positive")
                return run_managed(ROOT, args.preset, lambda: build(args) or subprocess.call(command, cwd=ROOT))
            if args.suite in ("motion", "lab_direct"):
                command.extend(["--exe", str(build_directory(args.preset) / "TajsEngine.exe")])
            command.extend(remainder)
            return subprocess.call(command, cwd=ROOT)
        except (OSError, ValueError) as error:
            print(error, file=sys.stderr)
            return 1
    if remainder:
        parser.error("unrecognized arguments: " + " ".join(remainder))
    if getattr(args, "jobs", 1) < 1:
        parser.error("--jobs must be positive")
    try:
        if args.command == "doctor":
            return doctor(args.json)
        return run_selected(args)
    except (OSError, ValueError, RuntimeError) as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
