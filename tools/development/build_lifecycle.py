"""Ownership and retention of local CMake build trees.

Direct CMake/IDE use remains supported. Only CLI-created disposable trees are
removed automatically; explicit cleanup of existing trees is preview-first.
"""
from __future__ import annotations

from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

from .artifact_store import (artifact_root, ensure_artifact_root, archive_legacy_coverage, checked_directory, coverage_stores,
                             files_below, is_link, raw_retention_plan, apply_raw_plan, digest)
from .native_testing import build_directory

PRESETS = ("debug", "development", "release", "msvc-debug", "msvc-development", "msvc-release", "coverage", "asan")
INSTRUMENTED = ("coverage", "asan")
MARKER = ".tajs-disposable-build.json"


def preset_path(root: Path, preset: str) -> Path:
    if preset not in PRESETS:
        raise ValueError(f"Unknown preset: {preset}")
    path = build_directory(preset, root=root)
    if path.parent.resolve() != root.resolve() or not path.name.startswith("cmake-build-"):
        raise ValueError(f"Refusing to manage a build outside the repository's preset directories: {path}")
    if path.exists() or path.is_symlink():
        checked_directory(path)
    return path


@contextmanager
def preset_lock(root: Path, preset: str):
    if preset not in PRESETS:
        raise ValueError(f"Unknown preset: {preset}")
    directory = ensure_artifact_root(root) / "locks"
    directory.mkdir(exist_ok=True)
    checked_directory(directory)
    lock = directory / f"{preset}.lock"
    try:
        with lock.open("x", encoding="utf-8") as stream:
            stream.write(str(os.getpid()) + "\n")
    except FileExistsError as error:
        raise ValueError(f"Preset may already be in use: {lock}. Remove a stale lock only after checking its owner.") from error
    try:
        yield
    finally:
        lock.unlink(missing_ok=True)


def marker_contents(root: Path, preset: str) -> dict:
    return {"schema_version": 1, "preset": preset, "source": str(root.resolve())}


def owned_tree(root: Path, preset: str, build: Path) -> bool:
    marker = build / MARKER
    if not marker.is_file() or is_link(marker):
        return False
    try:
        return json.loads(marker.read_text(encoding="utf-8")) == marker_contents(root, preset)
    except (OSError, ValueError):
        return False


def verify_build(root: Path, preset: str, build: Path) -> None:
    """Require a matching CMake source directory or our own pre-configure marker."""
    checked_directory(build)
    cache = build / "CMakeCache.txt"
    if cache.is_file() and not is_link(cache):
        for line in cache.read_text(encoding="utf-8").splitlines():
            if line.startswith("CMAKE_HOME_DIRECTORY:"):
                home = Path(line.split("=", 1)[1]).resolve()
                if home == root.resolve():
                    return
                raise ValueError(f"Build belongs to another source tree: {build}")
    if owned_tree(root, preset, build) and not cache.exists():
        return
    raise ValueError(f"Cannot establish build ownership from its CMake cache: {build}")


def remove_build(root: Path, preset: str, build: Path) -> Path | None:
    verify_build(root, preset, build)
    # Build directory deletion is explicit, or limited to trees we created.
    # shutil.rmtree on supported Python/Windows does not traverse junctions.
    archived = archive_legacy_coverage(root, build) if preset == "coverage" else None
    shutil.rmtree(build)
    return archived


def run_managed(root: Path, preset: str, operation, *, temporary: bool = False, keep: bool = False) -> int:
    if temporary and preset == "development":
        raise ValueError("Development is the persistent everyday build.")
    build = preset_path(root, preset)
    with preset_lock(root, preset):
        if preset == "coverage" and (build / "coverage" / "running.lock").exists():
            raise ValueError(f"Legacy coverage collection may still be active: {build}")
        if temporary and not keep and not build.exists():
            build.mkdir()
            (build / MARKER).write_text(json.dumps(marker_contents(root, preset)) + "\n", encoding="utf-8")
        if keep and owned_tree(root, preset, build):
            (build / MARKER).unlink()
        result = operation()
        if result == 0 and temporary and not keep and owned_tree(root, preset, build):
            try:
                remove_build(root, preset, build)
                print(f"Discarded disposable {preset} build; reports remain under {artifact_root(root)}.", file=sys.stderr)
            except (OSError, ValueError) as error:
                print(f"Validation passed; build cleanup incomplete: {error}", file=sys.stderr)
        elif temporary and result == 0 and not keep and build.exists():
            print(f"Preserved pre-existing {preset} build. Use clean --temporary --preset {preset} to preview removal.",
                  file=sys.stderr)
        elif temporary and result != 0:
            print(f"Retained {preset} build for failure investigation.", file=sys.stderr)
        return result


def normalized(path: Path) -> str:
    return os.path.normcase(os.path.normpath(str(path)))


def ninja_outputs(build: Path) -> set[str]:
    result = subprocess.run(["ninja", "-C", str(build), "-t", "targets", "all"], capture_output=True,
                            text=True, errors="replace", check=False)
    if result.returncode:
        raise ValueError(f"Cannot inspect current Ninja targets: {result.stderr.strip()}")
    outputs = {normalized(build / line.rpartition(": ")[0]) for line in result.stdout.splitlines()
               if ": " in line}
    if not outputs:
        raise ValueError(f"No Ninja outputs discovered: {build}")
    return outputs


def obsolete_object(path: Path, build: Path, outputs: set[str]) -> bool:
    parts = path.relative_to(build).parts
    if "CMakeFiles" not in parts or not any(part.endswith(".dir") for part in parts):
        return False
    if path.suffix.lower() == ".obj":
        return normalized(path) not in outputs
    if path.name.lower().endswith(".obj.d"):
        return normalized(path.with_suffix("")) not in outputs
    return False


def duplicate_test_runtime(path: Path, build: Path, outputs: set[str], embedded: bool) -> bool:
    if not embedded or path.suffix.lower() != ".dll" or normalized(path) in outputs:
        return False
    try:
        relative = path.relative_to(build / "tests")
    except ValueError:
        return False
    # Only the historical standalone-test DLL locations, not arbitrary fixture files.
    historical = {"amd_fidelityfx_framegeneration_dx12.dll", "amd_fidelityfx_loader_dx12.dll",
                  "amd_fidelityfx_upscaler_dx12.dll", "winpixeventruntime.dll",
                  "d3d12/d3d12core.dll", "d3d12/d3d12sdklayers.dll"}
    if relative.as_posix().lower() not in historical:
        return False
    counterpart = build / relative
    return (counterpart.is_file() and not is_link(counterpart) and
            path.stat().st_size == counterpart.stat().st_size and digest(path) == digest(counterpart))


def stale_files(root: Path, preset: str, build: Path) -> list[Path]:
    verify_build(root, preset, build)
    outputs = ninja_outputs(build)
    test_root = normalized(build / "tests") + os.sep
    embedded = not any(name.startswith(test_root) and name.lower().endswith(".exe") for name in outputs)
    return [path for path in files_below(build)
            if obsolete_object(path, build, outputs) or duplicate_test_runtime(path, build, outputs, embedded)]


def clean(root: Path, mode: str, presets: list[str], *, apply: bool = False, older_than_days: float | None = None) -> dict:
    if mode not in {"reports", "stale", "temporary"}:
        raise ValueError(f"Unknown cleanup mode: {mode}")
    if mode == "reports":
        if presets or older_than_days is not None:
            raise ValueError("Report cleanup uses the coverage retention policy, not preset/age selection.")
        with preset_lock(root, "coverage"):
            plans = raw_retention_plan(coverage_stores(root, preset_path(root, "coverage")))
            size = sum(item["bytes"] for item in plans)
            removed = apply_raw_plan(plans) if apply else 0
            return {"mode": mode, "applied": apply, "candidate_bytes": size, "removed_bytes": removed,
                    "runs": [{"path": str(item["run"]), "files": len(item["files"]), "bytes": item["bytes"],
                              "reason": item["reason"]} for item in plans]}
    if older_than_days is not None and (mode != "temporary" or not math.isfinite(older_than_days) or older_than_days < 0):
        raise ValueError("A nonnegative age filter is supported only for temporary builds.")
    selected = presets or (list(INSTRUMENTED) if mode == "temporary" else ["development"])
    if mode == "temporary" and "development" in selected:
        raise ValueError("Development is persistent; this command never deletes its build directory.")
    report = {"mode": mode, "applied": apply, "candidate_bytes": 0, "removed_bytes": 0, "builds": []}
    for preset in dict.fromkeys(selected):
        with preset_lock(root, preset):
            build = preset_path(root, preset)
            if not build.exists():
                continue
            if mode == "stale":
                paths = stale_files(root, preset, build)
                size = sum(path.stat().st_size for path in paths)
                if apply:
                    for path in paths:
                        path.unlink()
                item = {"preset": preset, "path": str(build), "files": len(paths), "bytes": size}
            else:
                verify_build(root, preset, build)
                paths = list(files_below(build))
                if older_than_days is not None:
                    last_write = max((path.stat().st_mtime for path in paths), default=build.stat().st_mtime)
                    if time.time() - last_write < older_than_days * 86400:
                        continue
                legacy = build / "coverage"
                if preset == "coverage" and (legacy / "running.lock").exists():
                    raise ValueError(f"Legacy coverage collection may still be active: {legacy}")
                # Reports are moved, not deleted, so do not count them as reclaimed.
                size = sum(path.stat().st_size for path in paths
                           if preset != "coverage" or not path.is_relative_to(legacy))
                item = {"preset": preset, "path": str(build), "files": len(paths), "bytes": size}
                if apply:
                    archived = remove_build(root, preset, build)
                    if archived:
                        item["archived_coverage"] = str(archived)
            report["builds"].append(item)
            report["candidate_bytes"] += size
            if apply:
                report["removed_bytes"] += size
    return report
