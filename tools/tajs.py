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
from development.native_testing import ROOT, build_directory, ctest_command, discover, test_result, write_report

PRESETS = ("debug", "development", "release", "msvc-debug", "msvc-development", "msvc-release", "coverage", "asan")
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
    return [*args.label, *filter(None, (args.environment, args.subsystem, args.type))]


def tests(args: argparse.Namespace) -> int:
    labels = selections(args)
    if args.command == "sanitizers":
        args.preset = "asan"
        labels.extend(["native", "cpu"])
    if args.command == "validate" and args.profile != "full":
        labels.append(args.profile)
    if args.batch and "native" not in labels:
        labels.append("native")
    command = ctest_command(build_directory(args.preset), labels, args.filter)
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

    report_root = ROOT / ".codex/temp/validation"
    report_root.mkdir(parents=True, exist_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix=f"{args.command}-{args.preset}-", dir=report_root))
    started = time.monotonic()
    report = {"schema_version": 1, "preset": args.preset, "selection": labels,
              "profile": getattr(args, "profile", None), "run_directory": str(run_dir),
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
    parser.add_argument("--filter", help="CTest test name regular expression")
    parser.add_argument("--subsystem", help="Subsystem label, for example ecs, renderer, or editor")
    parser.add_argument("--type", choices=("native", "python", "workflow"), help="Select by test type")
    parser.add_argument("--environment", choices=("cpu", "warp", "hardware", "desktop", "offscreen"))
    parser.add_argument("--label", action="append", default=[], help="Require a CTest label. May be repeated.")
    parser.add_argument("--batch", action="store_true", help="Run the selected native tests in one engine invocation")
    parser.add_argument("--json", action="store_true")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("doctor", help="Check development tool availability.").add_argument("--json", action="store_true")
    for name in ("format", "check-format", "analyze"):
        commands.add_parser(name, help="Delegate to pinned C++ quality tooling.", add_help=False)
    build_parser = commands.add_parser("build", help="Configure and build a preset.")
    add_build_options(build_parser)
    build_parser.add_argument("--target", action="append")
    test = commands.add_parser("test", help="Discover or run registered native, Python and workflow tests.")
    add_build_options(test)
    add_test_options(test)
    validate = commands.add_parser("validate", help="Build and run a CTest validation profile.")
    add_build_options(validate)
    add_test_options(validate)
    validate.add_argument("--profile", choices=("cpu", "warp", "desktop", "full"), default="cpu")
    sanitize = commands.add_parser("sanitizers", help="Build the AddressSanitizer preset and run its CPU-native suite.")
    add_build_options(sanitize, "asan")
    add_test_options(sanitize)
    coverage = commands.add_parser("coverage", help="Build and measure the Windows-native CPU scope.")
    coverage.add_argument("--scope", choices=(SCOPE,), default=SCOPE)
    coverage.add_argument("--jobs", type=int, default=DEFAULT_JOBS)
    coverage.add_argument("--cmake-arg", action="append", default=[])
    bench = commands.add_parser("benchmark", help="Run the native ECS benchmark or the external Lab orchestrator.", add_help=False)
    bench.add_argument("suite", choices=("ecs", "lab"))
    bench.add_argument("--preset", choices=PRESETS, default="development")

    args, remainder = parser.parse_known_args()
    if args.command in ("format", "check-format", "analyze"):
        action = {"analyze": "tidy"}.get(args.command, args.command)
        return subprocess.call([sys.executable, str(ROOT / "tools/analysis/quality.py"), action, *remainder], cwd=ROOT)
    if args.command == "benchmark":
        try:
            if args.suite == "ecs":
                command = [str(build_directory(args.preset) / "TajsEngine.exe"), "--benchmark-ecs", *remainder]
            else:
                command = [sys.executable, str(ROOT / "tools/benchmarks/lab.py"), *remainder]
            return subprocess.call(command, cwd=ROOT)
        except OSError as error:
            print(error, file=sys.stderr)
            return 1
    if remainder:
        parser.error("unrecognized arguments: " + " ".join(remainder))
    if getattr(args, "jobs", 1) < 1:
        parser.error("--jobs must be positive")
    try:
        if args.command == "doctor":
            return doctor(args.json)
        if args.command == "coverage":
            return collect(args.scope, args.jobs, args.cmake_arg)
        if args.command == "build":
            return build(args)
        return tests(args)
    except (OSError, ValueError, RuntimeError) as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
