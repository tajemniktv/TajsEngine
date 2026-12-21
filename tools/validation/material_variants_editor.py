"""Verify imported material variants through the real editor, undo, save and reopen.

The source remains read-only; all authored changes use a new isolated project.
This fixture expects one linked assembly and one imported mesh with variants.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import io
import json
import os
import project_catalog as fixture_io
from pathlib import Path
import re
import subprocess


def digest(path):
    if path.suffix.lower() in (".tasset", ".tscene", ".tproject"):
        return hashlib.sha256(fixture_io.read(path)).hexdigest()
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=180)
    args = parser.parse_args()
    args.exe = args.exe.resolve(strict=True)
    args.source = args.source.resolve(strict=True)
    args.output = args.output.resolve()
    if args.timeout <= 0 or args.output == args.source.parent or args.source.parent in args.output.parents:
        parser.error("Use a new output directory outside the source asset directory")
    args.output.mkdir(parents=True, exist_ok=False)
    project = args.output / "Project" / "Variants.tproject"
    environment = dict(os.environ, LOCALAPPDATA=str(args.output / "Profile"))
    source_hash = digest(args.source)

    def run(name, *arguments):
        log = args.output / f"{name}.log"
        with log.open("wb") as output:
            result = subprocess.run([str(args.exe), *(str(value) for value in arguments)], env=environment,
                                    stdout=output, stderr=subprocess.STDOUT, timeout=args.timeout)
        if result.returncode:
            raise RuntimeError(f"{name} exited {result.returncode}; see {log}")
        return log.read_text(encoding="utf-8", errors="replace")

    run("initialize", "--project", project, "--init-project", "Material variants")
    imported = run("import", "--project", project, "--import-asset", args.source, "--project-source")
    identities = re.findall(r"^imported\t([0-9a-f-]+)\r?$", imported, re.MULTILINE)
    if len(identities) != 1:
        raise ValueError("Expected one imported Scene")
    level = project.parent / "Content" / "Scenes" / "Variants.tscene"
    run("placement", "--project", project, "--place-asset", identities[0], "--save-scene", level)
    run("configure", "--project", project, "--set-render-setting", "lighting_transport", "composable",
        "--set-render-setting", "diffuse_indirect", "environment", "--set-render-setting", "reconstruction_enabled", "false",
        "--set-render-setting", "frame_generation", "false")
    rows = list(csv.DictReader(io.StringIO(run("entities", "--open", level, "--list-entities")), delimiter="\t"))
    roots = [row for row in rows if row["origin"] == "linked-root"]
    if len(roots) != 1:
        raise ValueError("Expected one linked assembly")
    root = roots[0]["id"]
    asset_paths = list(fixture_io.paths(project.parent, "*.tasset"))
    assets = [json.loads(fixture_io.read(path)) for path in asset_paths]
    meshes = [asset["payload"] for asset in assets if asset["kind"] == "static_mesh"]
    if len(meshes) != 1 or not meshes[0].get("material_variants"):
        raise ValueError("The fixture needs one imported mesh with named material variants")
    mesh = meshes[0]
    defaults = {slot["id"]: slot["material"] for slot in mesh["material_slots"]}
    changed = [(i, value) for i, value in enumerate(mesh["material_variants"])
               if any(binding["material"] != defaults[binding["slot"]] for binding in value["materials"])]
    if not changed:
        raise ValueError("Expected a preset differing from default material assignments")
    index, variant = changed[0]
    label = "Material variant: " + variant["name"]
    unchanged = {path: digest(path) for path in asset_paths}
    initial_level = digest(level)

    def workflow(name, commands):
        script = args.output / f"{name}.tsv"
        script.write_text("\n".join("\t".join(str(value) for value in fields) for fields in commands) + "\n", encoding="utf-8")
        output = run(name, "--open", level, "--ui-script", script)
        events = [json.loads(line) for line in output.splitlines() if line.startswith('{"op":')]
        if not events or events[-1]["op"] != "complete":
            raise RuntimeError("The editor workflow did not complete")
        return events

    def activate(widget):
        return ("perform", widget, "activate")

    edited = workflow("edit", [
        activate(f"outliner.entity.{root}"),
        ("wait-for", "details.material_variant", "label", "Material variant: Default"),
        activate("details.material_variant"),
        ("wait-for", "menu.material_variants", "role", "menu"),
        ("assert", f"material_variant.{index}", "label", variant["name"]),
        activate(f"material_variant.{index}"),
        ("wait-for", "details.material_variant", "label", label),
        activate("command.109"),
        ("wait-for", "details.material_variant", "label", "Material variant: Default"),
        activate("command.110"),
        ("wait-for", "details.material_variant", "label", label),
        "key\tS\tctrl",
        ("wait", 150),
        ("snapshot", "saved_variant"),
    ])
    if digest(level) == initial_level:
        raise RuntimeError("Selecting and saving the preset did not write a native Level override")
    reopened = workflow("reopen", [
        activate(f"outliner.entity.{root}"),
        ("wait-for", "details.material_variant", "label", label),
        activate("details.material_variant"),
        activate("material_variant.default"),
        ("wait-for", "details.material_variant", "label", "Material variant: Default"),
        activate("command.109"),
        ("wait-for", "details.material_variant", "label", label),
        "key\tS\tctrl",
        ("snapshot", "reopened_variant_and_default_reset"),
    ])
    if any(digest(path) != expected for path, expected in unchanged.items()) or digest(args.source) != source_hash:
        raise RuntimeError("The instance preset edit changed a source asset or shared native asset")
    report = {"status": "passed", "source": str(args.source), "source_sha256": source_hash,
              "variant": variant["name"], "scope": "Actual linked-instance preset UI, undo/redo, save/reopen and default reset",
              "edit": edited, "reopen": reopened}
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print("Material variant UI, linked-instance overrides, undo/redo, native save/reopen and default reset passed.")


if __name__ == "__main__":
    main()
