#!/usr/bin/env python3
"""Single entry point for local and CI development tasks (foundation)."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

from development.coverage import collect

ROOT = Path(__file__).resolve().parents[1]


def doctor() -> int:
    for name in ("git", "cmake", "ninja", "clang-cl" if os.name == "nt" else "clang++",
                 "clang-format", "clang-tidy", "llvm-profdata", "llvm-cov", "semgrep"):
        print(f"{name}: {shutil.which(name) or 'unavailable'}")
    return 0


def run_coverage(args: argparse.Namespace, parser: argparse.ArgumentParser) -> int:
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        return collect(args.scope, args.jobs, args.cmake_arg)
    except (OSError, ValueError) as error:
        print(str(error), file=sys.stderr)
        return 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("doctor", help="Show development tool availability.")
    for name in ("format", "check-format", "analyze"):
        commands.add_parser(name, help="Delegate to existing pinned C++ quality tooling.", add_help=False)
    coverage = commands.add_parser("coverage", help="Build and measure an explicitly scoped CPU test suite.")
    coverage.add_argument("--scope", choices=("ecs-portable", "windows-cpu"), default="ecs-portable")
    coverage.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    coverage.add_argument("--cmake-arg", action="append", default=[], help="Additional -D cache setting; use --cmake-arg=-DNAME=VALUE.")
    args, remainder = parser.parse_known_args()
    if args.command in ("format", "check-format", "analyze"):
        action = {"analyze": "tidy"}.get(args.command, args.command)
        # Explicit local CLI arguments, not an untrusted project or remote command.
        return subprocess.call([sys.executable, str(ROOT / "tools/analysis/quality.py"), action, *remainder], cwd=ROOT, shell=False)
    if remainder:
        parser.error("unrecognized arguments: " + " ".join(remainder))
    if args.command == "doctor":
        return doctor()
    return run_coverage(args, parser)


if __name__ == "__main__":
    raise SystemExit(main())
