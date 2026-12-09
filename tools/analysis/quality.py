#!/usr/bin/env python3
"""IDE-independent first-party C++ formatting and static analysis."""
#  Copyright (c) Grzegorz Kaczmarski (TajemnikTV) 2026 - 2026. All rights reserved.
#
#
#
#

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
OWNED = {"application", "engine", "editor", "tests", "tools", "projects"}
SOURCES = {".c", ".cc", ".cpp", ".cxx"}
HEADERS = {".h", ".hh", ".hpp", ".hxx", ".inl", ".ipp"}
PIN = "22.1.3"


def git_paths(*args: str) -> set[str]:
    result = subprocess.check_output(["git", *args], cwd=ROOT)
    return {p.decode("utf-8", errors="surrogateescape") for p in result.split(b"\0") if p}


def first_party(path: str) -> bool:
    parts = Path(path).parts
    return bool(parts) and parts[0] in OWNED and not any(
        p in {"thirdparty", "generated", ".git", ".codex", ".idea"} or p.startswith("cmake-build-") for p in parts
    )


def relative(path: Path) -> str | None:
    try:
        return path.resolve().relative_to(ROOT).as_posix()
    except ValueError:
        return None


def select_paths(args: argparse.Namespace) -> set[str]:
    if args.files:
        paths = set()
        for name in args.files:
            p = ROOT / name
            rel = relative(p)
            if rel is None or not first_party(rel) or not p.is_file():
                raise ValueError(f"Not an existing first-party file: {name}")
            paths.add(rel)
        return paths
    untracked = git_paths("ls-files", "--others", "--exclude-standard", "-z")
    if args.full:
        return git_paths("ls-files", "-z") | untracked
    return git_paths("diff", "--name-only", "--no-renames", "-z", args.base or "HEAD", "--") | untracked


def tool(name: str, override: str | None, allow_mismatch: bool) -> str:
    executable = shutil.which(override or name)
    if not executable:
        raise ValueError(f"{name} not found; use the Visual Studio x64 Developer PowerShell or --{name}.")
    result = subprocess.check_output([executable, "--version"], text=True, errors="replace")
    match = re.search(r"\bversion\s+(\d+\.\d+\.\d+)", result)
    version = match.group(1) if match else "unknown"
    if version != PIN and not allow_mismatch:
        raise ValueError(
            f"{name} {version}, expected {PIN}. Update the policy intentionally or pass --allow-version-mismatch.")
    print(f"{name}: {version} ({executable})")
    return executable


def run(command: list[str]) -> tuple[int, str]:
    result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors="replace", check=False)
    return result.returncode, result.stdout


def format_files(args: argparse.Namespace, selected: set[str]) -> bool:
    files = sorted(p for p in selected if first_party(p) and Path(p).suffix.lower() in SOURCES | HEADERS
                   and (ROOT / p).is_file())
    if not files:
        print("No first-party C/C++ files selected for formatting.")
        return True
    formatter = tool("clang-format", args.clang_format, args.allow_version_mismatch)
    mode = ["-i", "--Werror"] if args.action == "format" else ["--dry-run", "--Werror"]

    def check(path: str) -> tuple[str, int, str]:
        code, output = run([formatter, "--style=file", "--fallback-style=none", *mode, str(ROOT / path)])
        return path, code, output

    failures = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for path, code, output in pool.map(check, files):
            if code:
                failures += 1
                print(f"FAIL {path}\n{output}", end="\n" if not output.endswith("\n") else "")
            elif args.verbose:
                print(f"OK {path}")
    print(f"Formatting: {len(files)} files, {failures} failures.")
    return failures == 0


def compilation_units(database: Path) -> dict[str, str]:
    entries = json.loads(database.read_text(encoding="utf-8-sig"))
    result = {}
    for entry in entries:
        path = Path(entry["file"])
        if not path.is_absolute():
            path = Path(entry["directory"]) / path
        rel = relative(path)
        if rel and first_party(rel) and path.is_file() and path.suffix.lower() in SOURCES:
            result[os.path.normcase(rel)] = rel
    return result


def tidy_files(args: argparse.Namespace, selected: set[str]) -> bool:
    build_dir = (ROOT / args.build_dir).resolve()
    database = build_dir / "compile_commands.json"
    if not database.is_file():
        raise ValueError(f"Missing {database}. Run cmake --preset debug in the x64 Developer PowerShell.")
    # Header changes can affect any TU; do not silently under-analyze.
    broad = args.full or any(
        (first_party(p) and Path(p).suffix.lower() in HEADERS)
        or Path(p).name == "CMakeLists.txt"
        or Path(p).suffix.lower() == ".cmake"
        or p in {".clang-tidy", "CMakePresets.json"}
        for p in selected
    )
    units = compilation_units(database)
    wanted = {os.path.normcase(p): p for p in selected
              if first_party(p) and Path(p).suffix.lower() in SOURCES and (ROOT / p).is_file()}
    missing = sorted(p for key, p in wanted.items() if key not in units)
    if missing:
        print("Selected sources absent from compilation database; reconfigure if they are intended build inputs:")
        for p in missing:
            print(f"  {p}")
    files = sorted(units.values() if broad else (units[k] for k in wanted if k in units))
    if not files:
        print("No compiled first-party C/C++ translation units selected.")
        return not missing
    if broad and not args.full:
        print("Header/build/policy change: conservatively checking all first-party translation units.")
    analyzer = tool("clang-tidy", args.clang_tidy, args.allow_version_mismatch)
    config = ROOT / ".clang-tidy"
    report = (ROOT / args.report_dir).resolve()
    report.mkdir(parents=True, exist_ok=True)
    strict = ["--warnings-as-errors=*"] if args.strict else []
    verify_code, verify_output = run([analyzer, f"--config-file={config}", "--verify-config"])
    if verify_code:
        print(verify_output)
        return False

    def check(path: str) -> dict:
        command = [analyzer, f"-p={build_dir}", f"--config-file={config}", *strict, str(ROOT / path)]
        code, output = run(command)
        name = re.sub(r"[^A-Za-z0-9_.-]", "_", path)[:100]
        digest = hashlib.sha256(path.encode("utf-8")).hexdigest()[:12]
        log = report / f"{name}-{digest}.log"
        log.write_text(output, encoding="utf-8", newline="\n")
        return {"file": path, "exit_code": code, "log": log.name,
                "reported_warnings": len(re.findall(r": warning:", output)),
                "reported_errors": len(re.findall(r": (?:fatal )?error:", output))}

    results = []
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for result in pool.map(check, files):
            results.append(result)
            status = "FAIL" if result["exit_code"] else "OK"
            print(f"{status} {result['file']}: {result['reported_warnings']} warnings, "
                  f"{result['reported_errors']} errors ({result['log']})")
            if args.verbose or result["exit_code"]:
                print((report / result["log"]).read_text(encoding="utf-8"), end="")
    summary = {"build_dir": str(build_dir), "strict": args.strict, "full_scope": broad,
               "missing_sources": missing, "translation_units": results}
    (report / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    failures = sum(r["exit_code"] != 0 for r in results)
    print(f"Static analysis: {len(results)} TUs, {failures} failed. Report: {report / 'summary.json'}")
    print("Diagnostic counts are per translation unit; shared header findings may repeat.")
    return not failures and not missing


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("format", "check-format", "tidy", "check"))
    scope = parser.add_mutually_exclusive_group()
    scope.add_argument("--full", action="store_true",
                       help="All first-party tracked/untracked C++ files or compiled TUs.")
    scope.add_argument("--base", help="Compare working tree with a Git revision instead of HEAD.")
    scope.add_argument("--files", nargs="+", help="Explicit first-party files, relative to repository root.")
    parser.add_argument("--build-dir", default="cmake-build-clang-debug")
    parser.add_argument("--report-dir", default=".codex/temp/analysis")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--clang-format")
    parser.add_argument("--clang-tidy")
    parser.add_argument("--strict", action="store_true", help="Treat enabled tidy warnings as errors (opt-in).")
    parser.add_argument("--allow-version-mismatch", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be at least 1")
    try:
        selected = select_paths(args)
        formatted = True
        analyzed = True
        if args.action in {"format", "check-format", "check"}:
            formatted = format_files(args, selected)
        if args.action in {"tidy", "check"}:
            analyzed = tidy_files(args, selected)
        return 0 if formatted and analyzed else 1
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        print(f"Analysis setup failed: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
