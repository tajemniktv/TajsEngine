"""Run the native TajsEngine Lab's accuracy and culling benchmarks."""

import argparse
from array import array
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[2]
SAMPLE_COUNT = re.compile(r"\| (\d+) samples/pixel\s*$", re.MULTILINE)
GPU_TIMINGS = re.compile(r"\| GPU ms: ([^\r\n]+)")
RESIDENCY = re.compile(
    r"\| (\d+) resident meshes, (\d+) entities"
    r"(?:, local memory (\d+(?:\.\d+)?)/(\d+(?:\.\d+)?) MiB)?"
)


def sha256(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def capture(exe, scene, directory, size, common_flags, extra_flags, timeout):
    directory.mkdir()
    command = [str(exe), "--scene", str(scene), "--capture-dir", str(directory),
               "--size", size, *common_flags, *extra_flags]
    log = directory / "capture.log"
    started = time.perf_counter()
    try:
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=timeout, check=False)
    except subprocess.TimeoutExpired as error:
        log.write_bytes(error.stdout or b"")
        raise RuntimeError(f"Capture exceeded {timeout}s. See {log}") from error
    duration = time.perf_counter() - started
    log.write_bytes(result.stdout)
    if result.returncode != 0:
        raise RuntimeError(f"TajsEngine exited with code {result.returncode}. See {log}")
    return {"command": command, "process_seconds": duration, "log": str(log)}, result.stdout.decode(
        "utf-8", errors="replace"
    )


def read_pfm(path, size):
    width, height = map(int, size.split("x"))
    rgb = array("f")
    with path.open("rb") as source:
        if (source.readline().strip() != b"PF" or source.readline().split() !=
                [str(width).encode(), str(height).encode()] or source.readline().strip() != b"-1.0"):
            raise RuntimeError(f"Expected a {size} little-endian RGB PFM from TajsEngine: {path}")
        try:
            rgb.fromfile(source, width * height * 3)
        except EOFError as error:
            raise RuntimeError(f"Incomplete PFM pixels: {path}") from error
        if source.read(1):
            raise RuntimeError(f"Unexpected trailing PFM bytes: {path}")
    if sys.byteorder != "little":
        rgb.byteswap()
    if any(not math.isfinite(value) or value < 0 for value in rgb):
        raise RuntimeError(f"Expected finite, nonnegative scene-linear RGB: {path}")
    return rgb


def rgb_error(reference, candidate):
    squared = absolute = maximum = energy = 0.0
    for expected, actual in zip(reference, candidate, strict=True):
        error = abs(actual - expected)
        absolute += error
        squared += error * error
        maximum = max(maximum, error)
        energy += expected * expected
    return {
        "linear_rgb_mae": absolute / len(reference),
        "linear_rgb_rmse": math.sqrt(squared / len(reference)),
        "linear_rgb_max_abs_error": maximum,
        "linear_rgb_relative_rmse": math.sqrt(squared / energy) if energy > 0 else None,
    }


def raster_capture(exe, scene, directory, size, common_flags, technique, culling, timeout):
    flags = ["--technique", technique, "--output", "lighting", "--linear", "--timings"]
    if not culling:
        flags.append("--no-gpu-culling")
    record, output = capture(exe, scene, directory, size, common_flags, flags, timeout)
    timing_lines = GPU_TIMINGS.findall(output)
    residency = RESIDENCY.search(output)
    if len(timing_lines) != 1 or not residency:
        raise RuntimeError(f"Expected timings and residency for one lighting capture. See {record['log']}")
    timings = {}
    for item in timing_lines[0].split(","):
        name, value = item.strip().rsplit(None, 1)
        if name in timings:
            raise RuntimeError(f"Duplicate GPU stage timing. See {record['log']}")
        timings[name] = float(value)
    if not {"culling", "lighting", "preview"} <= timings.keys() or any(
            not math.isfinite(value) or value < 0 for value in timings.values()):
        raise RuntimeError(f"Invalid GPU stage timings. See {record['log']}")
    pfm = directory / f"{scene.stem}-{technique}-lighting.pfm"
    record.update({
        "pfm": str(pfm), "pfm_sha256": sha256(pfm),
        "gpu_stage_ms": timings, "gpu_stage_total_ms": sum(timings.values()),
        "resident_meshes": int(residency[1]), "entities": int(residency[2]),
        "post_upload_local_memory_mib": float(residency[3]) if residency[3] else None,
        "local_memory_budget_mib": float(residency[4]) if residency[4] else None,
    })
    return record


def cornell_benchmark(args, exe, scene, output, flags):
    print(f"Cornell at {args.cornell_size} with a {args.reference_samples} spp reference", flush=True)
    candidates = {}
    captures = {}
    samples = args.reference_samples
    for name in ("reference", "reference_repeat"):
        directory = output / f"cornell-{name}"
        record, log = capture(exe, scene, directory, args.cornell_size, flags,
                              ["--path-samples", str(samples)], args.timeout)
        if SAMPLE_COUNT.findall(log) != [str(samples)]:
            raise RuntimeError(f"Unexpected reference sample count. See {record['log']}")
        pfm = directory / f"{scene.stem}-path-reference.pfm"
        captures[name] = {**record, "samples_per_pixel": samples, "pfm": str(pfm), "pfm_sha256": sha256(pfm)}
    raster = raster_capture(exe, scene, output / "cornell-raster", args.cornell_size,
                            flags, "ray", True, args.timeout)
    captures["raster"] = raster
    reference = read_pfm(Path(captures["reference"]["pfm"]), args.cornell_size)
    for name in ("reference_repeat", "raster"):
        candidates[name] = rgb_error(reference, read_pfm(Path(captures[name]["pfm"]), args.cornell_size))
    same_reference = captures["reference"]["pfm_sha256"] == captures["reference_repeat"]["pfm_sha256"]
    print(f"  Reference replay {'matched byte for byte' if same_reference else 'differed'}", flush=True)
    print(f"  Raster-to-reference linear RGB RMSE {candidates['raster']['linear_rgb_rmse']:.6g}", flush=True)
    return {"scene": str(scene), "scene_sha256": sha256(scene), "resolution": args.cornell_size,
            "reference_exact_replay": same_reference, "captures": captures, "linear_errors": candidates}


def timing_summary(records, key):
    values = [record[key] for record in records]
    return {"median": statistics.median(values), "min": min(values), "max": max(values)}


def culling_summary(records):
    return {
        "gpu_stage_total_ms": timing_summary(records, "gpu_stage_total_ms"),
        "process_seconds": timing_summary(records, "process_seconds"),
        "median_stage_ms": {
            stage: statistics.median(record["gpu_stage_ms"][stage] for record in records)
            for stage in records[0]["gpu_stage_ms"]
        },
    }


def scale_benchmark(args, exe, scene, output, flags):
    print(f"{scene.name} at {args.scale_size} with {args.trials} paired culling trials", flush=True)
    pairs = []
    checked_pfms = set()
    for index in range(args.warmups + args.trials):
        warmup = index < args.warmups
        tag = f"warmup-{index + 1}" if warmup else f"trial-{index + 1 - args.warmups}"
        order = ("on", "off") if index % 2 == 0 else ("off", "on")
        pair = {}
        print(f"  {tag}, culling {' then '.join(order)}", flush=True)
        for mode in order:
            directory = output / f"scale-{tag}-{mode}"
            pair[mode] = raster_capture(exe, scene, directory, args.scale_size,
                                        flags, "hard", mode == "on", args.timeout)
            pfm_hash = pair[mode]["pfm_sha256"]
            if pfm_hash not in checked_pfms:
                read_pfm(Path(pair[mode]["pfm"]), args.scale_size)
                checked_pfms.add(pfm_hash)
        pairs.append({"warmup": warmup, "order": order, "captures": pair,
                      "exact_pfm_match": pair["on"]["pfm_sha256"] == pair["off"]["pfm_sha256"]})
    trials = [pair for pair in pairs if not pair["warmup"]]
    summaries = {mode: culling_summary([pair["captures"][mode] for pair in trials]) for mode in ("on", "off")}
    captures = [record for pair in trials for record in pair["captures"].values()]
    exact = len({record["pfm_sha256"] for record in captures}) == 1
    culling_on_observed = all(pair["captures"]["on"]["gpu_stage_ms"]["culling"] > 0 for pair in trials)
    culling_off_observed = all(pair["captures"]["off"]["gpu_stage_ms"]["culling"] == 0 for pair in trials)
    qualified = exact and culling_on_observed and culling_off_observed
    ratio = None
    if qualified and summaries["on"]["gpu_stage_total_ms"]["median"] > 0:
        ratio = statistics.median(
            pair["captures"]["off"]["gpu_stage_total_ms"] / pair["captures"]["on"]["gpu_stage_total_ms"]
            for pair in trials
        )
    print(f"  Raw lighting {'matched across trials' if exact else 'differed between trials'}", flush=True)
    if ratio is not None:
        print(f"  Median paired GPU stage-time ratio (off/on) {ratio:.3f}", flush=True)
    else:
        print("  GPU ratio unqualified. Inspect capture equality and culling timings.", flush=True)
    return {
        "scene": str(scene), "scene_sha256": sha256(scene), "resolution": args.scale_size,
        "all_trial_pfms_equal": exact, "culling_on_observed": culling_on_observed,
        "culling_off_observed": culling_off_observed, "qualified": qualified, "pairs": pairs,
        "summary": summaries, "median_paired_gpu_time_ratio_off_over_on": ratio,
    }


def image_size(value):
    if not re.fullmatch(r"[1-9][0-9]*x[1-9][0-9]*", value) or max(map(int, value.split("x"))) > 16384:
        raise argparse.ArgumentTypeError("Use WIDTHxHEIGHT with dimensions from 1 to 16384.")
    return value


def build_fingerprint(exe, assets):
    return {
        "executable_sha256": sha256(exe),
        "shader_sha256": {path.name: sha256(path) for path in sorted(assets.glob("*.dxil"))},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "cmake-build-release" / "TajsEngine.exe",
                        help="Staged or installed TajsEngine.exe")
    parser.add_argument("--out", type=Path, default=ROOT / ".codex" / "temp" / "benchmarks",
                        help="Parent directory for uniquely named runs")
    parser.add_argument("--backend", choices=("hardware", "warp"), default="hardware")
    parser.add_argument("--validate", action="store_true", help="Enable D3D12 validation for correctness runs")
    parser.add_argument("--cornell-size", type=image_size, default="192x108")
    parser.add_argument("--reference-samples", type=int, default=64)
    parser.add_argument("--scale-scene", type=Path, help="Optional larger .gltf, .glb, or .scene")
    parser.add_argument("--scale-size", type=image_size, default="640x360")
    parser.add_argument("--trials", type=int, default=3, help="Measured culling pairs")
    parser.add_argument("--warmups", type=int, default=1, help="Discarded whole-process culling pairs")
    parser.add_argument("--timeout", type=int, default=600, help="Seconds allowed per capture process")
    args = parser.parse_args()
    if not 1 <= args.reference_samples <= 4096 or args.trials < 1 or args.warmups < 0 or args.timeout < 1:
        parser.error("Use 1–4096 reference samples, at least one trial, nonnegative warmups, and a positive timeout.")
    exe = args.exe.resolve()
    assets = exe.parent / "assets"
    cornell = assets / "cornell.scene"
    if not exe.is_file() or not cornell.is_file():
        parser.error("Set --exe to a built or installed editor with assets/cornell.scene beside it.")
    scale = args.scale_scene.resolve() if args.scale_scene else None
    if scale and (not scale.is_file() or scale.suffix.lower() not in (".gltf", ".glb", ".scene")):
        parser.error("--scale-scene must be an existing .gltf, .glb, or .scene file.")
    flags = ["--warp"] if args.backend == "warp" else []
    if args.validate:
        flags.append("--validate")
    args.out.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix=f"lab-{args.backend}-", dir=args.out.resolve()))
    build = build_fingerprint(exe, assets)
    scenes = {scene: sha256(scene) for scene in [cornell, scale] if scene is not None}
    report = {
        "schema_version": 1, "utc": datetime.now(timezone.utc).isoformat(), "backend": args.backend,
        "d3d12_validation": args.validate, "executable": str(exe), **build,
        "timing_scope": "Fresh process per capture. GPU intervals are for the final frame and exclude initialization and readback.",
        "warmup_pairs": args.warmups if scale else 0, "measured_pairs": args.trials if scale else 0,
    }
    try:
        report["cornell"] = cornell_benchmark(args, exe, cornell, output, flags)
        if scale:
            report["scale"] = scale_benchmark(args, exe, scale, output, flags)
        if build != build_fingerprint(exe, assets) or any(sha256(path) != digest for path, digest in scenes.items()):
            raise RuntimeError("The executable, shaders, or a scene entry file changed during the run. Repeat the run with fixed inputs.")
    except (OSError, RuntimeError, ValueError) as error:
        report["error"] = str(error)
        print(f"Lab benchmark: {error}", file=sys.stderr)
    destination = output / "lab.json"
    destination.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(f"Report: {destination}", flush=True)
    return 1 if "error" in report else 0


if __name__ == "__main__":
    sys.exit(main())
