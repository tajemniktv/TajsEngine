"""Audit native viewport previews. One process per output. Lab loads can exceed 19 GiB.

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


def inspect(folder, output):
    png, = folder.glob("*.png")
    with Image.open(png) as image:
        rgb = image.convert("RGB")
        if rgb.size != (320, 180):
            raise ValueError(f"Unexpected preview dimensions {rgb.size}")
        preview = np.asarray(rgb)
    result = {"png": png.name, "display_hash": hashlib.sha256(preview.tobytes()).hexdigest(),
              "flat_preview": bool((preview == preview[0, 0]).all())}
    with png.with_suffix(".pfm").open("rb") as stream:
        if stream.readline().strip() != b"PF" or stream.readline().split() != [b"320", b"180"] or float(stream.readline()) != -1:
            raise ValueError("Unexpected RGB PFM header")
        samples = np.frombuffer(stream.read(), dtype="<f4").reshape(180, 320, 3)
    report = json.loads((folder / "report.json").read_text(encoding="utf-8"))
    scene, = report["scenes"]
    frame, = scene["captures"]
    if frame["output"] != output or report["status"] != "success":
        raise ValueError("Mismatched capture report")
    result["fallbacks"] = frame["fallback_reasons"]
    result["nonfinite"] = int((~np.isfinite(samples)).sum())
    result["status"] = "unavailable" if frame["contributions"]["effective"] is None else "captured"
    if result["nonfinite"]:
        result["status"] = "nonfinite"
    else:
        result["raw_range"] = [float(samples.min()), float(samples.max())]
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path(os.environ["LOCALAPPDATA"]) / "Programs/TajemnikTV/TajsEngine/TajsEngine.exe")
    parser.add_argument("--project", type=Path, default=ROOT / "projects/Lab/Lab.tproject")
    parser.add_argument("--camera", type=int, default=16043244896252462029)
    select = parser.add_mutually_exclusive_group(required=True)
    select.add_argument("--all", action="store_true")
    select.add_argument("--output", choices=outputs(), action="append")
    args = parser.parse_args()
    base = ROOT / ".codex/temp"
    base.mkdir(exist_ok=True, parents=True)
    destination = Path(tempfile.mkdtemp(prefix="output-audit-", dir=base))
    print(destination, flush=True)
    rows = {}
    for output in dict.fromkeys(args.output or outputs()):
        folder = destination / output
        folder.mkdir()
        command = [str(args.exe.resolve()), "--open", str(args.project.resolve()), "--capture-camera", str(args.camera),
                   "--capture-dir", str(folder), "--capture-report", str(folder / "report.json"),
                   "--size", "320x180", "--output", output, "--linear"]
        if output == "path-reference":
            command += ["--path-samples", "1", "--path-bounces", "2"]
        else:
            command += ["--technique", "hard"]
        if output == "shadow-visibility":
            command += ["--debug-light", "0"]
        try:
            with (folder / "log.txt").open("wb") as log:
                subprocess.run(command, cwd=ROOT, timeout=240, check=True, stdout=log, stderr=subprocess.STDOUT)
            row = inspect(folder, output)
        except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
            row = {"status": "failed", "error": str(error)}
        rows[output] = dict(row, command=command)
        (destination / "index.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
        print(output, row["status"], flush=True)
        # A provider may reject one output before writing a PNG. Keep collecting
        # evidence for unrelated outputs, but stop on repeated startup failures.
        if len(rows) >= 3 and all(item["status"] == "failed" for item in list(rows.values())[-3:]):
            print("Stopping after three consecutive capture failures.")
            break
    return int(any(row["status"] != "captured" for row in rows.values()))


if __name__ == "__main__":
    raise SystemExit(main())
