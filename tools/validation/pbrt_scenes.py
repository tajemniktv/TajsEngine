"""Exercise PBRT managed import, reimport and native round trips without changing the corpus."""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import fnmatch
import hashlib
import json
import os
import project_catalog as fixture_io
from pathlib import Path
import re
import subprocess
import sys
import time


def digest(path):
    if path.suffix.lower() in (".tasset", ".tscene", ".tproject"):
        return hashlib.sha256(fixture_io.read(path)).hexdigest()
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def execute(command, folder, name, environment, timeout):
    log = folder / f"{name}.log"
    start = time.monotonic()
    with log.open("wb") as output:
        try:
            result = subprocess.run([str(value) for value in command], stdout=output,
                                    stderr=subprocess.STDOUT, env=environment, timeout=timeout)
            status, code = ("passed" if result.returncode == 0 else "failed"), result.returncode
        except subprocess.TimeoutExpired:
            status, code = "timeout", None
    return {"status": status, "exit_code": code, "seconds": round(time.monotonic() - start, 3), "log": str(log)}


def catalog(project, *, exclude=None):
    return {record["id"]: record for path, record in fixture_io.documents(project) if path != exclude}


def run_scene(source, index, args):
    relative = source.relative_to(args.corpus).as_posix()
    record = {"path": relative, "source_sha256": digest(source), "import": {"status": "not_run"},
              "reimport": {"status": "not_run"}, "native_roundtrip": {"status": "not_run"},
              "render_verification": {"status": "not_run"}}
    folder = args.output / "samples" / f"{index:04d}-{source.parent.name}"
    folder.mkdir(parents=True)
    project = folder / "Project" / "Sample.tproject"
    environment = dict(os.environ, LOCALAPPDATA=str(folder / "Profile"))

    def run(name, *options):
        value = execute([args.exe, "--project", project, *options], folder, name, environment, args.timeout)
        record[name] = value
        return value["status"] == "passed"

    if not run("initialize", "--init-project", source.parent.name):
        return record
    if not run("import", "--import-asset", source, "--project-source"):
        return record
    text = Path(record["import"]["log"]).read_text(encoding="utf-8", errors="replace")
    ids = re.findall(r"^imported\t([0-9a-f-]+)\r?$", text, re.MULTILINE)
    try:
        if len(ids) != 1:
            raise ValueError("Expected exactly one imported native asset ID")
        initial = catalog(project)
        if initial[ids[0]]["kind"] != "scene":
            raise ValueError("PBRT import did not produce a Scene")
        record["native_assets"] = dict(Counter(asset["kind"] for asset in initial.values()))
        record["native_composition"] = ids[0]
        curves = re.search(r"PBRT: tessellated (\d+) cylindrical curves into (\d+) native meshes \((\d+) vertex and index bytes\)", text)
        if curves:
            record["curves"] = dict(zip(("strands", "meshes", "geometry_bytes"), map(int, curves.groups())))
            batches = [asset for asset in initial.values() if asset["kind"] == "static_mesh"
                       and ":curve:index:" in asset.get("source", {}).get("object", "")]
            if len(batches) != record["curves"]["meshes"]:
                raise ValueError("A curve batch was lost or aliased during native import")
        record["hair_materials"] = sum(1 for asset in initial.values() if asset["kind"] == "material"
                                       and asset["payload"]["parameters"].get("hair"))
        if not run("reimport", "--reimport-asset", ids[0], "--allow-index-matches"):
            return record
        second = catalog(project)
        if set(initial) != set(second) or initial[ids[0]]["payload"] != second[ids[0]]["payload"]:
            raise ValueError("An unchanged PBRT reimport changed native identities or hierarchy")
        for asset_id, asset in initial.items():
            if asset["kind"] in ("static_mesh", "material") and (
                    asset["payload"] != second[asset_id]["payload"]
                    or asset.get("source", {}).get("object") != second[asset_id].get("source", {}).get("object")):
                raise ValueError(f"Unchanged PBRT reimport changed geometry, material or source mapping for {asset_id}")
        level = project.parent / "Content" / "Scenes" / "Imported.tscene"
        if not run("placement", "--place-asset", ids[0], "--save-scene", level):
            return record
        record["native_roundtrip"] = execute([args.exe, "--open", level, "--list-entities"], folder,
                                              "reopen", environment, args.timeout)
        if digest(source) != record["source_sha256"]:
            raise ValueError("Source scene changed during validation")
    except (OSError, ValueError, KeyError, TypeError) as failure:
        record["native_roundtrip"] = {"status": "failed", "reason": str(failure)}
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="A new output directory outside the source corpus")
    parser.add_argument("--scene", action="append", default=[], help="Relative path glob; may repeat")
    parser.add_argument("--timeout", type=float, default=240)
    args = parser.parse_args()
    args.exe = args.exe.resolve(strict=True)
    args.corpus = args.corpus.resolve(strict=True)
    args.output = args.output.resolve()
    if args.timeout <= 0 or args.output == args.corpus or args.corpus in args.output.parents:
        parser.error("Timeout must be positive and output must be outside the source corpus")
    paths = sorted(path for path in args.corpus.rglob("scene-v4.pbrt") if path.is_file()
                   and (not args.scene or any(fnmatch.fnmatchcase(path.relative_to(args.corpus).as_posix(), pattern)
                                             for pattern in args.scene)))
    if not paths:
        parser.error("No scene-v4.pbrt documents matched the selection")
    args.output.mkdir(parents=True, exist_ok=False)
    report = {"schema_version": 1, "created_utc": datetime.now(timezone.utc).isoformat(),
              "executable": {"path": str(args.exe), "sha256": digest(args.exe)}, "corpus": str(args.corpus),
              "acceptance": "Conversion and native reopening do not establish source-renderer fidelity.", "results": []}
    for index, path in enumerate(paths, 1):
        print(f"[{index}/{len(paths)}] {path.relative_to(args.corpus)}", flush=True)
        report["results"].append(run_scene(path, index, args))
        pending = args.output / "report.pending.json"
        pending.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        pending.replace(args.output / "report.json")
    report["summary"] = {name: dict(Counter(record[name]["status"] for record in report["results"]))
                         for name in ("import", "reimport", "native_roundtrip", "render_verification")}
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report["summary"], indent=2))
    return int(any(record["native_roundtrip"]["status"] != "passed" for record in report["results"]))


if __name__ == "__main__":
    sys.exit(main())
