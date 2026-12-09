"""Coverage evidence independent of disposable build trees."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile

FAILED_RAW_BUDGET = 1024 * 1024 * 1024


def artifact_root(root: Path) -> Path:
    return root / ".codex" / "artifacts"


def is_link(path: Path) -> bool:
    info = path.lstat()
    return path.is_symlink() or bool(getattr(info, "st_file_attributes", 0) &
                                    getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0))


def checked_directory(path: Path) -> Path:
    """Never traverse symlinks or Windows junctions when managing generated files."""
    if not path.is_dir() or is_link(path):
        raise ValueError(f"Not an ordinary directory: {path}")
    return path


def ensure_artifact_root(root: Path) -> Path:
    directory = root / ".codex"
    directory.mkdir(exist_ok=True)
    checked_directory(directory)
    store = artifact_root(root)
    store.mkdir(exist_ok=True)
    return checked_directory(store)


def files_below(directory: Path):
    checked_directory(directory)
    for parent, directories, files in os.walk(directory, followlinks=False):
        base = Path(parent)
        directories[:] = [name for name in directories if not is_link(base / name)]
        for name in files:
            path = base / name
            if not is_link(path) and path.is_file():
                yield path


def digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def retain_binary(source: Path, expected_digest: str, store: Path) -> Path:
    """The indexed LLVM profile needs its exact coverage-mapped executable."""
    if len(expected_digest) != 64 or any(c not in "0123456789abcdef" for c in expected_digest):
        raise ValueError("Invalid binary SHA-256.")
    binaries = store / "binaries"
    binaries.mkdir(parents=True, exist_ok=True)
    checked_directory(binaries)
    target = binaries / f"{expected_digest}.exe"
    if target.exists():
        if is_link(target) or digest(target) != expected_digest:
            raise ValueError(f"Archived binary does not match its identity: {target}")
        return target
    with tempfile.NamedTemporaryFile(dir=binaries, suffix=".copy", delete=False) as stream:
        temporary = Path(stream.name)
    try:
        shutil.copyfile(source, temporary)
        if digest(temporary) != expected_digest:
            raise ValueError("Instrumented binary changed while archiving.")
        temporary.replace(target)
    finally:
        temporary.unlink(missing_ok=True)
    return target


def coverage_stores(root: Path, build: Path) -> list[Path]:
    store = artifact_root(root) / "coverage"
    candidates = [store, build / "coverage"]
    if store.is_dir():
        candidates.extend(path for path in store.glob("legacy-*") if path.is_dir())
    return [checked_directory(path) for path in candidates if path.exists()]


def read_completed_run(run: Path) -> dict | None:
    result = run / "result.json"
    if not result.is_file() or is_link(result):
        return None
    try:
        report = json.loads(result.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return report if isinstance(report, dict) else None


def raw_profiles(run: Path) -> list[Path]:
    return [path for path in files_below(run) if path.suffix.lower() == ".profraw"]


def raw_retention_plan(stores: list[Path], failed_budget: int = FAILED_RAW_BUDGET) -> list[dict]:
    """Discard redundant successful profiles; bound completed failure history.

    Unknown/incomplete runs and explicitly retained profiles are never selected.
    Logs, JUnit, LCOV, indexed profiles and binaries are never selected.
    """
    plans = []
    failed = []
    for store in stores:
        if (store / "running.lock").exists():
            raise ValueError(f"Coverage store is locked: {store}")
        for run in sorted(store.glob("run-*")):
            if not run.is_dir() or is_link(run):
                continue
            report = read_completed_run(run)
            if report is None or report.get("keep_raw_profiles"):
                continue
            files = raw_profiles(run)
            if not files:
                continue
            size = sum(path.stat().st_size for path in files)
            item = {"run": run, "files": files, "bytes": size}
            if report.get("status") == "passed":
                # Legacy runs have raw.lcov instead of a run-local filtered report.
                if (report.get("source_state_verified") and
                        (run / "coverage.profdata").is_file() and (run / "raw.lcov").is_file()):
                    plans.append({**item, "reason": "indexed_success"})
            elif report.get("status") in {"failed", "interrupted"}:
                failed.append(item)
    # Keep newest complete failed runs while the default budget permits them.
    remaining = failed_budget
    for item in sorted(failed, key=lambda x: (x["run"] / "result.json").stat().st_mtime, reverse=True):
        if item["bytes"] <= remaining:
            remaining -= item["bytes"]
        else:
            plans.append({**item, "reason": "failed_raw_budget"})
    return plans


def apply_raw_plan(plan: list[dict]) -> int:
    removed = 0
    for item in plan:
        for path in item["files"]:
            if is_link(path) or not path.is_file() or path.suffix.lower() != ".profraw":
                raise ValueError(f"Coverage profile changed during cleanup: {path}")
            size = path.stat().st_size
            path.unlink()
            removed += size
    return removed


def archive_legacy_coverage(root: Path, build: Path) -> Path | None:
    """Move pre-lifecycle reports out of a build before explicit disposal."""
    old = build / "coverage"
    if not old.exists():
        return None
    checked_directory(old)
    if (old / "running.lock").exists():
        raise ValueError(f"Legacy coverage collection may still be active: {old}")
    store = ensure_artifact_root(root) / "coverage"
    store.mkdir(exist_ok=True)
    checked_directory(store)
    # Historical paths remain evidence of where the run occurred; do not rewrite them.
    latest = None
    latest_path = old / "latest.json"
    if latest_path.is_file() and not is_link(latest_path):
        latest = json.loads(latest_path.read_text(encoding="utf-8"))
    binary = build / "TajsEngine.exe"
    if isinstance(latest, dict):
        binary_info = latest.get("binary")
        expected = binary_info.get("sha256") if isinstance(binary_info, dict) else None
        if expected and binary.is_file() and digest(binary) == expected:
            retain_binary(binary, expected, store)
    destination = Path(tempfile.mkdtemp(prefix="legacy-", dir=store))
    destination.rmdir()
    old.rename(destination)
    return destination
