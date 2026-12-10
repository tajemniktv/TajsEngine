"""Import and capture the three pinned lighting fixtures with the native Windows engine."""
import argparse
import csv
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[2] / "tests" / "fixtures" / "lighting-reference"
FIXTURES = ("cornell_box", "material_bench", "penumbra_bench")


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def sha(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def run_fixture(exe, name, out, *, hardware, size, samples, bounces, prepare_only):
    out.mkdir()
    glb = ROOT / "assets" / f"{name}.glb"
    metadata = glb.with_suffix(".json")
    camera = read_json(metadata)["camera"]
    project = out / "Fixture.tproject"
    level = out / "Content" / "Levels" / "Main.tlevel"
    env = dict(os.environ, LOCALAPPDATA=str(out / "profile"), TAJSENGINE_DERIVED_DATA=str(out / "derived-data"))
    (out / "profile").mkdir()

    def run(*args):
        process = subprocess.run([exe, *args], cwd=out, env=env, encoding="utf-8",
                                 errors="replace", capture_output=True, timeout=300, check=False)
        with (out / "engine.log").open("a", encoding="utf-8") as log:
            log.write(f"> {args!r}\n{process.stdout}{process.stderr}\n")
        if process.returncode:
            raise RuntimeError(f"{name}: engine exited {process.returncode}; see {out / 'engine.log'}")
        return process.stdout

    run("--project", project, "--init-project", name)
    imported = run("--project", project, "--import-asset", glb)
    match = re.search(r"^imported\t([a-f0-9-]{36})\s*$", imported, re.MULTILINE)
    if not match:
        raise RuntimeError(f"{name}: engine did not report an imported Composition")
    run("--project", project, "--place-asset", match[1], "--open", level, "--save-level", level)
    rows = csv.DictReader(io.StringIO(run("--open", level, "--list-entities")), delimiter="\t")
    (linked_root,) = [row["id"] for row in rows
                      if row["source"] == match[1] and row["origin"] == "linked-root"]
    run("--open", level, "--detach-composition", linked_root, "--save-level", level)

    # Select the actual imported camera, not the model-viewer auto frame. Only
    # touch files generated in this disposable project, never the source GLB.
    doc = read_json(level)
    settings = doc["settings"]
    graph = doc["graph"]
    starter = {settings.pop(key, None) for key in ("active_camera", "active_sun")}
    graph["entities"] = [entity for entity in graph["entities"] if entity["id"] not in starter]
    (imported_camera,) = [entity for entity in graph["entities"] if entity["name"] == camera["node"]
                          and "camera" in entity.get("components", {})]
    settings["active_camera"] = imported_camera["id"]
    for native_key, expected in (("near_m", camera["near_m"]), ("far_m", camera["far_m"]),
                                 ("vertical_fov_degrees", math.degrees(camera["vertical_fov_rad"]))):
        actual = imported_camera["components"]["camera"][native_key]
        if not math.isclose(actual, expected, rel_tol=1e-6):
            raise RuntimeError(f"{name}: camera {native_key}={actual}, expected {expected}")
    level.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
    run("--validate-project", "--project", project)
    entry = {"fixture": name, "glb_sha256": sha(glb), "metadata_sha256": sha(metadata),
             "level": level.relative_to(out.parent).as_posix()}
    if prepare_only:
        return entry

    images = out / "images"
    report = out / "capture.json"
    run("--open", level, "--capture-dir", images, "--capture-report", report, "--linear", "--size", size,
        "--path-samples", str(samples), "--path-bounces", str(bounces), *([] if hardware else ["--warp"]))
    (pfm,) = images.glob("*.pfm")
    width, height = (int(value) for value in size.split("x"))
    result = read_json(report)
    (scene,) = result["scenes"]
    (capture,) = scene["captures"]
    if (result["status"] != "success" or result["resolution"] != [width, height]
            or capture["output"] != "path-reference" or capture["samples_per_pixel"] != samples
            or capture["reference_bounces"] != bounces):
        raise RuntimeError(f"{name}: capture report does not match the requested workload")
    # Native coordinates mirror glTF Z; verify the report used the imported pose.
    x, y, z = camera["translation_m"]
    if not all(math.isclose(a, b, abs_tol=1e-5)
               for a, b in zip(capture["camera"]["position_m"], (x, y, -z), strict=True)):
        raise RuntimeError(f"{name}: capture used an unexpected camera position")
    with pfm.open("rb") as file:
        header = (file.readline(), file.readline().split(), file.readline())
        pixels = file.read()
    if header != (b"PF\n", [str(width).encode(), str(height).encode()], b"-1.0\n") or len(pixels) != width * height * 12:
        raise RuntimeError(f"{name}: unexpected linear RGB PFM layout")
    maximum = 0.0
    for (sample,) in struct.iter_unpack("<f", pixels):
        if not math.isfinite(sample):
            raise RuntimeError(f"{name}: nonfinite linear sample")
        maximum = max(maximum, sample)
    if maximum <= 0.0:
        raise RuntimeError(f"{name}: capture contains no positive radiance")
    return dict(entry, report=report.relative_to(out.parent).as_posix(), pfm=pfm.relative_to(out.parent).as_posix(),
                pfm_sha256=sha(pfm), max_linear_rgb=maximum)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory for disposable projects and captures")
    parser.add_argument("--fixture", choices=FIXTURES, action="append", help="Repeat to select more than one; default all")
    parser.add_argument("--prepare-only", action="store_true", help="Import and validate without starting D3D12")
    parser.add_argument("--hardware", action="store_true", help="Use the hardware adapter instead of WARP")
    parser.add_argument("--size", default="64x36")
    parser.add_argument("--samples", type=int, default=4)
    parser.add_argument("--bounces", type=int, choices=range(2, 9), default=4)
    args = parser.parse_args()
    if not re.fullmatch(r"[1-9][0-9]*x[1-9][0-9]*", args.size):
        parser.error("--size must be WIDTHxHEIGHT with positive dimensions")
    if args.samples < 1:
        parser.error("--samples must be positive")
    exe = args.exe.resolve(strict=True)
    names = tuple(dict.fromkeys(args.fixture or FIXTURES))
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    manifest = {"exe_sha256": sha(exe), "backend_requested": None if args.prepare_only else ("hardware" if args.hardware else "warp"),
                "size": args.size, "samples": args.samples, "bounces": args.bounces, "fixtures": []}
    for name in names:
        manifest["fixtures"].append(run_fixture(exe, name, out / name, hardware=args.hardware,
                                                size=args.size, samples=args.samples, bounces=args.bounces,
                                                prepare_only=args.prepare_only))
        (out / "fixtures.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
