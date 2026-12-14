"""Capture native PBRT imports with their authored camera and lighting.

This is a finite-output/render smoke gate, not a comparison with PBRT images.
Every project and level edit stays in a new artifact directory. Source files,
imported assets, imported lights and material emission are never edited.
"""
from __future__ import annotations

import argparse
from array import array
from collections import Counter
import csv
from datetime import datetime, timezone
import io
import json
import math
import os
from pathlib import Path
import re
import struct
import sys

from pbrt_scenes import catalog, digest, execute


DEFAULT_SCENES = ("glass-of-water/scene-v4.pbrt", "teapot-full/scene-v4.pbrt")


def entities(path):
    text = path.read_text(encoding="utf-8", errors="strict")
    header = "id\tparent\tname\tcomponents\torigin\tinstance\tsource\tpath\n"
    start = text.find(header)
    if start < 0:
        raise ValueError("Missing native --list-entities TSV header")
    rows = list(csv.DictReader(io.StringIO(text[start:]), delimiter="\t"))
    if not rows or any(not row["id"].isdigit() for row in rows):
        raise ValueError("Malformed native entity listing")
    return rows


def author_capture_scene(level, rows, source_scene, archive):
    original = level.read_bytes()
    archive.write_bytes(original)
    document = json.loads(original)
    if document.get("kind") != "scene" or document.get("schema_version") != 2:
        raise ValueError("Expected a native Scene with the supported schema")
    imported = [row for row in rows if row["source"] == source_scene and row["origin"].startswith("linked-")]
    cameras = [row for row in imported if "camera" in row["components"].split(",")]
    environments = [row for row in imported if "environment" in row["components"].split(",")]
    if len(cameras) != 1 or len(environments) > 1:
        raise ValueError("Select a PBRT scene with exactly one imported camera and at most one environment")
    settings, graph = document["payload"]["settings"], document["payload"]["graph"]
    directionals = [entity for entity in graph["entities"]
                    if entity.get("components", {}).get("light", {}).get("kind") == "directional"]
    if len(directionals) != 1 or directionals[0].get("name") != "Directional Light":
        raise ValueError("Expected the isolated placement's single default directional light")
    sun = directionals[0]["id"]
    sun_rows = [row for row in rows if row["id"] == str(sun)]
    sun_records = [entity for entity in graph["entities"] if entity["id"] == sun]
    if (len(sun_rows) != 1 or sun_rows[0]["origin"] != "local" or len(sun_records) != 1
            or sun_records[0].get("components", {}).get("light", {}).get("kind") != "directional"
            or sun_records[0].get("parent", 0) != 0 or "scene_instance" in sun_records[0]
            or any(entity.get("parent", 0) == sun for entity in graph["entities"])):
        raise ValueError("The isolated placement's synthetic default sun could not be identified safely")
    graph["entities"] = [entity for entity in graph["entities"] if entity["id"] != sun]
    settings["active_camera"] = int(cameras[0]["id"])
    if environments:
        settings["active_environment"] = int(environments[0]["id"])
        environment = "imported"
    else:
        # An absent native Environment uses the editor's preview gradient.
        # PBRT with no infinite light needs zero background radiance instead.
        empty = graph["next_entity_id"]
        if any(entity["id"] == empty for entity in graph["entities"]):
            raise ValueError("The native Scene's next entity ID is already in use")
        graph["next_entity_id"] += 1
        graph["entities"].append({"id": empty, "name": "PBRT zero background", "position": [0, 0, 0],
                                  "components": {"environment": {"strength": 0, "yaw_degrees": 0}}})
        settings["active_environment"] = empty
        environment = "explicit_zero_for_absent_source_environment"
    document["revision"] += 1
    level.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
    return {"camera_entity": settings["active_camera"], "camera_source_path": cameras[0]["path"],
            "removed_synthetic_sun": sun, "environment": environment,
            "imported_light_entities": [int(row["id"]) for row in imported
                                        if any(kind.endswith("-light") for kind in row["components"].split(","))],
            "original_level_sha256": digest(archive), "capture_level_sha256": digest(level)}


def check_artifacts(report_path, level, size, samples, bounces):
    report = json.loads(report_path.read_bytes())
    if report.get("schema_version") != 1 or report.get("status") != "success" or report.get("resolution") != list(size):
        raise ValueError("The capture report is not a successful capture at the requested resolution")
    scene, = report["scenes"]
    frame, = scene["captures"]
    if (Path(scene["path"]).resolve() != level.resolve() or frame["output"] != "path-reference"
            or frame["samples_per_pixel"] != samples or frame["requested_samples_per_pixel"] != samples
            or frame["reference_bounces"] != bounces or frame["linear_product"] != "raw_path_radiance"):
        raise ValueError("The capture did not use the requested native Scene and reference path budget")
    display, linear = (Path(frame["artifacts"][key]).resolve(strict=True) for key in ("display", "linear"))
    for artifact in (display, linear):
        if report_path.parent not in artifact.parents:
            raise ValueError("A capture artifact escaped its new artifact directory")
    with display.open("rb") as image:
        header = image.read(33)
    if (len(header) != 33 or header[:8] != b"\x89PNG\r\n\x1a\n" or header[12:16] != b"IHDR"
            or struct.unpack(">II", header[16:24]) != size or display.stat().st_size <= 33):
        raise ValueError("Missing or malformed PNG capture")
    pixels = array("f")
    with linear.open("rb") as image:
        if (image.readline().strip() != b"PF" or image.readline().split() != [str(x).encode() for x in size]
                or image.readline().strip() != b"-1.0"):
            raise ValueError("Expected a little-endian RGB PFM at the requested resolution")
        pixels.fromfile(image, size[0] * size[1] * 3)
        if image.read(1):
            raise ValueError("Unexpected trailing PFM pixels")
    if sys.byteorder != "little":
        pixels.byteswap()
    if any(not math.isfinite(value) or value < 0 for value in pixels):
        raise ValueError("Scene-linear HDR pixels must be finite and nonnegative")
    if not any(value > 0 for value in pixels):
        raise ValueError("The reference capture is entirely black; inspect the source lighting and path budget")
    return {"capture_report": str(report_path), "display": str(display), "linear": str(linear),
            "display_sha256": digest(display), "linear_sha256": digest(linear), "camera": frame["camera"],
            "providers": frame["providers"], "samples_per_pixel": samples,
            "linear_rgb": {"minimum": min(pixels), "maximum": max(pixels),
                           "mean": [sum(pixels[channel::3]) / (size[0] * size[1]) for channel in range(3)],
                           "positive_values": sum(value > 0 for value in pixels), "values": len(pixels)}}


def run_scene(source, index, args):
    folder = args.output / "samples" / f"{index:02d}-{source.parent.name}"
    folder.mkdir(parents=True)
    project = folder / "Project" / "Sample.tproject"
    level = project.parent / "Content" / "Scenes" / "Imported.tscene"
    environment = dict(os.environ, LOCALAPPDATA=str(folder / "Profile"))
    record = {"source": str(source), "source_sha256": digest(source), "status": "failed", "steps": {}}

    def run(name, *options):
        command = [args.exe, *options]
        result = execute(command, folder, name, environment, args.timeout)
        result["command"] = [str(value) for value in command]
        record["steps"][name] = result
        if result["status"] != "passed":
            raise RuntimeError(f"{name} {result['status']}; see {result['log']}")
        return Path(result["log"])

    try:
        run("initialize", "--project", project, "--init-project", f"PBRT capture {source.parent.name}")
        log = run("import", "--project", project, "--import-asset", source)
        ids = re.findall(r"^imported\t([0-9a-f-]+)\r?$", log.read_text(encoding="utf-8"), re.MULTILINE)
        if len(ids) != 1:
            raise ValueError("Expected exactly one imported Scene ID")
        assets_before = catalog(project)
        if assets_before[ids[0]]["kind"] != "scene":
            raise ValueError("PBRT import did not produce a Scene")
        run("placement", "--project", project, "--place-asset", ids[0], "--save-scene", level)
        rows = entities(run("entities", "--open", level, "--list-entities"))
        record["native_authoring"] = author_capture_scene(level, rows, ids[0], folder / "placement-original.json")
        reopened = entities(run("reopen", "--open", level, "--list-entities"))
        before_imported = [row for row in rows if row["origin"].startswith("linked-")]
        after_imported = [row for row in reopened if row["origin"].startswith("linked-")]
        if before_imported != after_imported or catalog(project, exclude=level) != assets_before:
            raise ValueError("Capture preparation changed imported native entities or assets")
        capture = folder / "Capture"
        report_path = capture / "capture.json"
        flags = ["--validate"] if args.validate else []
        run("capture", "--open", level, "--capture-dir", capture, "--capture-report", report_path,
            "--size", "x".join(map(str, args.size)), "--path-samples", args.samples, "--path-bounces", args.bounces,
            "--timings", *flags)
        record["artifacts"] = check_artifacts(report_path, level, args.size, args.samples, args.bounces)
        if digest(source) != record["source_sha256"] or catalog(project, exclude=level) != assets_before:
            raise ValueError("The PBRT source or imported native assets changed during capture")
        record["status"] = "passed"
    except (OSError, EOFError, ValueError, KeyError, TypeError, RuntimeError) as error:
        record["reason"] = str(error)
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="A new directory outside the source corpus")
    parser.add_argument("--scene", action="append", default=[], help="Exact relative PBRT path; may repeat")
    parser.add_argument("--size", default="160x90")
    parser.add_argument("--samples", type=int, default=64, metavar="1..4096")
    parser.add_argument("--bounces", type=int, choices=range(1, 9), default=8)
    parser.add_argument("--validate", action="store_true", help="Request D3D12 GPU validation for captures")
    parser.add_argument("--timeout", type=float, default=240, help="Seconds per CLI operation")
    args = parser.parse_args()
    args.exe, args.corpus, args.output = args.exe.resolve(strict=True), args.corpus.resolve(strict=True), args.output.resolve()
    if not re.fullmatch(r"[1-9][0-9]*x[1-9][0-9]*", args.size):
        parser.error("Size must be WIDTHxHEIGHT")
    args.size = tuple(map(int, args.size.split("x")))
    if (max(args.size) > 16384 or not 1 <= args.samples <= 4096 or args.timeout <= 0
            or args.output == args.corpus or args.corpus in args.output.parents):
        parser.error("Invalid size/budget/timeout, or output is inside the source corpus")
    sources = [(args.corpus / name).resolve(strict=True) for name in (args.scene or DEFAULT_SCENES)]
    if len(set(sources)) != len(sources) or any(args.corpus not in source.parents or source.suffix.lower() != ".pbrt" for source in sources):
        parser.error("Select distinct PBRT files inside the source corpus")
    args.output.mkdir(parents=True, exist_ok=False)
    report = {"schema_version": 1, "created_utc": datetime.now(timezone.utc).isoformat(),
              "executable": {"path": str(args.exe), "sha256": digest(args.exe)}, "corpus": str(args.corpus),
              "backend": "hardware", "gpu_validation": args.validate,
              "acceptance": "Native imported-camera render smoke and finite HDR output; no PBRT renderer equivalence is claimed.",
              "limitations": "RGB native transport, native depth limit and continuation-sampled emissive/environment lighting; finite-sample noise is expected.",
              "results": []}
    for index, source in enumerate(sources, 1):
        print(f"[{index}/{len(sources)}] {source.relative_to(args.corpus)}", flush=True)
        report["results"].append(run_scene(source, index, args))
        report["summary"] = dict(Counter(record["status"] for record in report["results"]))
        (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report["summary"], indent=2))
    return int(any(record["status"] != "passed" for record in report["results"]))


if __name__ == "__main__":
    sys.exit(main())
