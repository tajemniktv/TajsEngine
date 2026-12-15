"""Benchmark one source submission at a time through the native renderer tests."""

import argparse
from array import array
import csv
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

from lab import ROOT, build_fingerprint, image_size, read_pfm, rgb_error, sha256
from motion import asset_digest, distribution
from render_metrics import compare_linear, summarize

VERSION = 1
# Each control isolates a cost. Larger scenes are independent integration workloads.
CONTROLS = {
    "clear": None, "empty": None, "unlit": "empty", "pbr": "unlit",
    "directional": "pbr", "geometry": "directional", "coverage": "directional",
    "directional-depth": "directional", "geometry-depth": "geometry", "directional-cpu": "directional",
    "geometry-split-depth": "geometry-depth", "geometry-degenerate-depth": "geometry-depth",
    "directional-visibility": "directional", "directional-software": "directional",
    "textured": "directional", "layered": "textured", "point": "pbr", "spot": "point",
    "point-visibility": "point", "point-cluster": "point-visibility", "many-spread": "point-cluster", "many-overlap": "many-spread",
    "point-software": "point", "many-spread-raster": "many-spread", "many-overlap-raster": "many-overlap",
    "shadow-off": None, "shadow-static": "shadow-off", "shadow-moving": "shadow-static",
    "cornell": None, "material": None, "energy": None, "penumbra": None,
    "studio": None, "courtyard": None, "indoor": None, "outdoor": None, "dynamic": "indoor", "streaming": "outdoor",
}
REFERENCE = {"cornell": (128, 128), "material": (160, 80), "penumbra": (160, 80), "energy": (160, 90)}
CHANGING = {"dynamic", "streaming", "shadow-moving"}
PERIOD = 12
HARDWARE_KEYS = ("adapter", "vendor_id", "device_id", "subsystem_id", "revision", "driver",
                 "shader_model", "gpu_validation", "api_validation", "gpu_markers", "resource_events")


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, allow_nan=False).encode()).hexdigest()


def sources(exe):
    def git(*args):
        return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()

    paths = ["tests/support/benchmark_scenes.h", "tests/support/lighting_route.h", "tests/support/render_fixture.h"]
    paths += [f"tests/fixtures/rendering/reference/{name.title()}.pbrt" for name in REFERENCE if name != "energy"]
    inputs = ROOT / "tests/fixtures/rendering/Content"
    paths.extend(p.relative_to(ROOT).as_posix() for p in sorted(inputs.rglob("*")) if p.is_file())
    staged = exe.parent / "tests/rendering"
    return {"fixture_pack": asset_digest(staged), "commit": git("rev-parse", "HEAD"),
            "changes": git("status", "--porcelain", "--untracked-files=normal", "--", "engine", "application", "tests", "tools"),
            "assets": {path: hashlib.sha256((ROOT / path).read_bytes().replace(b"\r\n", b"\n")).hexdigest()
                       for path in paths}}


def request(args, name):
    width, height = REFERENCE.get(name, args.size)
    return dict(schema=VERSION, fixture=name, width=width, height=height, warmup=args.warmup,
                frames=args.frames, present=args.present or name == "clear")


def validate(data, config, diagnostic):
    name = config["fixture"]
    for field in ("fixture", "schema", "present"):
        if data[field] != config[field]:
            raise ValueError(f"{name}: native {field} differs from request")
    hw = data["hardware"]
    if hw["api_validation"] or hw["gpu_validation"] or hw["ray_counters"] != diagnostic or data["diagnostic"] != diagnostic:
        raise ValueError(f"{name}: unexpected measurement instrumentation")
    rows = data["frames"]
    moving = name in CHANGING
    phases = ["cold", "warm"] + ["warmup"] * config["warmup"] + ["changing" if moving else "steady"] * config["frames"]
    if [r["phase"] for r in rows] != phases:
        raise ValueError(f"{name}: incomplete or misclassified frame sequence")
    size = [config["width"], config["height"]]
    previous = 0
    for i, row in enumerate(rows):
        if row["render_size"] != size or row["output_size"] != size:
            raise ValueError(f"{name}: internal or output resolution changed")
        if row["generated"] or row["submission_id"] <= previous:
            raise ValueError(f"{name}: expected unique source submissions")
        previous = row["submission_id"]
        if row["pose"] != ((i - 2) % PERIOD if moving and i >= 2 else 0):
            raise ValueError(f"{name}: incorrect route pose")
        if name in REFERENCE and row["path_samples"] != i + 1:
            raise ValueError(f"{name}: reference sample did not advance")
        if not {"prepare", "record", "acquire", "submit", "synchronize", "frame"} <= row["cpu_ms"].keys() or (
                "present" in row["cpu_ms"]) != config["present"]:
            raise ValueError(f"{name}: missing or unexpected CPU boundary")
        gpu = row["gpu_ms"]
        if name.endswith("-depth") and not {"depth_prepass", "depth_pyramid", "occlusion_culling"} <= gpu.keys():
            raise ValueError("Missing depth prepass or occlusion work")
        if name == "directional-cpu" and "culling" in gpu:
            raise ValueError("Unexpected GPU camera culling")
        if name.endswith("-raster") and "receiver_lights" in gpu:
            raise ValueError("Unexpected receiver clustering on the raster control")
        if not 0 <= gpu["direct_list"] <= gpu["covered"] <= gpu["frame"]:
            raise ValueError(f"{name}: invalid GPU intervals")
        if row["memory_bytes"]["peak_allocated"] < row["memory_bytes"]["allocated"]:
            raise ValueError(f"{name}: invalid allocation ledger")
        if name != "clear":
            decision = data["settings"][row["settings_index"]]
            if decision["denied_resources"] or decision["fallback_reasons"]:
                raise ValueError(f"{name}: unexpected provider fallback {decision['fallback_reasons']}")
    if diagnostic:
        counts = rows[-1]["counters"]
        if name in REFERENCE and not counts.get("Ray.NearestQueries"):
            raise ValueError(f"{name}: no measured ray queries")
        if name.startswith(("directional", "point", "geometry")) or name in ("pbr", "coverage", "unlit"):
            area = size[0] * size[1] * (.125 if name == "coverage" else .5)
            if counts["visible_receivers"] != 1 or abs(counts["receiver_pixels"] - area) > sum(size):
                raise ValueError(f"{name}: receiver coverage changed")
        if name == "many-overlap" and not counts["overflow_tiles"]:
            raise ValueError("Dense lights did not exercise the overflow path")
        if name == "many-spread" and (counts["overflow_tiles"] or not counts["light_candidates"]):
            raise ValueError("Sparse lights did not exercise explicit candidates")


def launch(exe, directory, config, diagnostic):
    directory.mkdir(parents=True)
    (directory / "benchmark-input.json").write_text(json.dumps(dict(config, diagnostic=diagnostic)), encoding="utf-8")
    case = "Desktop.Presentation" if config["present"] else "Hardware.Offscreen"
    command = [exe, "--test", "--test-in-process", "--gtest_repeat=1", "--gtest_output=",
               f"--gtest_filter=RendererBenchmark{case}", "--test-artifacts", directory]
    log = directory / "native.log"
    with log.open("wb") as stream:
        completed = subprocess.run(command, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT, timeout=1800)
    files = list(directory.glob("*/samples.json"))
    if completed.returncode or len(files) != 1:
        raise RuntimeError(f"Native measurement failed or was skipped. See {log}")
    data = json.loads(files[0].read_text(encoding="utf-8"))
    validate(data, config, diagnostic)
    return data, files[0]


def identity(data):
    # Include the ordered decisions and camera route, without volatile frame IDs.
    route = []
    for row in data["frames"]:
        decision = {}
        if "settings_index" in row:
            settings = data["settings"][row["settings_index"]]
            decision = {key: settings[key] for key in ("requested_settings", "effective_settings", "providers")}
        route.append((row["phase"], row["pose"], row.get("camera"), row.get("path_samples"), decision))
    return {"interval": "direct_queue_elapsed", "route_sha256": digest(route), "hardware": {k: data["hardware"][k] for k in HARDWARE_KEYS},
            "compiler": data["compiler"], "configuration": data["configuration"],
            "present_proxy": data.get("present_proxy")}


def compare_case(current, baseline, root, previous):
    if current["identity"] != baseline["identity"]:
        raise ValueError("Incompatible fixture, hardware, route, build configuration or rendering decisions")
    if current["runs"] != baseline["runs"]:
        raise ValueError("Repeat count changed")
    result = {}
    for phase in ("steady", "changing"):
        if phase in current["summary"]:
            for clock in ("cpu_ms", "gpu_ms"):
                before = baseline["summary"][phase][clock]["frame"]
                after = current["summary"][phase][clock]["frame"]
                result[clock] = {key: after[key] - before[key] for key in ("p50", "p95", "p99")}
    if current["images"].keys() != baseline["images"].keys():
        raise ValueError("Linear comparison endpoints changed")
    result["linear"] = {}
    for key, image in current["images"].items():
        old = baseline["images"][key]
        path = previous / old["file"]
        if sha256(path) != old["sha256"]:
            raise ValueError("Baseline linear image changed")
        result["linear"][key] = compare_linear(path, root / image["file"], current["size"])
    return result


def measure(args, output, config, assets):
    name = config["fixture"]
    size = [config["width"], config["height"]]
    result = {"size": size, "control": CONTROLS[name], "runs": args.runs, "raw": [], "images": {}, "replay": []}
    runs, setup = [], []
    expected = None
    for i in range(args.runs + int(name != "clear")):
        diagnostic = i == args.runs
        label = "diagnostic" if diagnostic else f"run-{i + 1}"
        data, path = launch(args.exe, output / name / label, config, diagnostic)
        key = identity(data)
        if expected is not None and key != expected:
            raise ValueError(f"{name}: hardware, route or settings changed between replays")
        expected = key
        relative = str(path.relative_to(output))
        if diagnostic:
            result["diagnostic"] = relative
            result["diagnostic_counters"] = summarize([data["frames"]])["changing" if name in CHANGING else "steady"]["counters"]
        else:
            result["raw"].append(relative)
            runs.append(data["frames"])
            setup.append(data["setup_ms"])
        if name != "clear":
            image = path.with_name("final.pfm")
            if i:
                comparison = compare_linear(output / result["images"]["final"]["file"], image, size)
                result["replay"].append({"run": label, **comparison})
                if not comparison["exact"]:
                    raise ValueError(f"{name}: scene-linear replay diverged on {label}: {comparison}")
            if not i or diagnostic:
                for capture in path.parent.glob("*.pfm"):
                    result["images"].setdefault(capture.stem, {"file": str(capture.relative_to(output)), "sha256": sha256(capture)})
            if diagnostic and name in CHANGING and len(result["images"]) != PERIOD:
                raise ValueError(f"{name}: incomplete linear route")
    result["identity"] = dict(expected, request=config, asset_sha256=digest(assets))
    result["setup_ms"] = {key: distribution([sample[key] for sample in setup]) for key in setup[0]}
    result["summary"] = summarize(runs)
    if name in CHANGING:
        result["poses"] = {
            pose: summarize([[r for r in run if r["phase"] == "changing" and r["pose"] == pose] for run in runs])["changing"]["gpu_ms"]["frame"]
            for pose in range(PERIOD)
        }
    return result


def write_summary(output, cases):
    with (output / "summary.csv").open("w", newline="", encoding="utf-8") as file:
        writer = csv.writer(file)
        writer.writerow(["fixture", "phase", "frames", "width", "height", "gpu_elapsed_median_ms",
                         "gpu_elapsed_p95_ms", "gpu_elapsed_p99_ms", "gpu_run_medians_sd_ms",
                         "gpu_covered_median_ms", "gpu_scene_median_ms", "cpu_frame_median_ms",
                         "cpu_prepare_median_ms", "cpu_record_median_ms", "cpu_submit_median_ms",
                         "cpu_sync_median_ms", "cpu_present_median_ms", "allocated_median_bytes", "lifetime_peak_bytes"])
        for name, result in cases.items():
            for phase, stats in result["summary"].items():
                if phase == "warmup":
                    continue
                gpu, cpu, memory = (stats[key] for key in ("gpu_ms", "cpu_ms", "memory_bytes"))
                writer.writerow([name, phase, stats["frames"], *result["size"],
                                 *(gpu["frame"][key] for key in ("p50", "p95", "p99", "run_median_stddev")),
                                 gpu["covered"]["p50"], gpu.get("scene", {}).get("p50"),
                                 *(cpu.get(key, {}).get("p50") for key in
                                   ("frame", "prepare", "record", "submit", "synchronize", "present")),
                                 memory["allocated"]["p50"], memory["peak_allocated"]["max"]])


def without_triangle_edges(path, size):
    # PFM starts at the triangle base. Exclude one pixel on each side of
    # the two sloping edges and keep both the interior and the background.
    width, height = size
    pixels = read_pfm(path, f"{width}x{height}")
    for y in range(height):
        x = int(width * (y + .5) / (2 * height))
        for column in (x, width - x - 1):
            begin = 3 * (y * width + max(0, column - 1))
            end = 3 * (y * width + min(width, column + 2))
            pixels[begin:end] = array("f", [0]) * (end - begin)
    return pixels


def check_equivalence(output, cases):
    for name in ("geometry", "geometry-depth", "geometry-split-depth", "geometry-degenerate-depth",
                 "point-visibility", "point-cluster", "directional-depth", "directional-cpu",
                 "directional-visibility", "directional-software", "point-software", "many-spread-raster", "many-overlap-raster"):
        if name not in cases or CONTROLS[name] not in cases:
            continue
        result, control = cases[name], cases[CONTROLS[name]]
        baseline = output / control["images"]["final"]["file"]
        candidate = output / result["images"]["final"]["file"]
        error = compare_linear(baseline, candidate, result["size"])
        result["control_error"] = error
        if name.endswith("-software") and not error["exact"]:
            # Ray edge ties can differ from rasterization. Keep the full error
            # and compare everything outside the silhouette tolerance.
            error = rgb_error(without_triangle_edges(baseline, result["size"]),
                              without_triangle_edges(candidate, result["size"]))
            result["interior_error"] = error
        # Identical surfaces can reconstruct slightly different interpolants.
        # Allow numerical differences but reject visible changes in energy.
        if error["linear_rgb_relative_rmse"] is None or error["linear_rgb_relative_rmse"] > 1e-4:
            raise ValueError(f"{name}: control radiance changed: {error}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True, help=argparse.SUPPRESS)
    parser.add_argument("--preset", required=True, help=argparse.SUPPRESS)
    parser.add_argument("--fixture", action="append", choices=CONTROLS, help="Repeat to select cases. Default: full suite.")
    parser.add_argument("--list", action="store_true", help="List fixture IDs, dimensions and controls.")
    parser.add_argument("--out", type=Path, default=ROOT / ".codex/temp/benchmarks")
    parser.add_argument("--compare", type=Path, help="Compare against a compatible render.json and its PFMs.")
    parser.add_argument("--size", type=image_size, default="640x360", help="16:9 raster and presentation dimensions.")
    parser.add_argument("--present", action="store_true", help="Present scene frames alongside the clear baseline.")
    parser.add_argument("--warmup", type=int, default=36, help="Discarded frames following cold and warm samples.")
    parser.add_argument("--frames", type=int, default=120, help="Measured frames per repeat, in multiples of 12.")
    parser.add_argument("--runs", type=int, default=3, help="Fresh process repeats, minimum two.")
    args = parser.parse_args()
    args.size = tuple(map(int, args.size.split("x")))
    width, height = args.size
    if width * 9 != height * 16 or not 256 <= width <= 8192:
        parser.error("Use a 16:9 raster resolution with a width of 256 through 8192.")
    if not 2 <= args.runs <= 100 or any(n % PERIOD or not PERIOD <= n <= 10000 for n in (args.warmup, args.frames)):
        parser.error("Use 2–100 runs and positive multiples of 12 through 10000 for warmup and frames.")
    configs = [request(args, name) for name in dict.fromkeys(args.fixture or CONTROLS)]
    if args.list:
        for config in configs:
            print(config["fixture"], f'{config["width"]}x{config["height"]}', "control", CONTROLS[config["fixture"]] or "-")
        return 0
    args.exe = args.exe.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="render-", dir=args.out.resolve()))
    import winreg
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"Hardware\Description\System\CentralProcessor\0") as processor:
        model = winreg.QueryValueEx(processor, "ProcessorNameString")[0].strip()
    report = {"schema": VERSION, "utc": datetime.now(timezone.utc).isoformat(), "preset": args.preset,
              "cpu": model, "cpu_id": platform.processor(), "logical_processors": os.cpu_count(), "os": platform.platform(),
              "status": "incomplete", "cases": {}, "warmup": args.warmup, "frames": args.frames, "runs": args.runs,
              "short_run": args.frames < 120 or args.runs < 3 or args.warmup < 36}
    destination = output / "render.json"
    print(f"Report: {destination}", flush=True)
    try:
        baseline = None
        if args.compare:
            baseline = json.loads(args.compare.read_text(encoding="utf-8"))
            if (baseline["status"] != "passed" or any(baseline[k] != report[k] for k in
                    ("schema", "cpu", "os", "logical_processors", "preset"))):
                raise ValueError("Incompatible baseline host, preset, schema or status")
            report["baseline"] = str(args.compare.resolve())
        build = build_fingerprint(args.exe, args.exe.parent / "assets")
        if not build["shader_sha256"]:
            raise ValueError("No staged shader identities")
        report.update(build=build, source=sources(args.exe))
        for config in configs:
            name = config["fixture"]
            print(f"Running {name}", flush=True)
            assets = report["source"]["assets"]
            if name in ("studio", "courtyard"):
                assets = dict(assets, pack=report["source"]["fixture_pack"])
            result = measure(args, output, config, assets)
            report["cases"][name] = result
            if baseline:
                result["change"] = compare_case(result, baseline["cases"][name], output, args.compare.parent)
            stats = result["summary"]["changing" if name in CHANGING else "steady"]["gpu_ms"]["frame"]
            print(f"  GPU ms  median {stats['p50']:.4f}  p95 {stats['p95']:.4f}  p99 {stats['p99']:.4f}  "
                  f"run median SD {stats['run_median_stddev']:.4f}", flush=True)
            destination.write_text(json.dumps(report, allow_nan=False), encoding="utf-8")
        check_equivalence(output, report["cases"])
        write_summary(output, report["cases"])
        if build != build_fingerprint(args.exe, args.exe.parent / "assets") or sources(args.exe) != report["source"]:
            raise ValueError("Source, executable or shaders changed during the benchmark")
        report["status"] = "passed"
    except (OSError, ValueError, TypeError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        report.update(status="failed", error=str(error))
        print(f"Renderer benchmark failed: {error}", file=sys.stderr)
    destination.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    return int(report["status"] != "passed")


if __name__ == "__main__":
    sys.exit(main())
