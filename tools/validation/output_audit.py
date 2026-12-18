"""Audit native viewport previews. One shared viewport publication and an independent path reference. Lab loads can exceed 19 GiB.

Use --output depth for a smoke run or --all for the full, slow matrix.
Requires Pillow and numpy. Run with the matching checkout and installed build.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]


def outputs():
    header = (ROOT / "engine/renderer/frame/frame_options.h").read_text(encoding="utf-8")
    names = header.split("enum class Output {")[1].split("};")[0]
    table = header.split("std::array outputs{")[1].split("};")[0]
    viewport = header.split("std::array viewport_outputs{")[1].split("};")[0]
    mapping = dict(zip(re.findall(r"\b\w+\b", names), re.findall(r'file_stem = L"([\w-]+)"', table), strict=True))
    return [mapping[name] for name in re.findall(r"Output::(\w+)", viewport)]


def inspect(frame, size):
    output = frame["output"]
    artifacts = frame["artifacts"]
    if frame["contributions"]["effective"] is None:
        if any(artifacts.values()):
            raise ValueError("Unavailable output supplied artifacts")
        return {"status": "unavailable", "fallbacks": frame["fallback_reasons"]}
    png = Path(artifacts["display"])
    with Image.open(png) as image:
        rgb = image.convert("RGB")
        if rgb.size != size:
            raise ValueError(f"Unexpected preview dimensions {rgb.size}")
        preview = np.asarray(rgb)
    result = {"png": png.name, "display_hash": hashlib.sha256(preview.tobytes()).hexdigest(),
              "flat_preview": bool((preview == preview[0, 0]).all()),
              "near_white_fraction": float((preview.min(axis=2) >= 250).mean()),
              "near_black_fraction": float((preview.max(axis=2) <= 5).mean())}
    result["fallbacks"] = frame["fallback_reasons"]
    result["status"] = "captured"
    if artifacts.get("entity_ids"):
        if output != "surface-id":
            raise ValueError("Unexpected integer product")
        ids = np.fromfile(artifacts["entity_ids"], dtype="<u8").reshape(size[1], size[0])
        result["entity_count"] = int(np.count_nonzero(np.unique(ids)))
        return result
    with Path(artifacts["linear"]).open("rb") as stream:
        magic = stream.readline().strip()
        width, height = map(int, stream.readline().split())
        expected = (2048, 2048) if output == "shadow-map" else size
        if magic != b"PF" or (width, height) != expected or float(stream.readline()) != -1:
            raise ValueError("Unexpected RGB PFM header")
        result["raw_size"] = [width, height]
        samples = np.frombuffer(stream.read(), dtype="<f4").reshape(height, width, 3)
    result["nonfinite"] = int((~np.isfinite(samples)).sum())
    if result["nonfinite"]:
        result["status"] = "nonfinite"
    else:
        result["raw_range"] = [float(samples.min()), float(samples.max())]
    return result


def check_coverage(frames, rows, size):
    keys = ("depth", "surface-id", "trace-type")
    if not all(rows.get(key, {}).get("status") == "captured" for key in keys):
        return
    width, height = size
    def scalar(key):
        with Path(frames[key]["artifacts"]["linear"]).open("rb") as stream:
            for _ in range(3):
                stream.readline()
            # PFM stores bottom-up rows. Native integer readback starts at the top.
            return np.frombuffer(stream.read(), dtype="<f4").reshape(height, width, 3)[::-1, :, 0]
    depth = scalar("depth")
    hits = (depth >= 0) & (depth < 1)
    ids = np.fromfile(frames["surface-id"]["artifacts"]["entity_ids"], dtype="<u8").reshape(height, width)
    method = frames["trace-type"]["effective_settings"]["primary_visibility"]
    trace = np.where(hits, {"raster": 2, "software_ray": 3}[method], 0)
    for key, mismatch in (("surface-id", (ids != 0) != hits), ("trace-type", scalar("trace-type") != trace)):
        count = int(mismatch.sum())
        rows[key]["depth_disagreements"] = count
        if count:
            rows[key]["status"] = "coverage_mismatch"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path(os.environ["LOCALAPPDATA"]) / "Programs/TajemnikTV/TajsEngine/TajsEngine.exe")
    parser.add_argument("--project", type=Path, default=ROOT / "projects/Lab/Lab.tproject")
    parser.add_argument("--camera", type=int, help="Local camera entity in a standalone scene")
    parser.add_argument("--primary-visibility", choices=("raster", "software_ray"), help="Override the non-reference primary method")
    select = parser.add_mutually_exclusive_group(required=True)
    select.add_argument("--all", action="store_true")
    select.add_argument("--output", choices=outputs(), action="append")
    args = parser.parse_args()
    standalone = args.project.suffix.lower() == ".tscene"
    if args.camera is None:
        if standalone:
            parser.error("Choose a local --camera from the standalone scene's --list-entities output.")
        args.camera = 16043244896252462029
    size = (854, 480) if standalone else (320, 180)
    samples, bounces = (16, 4) if standalone else (1, 2)
    camera = None
    base = ROOT / ".codex/temp"
    base.mkdir(exist_ok=True, parents=True)
    destination = Path(tempfile.mkdtemp(prefix="output-audit-", dir=base))
    print(destination, flush=True)
    rows = {}
    selected = list(dict.fromkeys(args.output or outputs()))
    viewport = [name for name in selected if name != "path-reference"]
    batches = [viewport] if args.all else [[name] for name in viewport]
    if "path-reference" in selected:
        batches.append(["path-reference"])
    for names in batches:
        batch = len(names) > 1 or names == ["surface-id"]
        folder = destination / ("viewport" if batch else names[0])
        folder.mkdir()
        command = [str(args.exe.resolve()), "--open", str(args.project.resolve()), "--capture-camera", str(args.camera),
                   "--capture-dir", str(folder), "--capture-report", str(folder / "report.json"),
                   "--size", f"{size[0]}x{size[1]}", "--linear"]
        if names == ["path-reference"]:
            command += ["--path-samples", str(samples), "--path-bounces", str(bounces)]
        else:
            command += ["--composable-outputs"] if batch else ["--output", names[0]]
            command += ["--technique", "hard"]
            if args.primary_visibility:
                command += ["--primary-visibility", args.primary_visibility]
        try:
            with (folder / "log.txt").open("wb") as log:
                subprocess.run(command, cwd=ROOT, timeout=600, check=True, stdout=log, stderr=subprocess.STDOUT)
            report = json.loads((folder / "report.json").read_text(encoding="utf-8"))
            scene, = report["scenes"]
            frames = {frame["output"]: frame for frame in scene["captures"]}
            if report["status"] != "success" or len(frames) != len(scene["captures"]):
                raise ValueError("Invalid batch report")
        except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
            for name in names:
                rows[name] = dict(status="failed", error=str(error), command=command)
        else:
            for name in names:
                try:
                    frame = frames[name]
                    if camera is None:
                        camera = frame["camera"]
                    if frame["camera"] != camera or camera["entity"] != args.camera:
                        raise ValueError("Camera changed across captures")
                    if (args.primary_visibility and name != "path-reference"
                            and frame["requested_settings"]["primary_visibility"] != args.primary_visibility):
                        raise ValueError("Primary visibility override did not reach frame planning")
                    row = inspect(frame, size)
                    if name == "path-reference" and row["status"] == "captured":
                        scaling = frame["upscaling"]
                        if (frame["samples_per_pixel"] != samples or frame["reference_bounces"] != bounces
                                or scaling["render_size"] != list(size) or scaling["display_size"] != list(size)
                                or scaling["effective_quality"] != 0):
                            raise ValueError("Reference sample count, bounce limit or native resolution mismatch")
                except (OSError, ValueError, TypeError, KeyError) as error:
                    row = {"status": "failed", "error": str(error)}
                rows[name] = dict(row, command=command)
                print(name, row["status"], flush=True)
            if batch:
                check_coverage(frames, rows, size)
        (destination / "index.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
    return int(any(row["status"] != "captured" for row in rows.values()))


if __name__ == "__main__":
    raise SystemExit(main())
