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
import shutil
import sqlite3
from contextlib import closing
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[2]


def snapshot(source, root, *, include_sources=True, pack_cache=None):
    root.mkdir()
    project = root / source.name
    with closing(sqlite3.connect(source.as_uri() + "?mode=ro", uri=True)) as db, \
            closing(sqlite3.connect(project)) as target:
        db.backup(target)
        scenes = dict(target.execute("select path, manifest from assets where path like '%.tscene' order by path"))
    if not scenes:
        raise ValueError(f"No scenes in {source}")
    for folder in (("Packs", "Content") if include_sources else ("Packs",)):
        if (source.parent / folder).exists():
            if folder == "Packs" and pack_cache is not None:
                # A private copy from a previous run can back several snapshots.
                # Never link writable project databases or source project packs.
                target_dir = root / folder
                target_dir.mkdir()
                for original in (source.parent / folder).iterdir():
                    cached = pack_cache / original.name
                    if (not re.fullmatch(r"[a-f0-9]{64}\.pack", original.name) or cached.is_symlink()
                            or cached.samefile(original) or original.stat().st_size != cached.stat().st_size):
                        raise ValueError(f"Invalid private pack cache entry {cached}")
                    (target_dir / original.name).hardlink_to(cached)
            else:
                shutil.copytree(source.parent / folder, root / folder)
    return project, scenes


def sha256(path):
    if path.suffix.lower() == ".tscene" and not path.is_file():
        for root in path.parents:
            if project := next(root.glob("*.tproject"), None):
                with closing(sqlite3.connect(project.as_uri() + "?mode=ro", uri=True)) as db:
                    row = db.execute("select manifest from assets where path=?", (path.relative_to(root).as_posix(),)).fetchone()
                    if row:
                        return row[0]
                break
        raise FileNotFoundError(path)
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def capture(exe, scene, directory, size, common_flags, extra_flags, timeout, *, route=None):
    directory.mkdir()
    report_path = directory / "capture.json"
    command = [str(exe), "--open", str(scene), "--capture-dir", str(directory),
               "--capture-report", str(report_path), "--size", size, *common_flags, *extra_flags]
    if route is not None:
        command.extend(["--camera-route", str(route)])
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
    try:
        report = json.loads(report_path.read_text(encoding="utf-8"))
        if report["schema_version"] != 1 or report["status"] != "success":
            raise ValueError("Expected a successful capture report with schema version 1.")
        if report["benchmark_sun"] != ("--benchmark-sun" in command):
            raise ValueError("Benchmark sun override differs from the capture request.")
        if report["resolution"] != list(map(int, size.split("x"))):
            raise ValueError(f"Expected a capture at {size}.")
        scene_report, = report["scenes"]
        if Path(scene_report["path"]).resolve() != scene.resolve():
            raise ValueError(f"Expected a report for {scene}.")
        if route is None:
            if report["timing_scope"] != "final_frame":
                raise ValueError("Expected final-frame timing.")
            captured, = scene_report["captures"]
        else:
            if report["timing_scope"] != "camera_route" or not scene_report["captures"]:
                raise ValueError("Expected per-pose timings for a camera route.")
            captured = scene_report["captures"][-1]
    except (OSError, KeyError, TypeError, ValueError) as error:
        raise RuntimeError(f"Invalid capture report {report_path}: {error}") from error
    record = {
        "build": report["build"], "command": command, "process_seconds": duration, "log": str(log), "capture_report": str(report_path),
        "providers": captured["providers"], "stages": captured["stages"], "artifacts": captured["artifacts"],
    }
    return record, scene_report, captured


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


def validate_product(frame, size, *, reference=False):
    extent = frame["upscaling"]
    if extent["render_size"] != size or extent["display_size"] != size or extent["provider"]:
        raise ValueError(f"Expected native rendering and output at {size}.")
    transport = frame["transport"]
    if (transport["reference_override"] != reference or transport["effective"] != ("path" if reference else "composable")
            or frame["frame_generation_inputs"]["effective"]):
        raise ValueError("Unexpected transport, reference override or frame generation.")
    if not frame["artifacts"]["linear"] or frame["linear_product"] != (
            "raw_path_radiance" if reference else "composited_scene_radiance"):
        raise ValueError("Expected the requested linear radiance product.")
    effective = frame["effective_settings"]
    if reference:
        if (frame["path_denoising"] or effective["reconstruction_enabled"] or not frame["path_sequence"]
                or set(frame["fallback_reasons"]) - {"reference_sampling"} or frame["denied_resources"]
                or effective["primary_visibility"] != "software_ray" or not frame["stages"]["reference"]["executed"]):
            raise ValueError("Path Reference must use complete raw path integration.")
    elif effective["primary_visibility"] != "raster" or not frame["stages"]["lighting"]["executed"]:
        raise ValueError("Expected raster primary visibility and active lighting.")


def validate_stage_timings(stages):
    for name, stage in stages.items():
        ms = stage["milliseconds"]
        if (any(type(stage.get(key)) is not bool for key in ("required", "executed", "cached"))
                or stage["required"] != (stage["executed"] or stage["cached"]) or (stage["executed"] and stage["cached"])
                or (ms is not None) != stage["executed"]
                or (ms is not None and (type(ms) not in (int, float) or not math.isfinite(ms) or ms < 0))):
            raise ValueError(f"Invalid GPU stage timing or execution state for {name}.")


def raster_capture(exe, scene, directory, size, common_flags, technique, culling, timeout):
    flags = ["--technique", technique, "--output", "lighting", "--linear"]
    if not culling:
        flags.append("--no-gpu-culling")
    record, scene_report, captured = capture(exe, scene, directory, size, common_flags, flags, timeout)
    if captured["output"] != "lighting" or captured["technique"] != technique or not captured["artifacts"]["linear"]:
        raise RuntimeError(f"Expected a linear {technique} lighting capture. See {record['capture_report']}")
    validate_product(captured, list(map(int, size.split("x"))))
    stages = captured["stages"]
    validate_stage_timings(stages)
    timings = {"AO" if name == "ao" else name: stage["milliseconds"] for name, stage in stages.items()}
    # This is a stage sum, never an elapsed frame interval.
    total = sum(stage["milliseconds"] for stage in stages.values() if stage["executed"])
    if total <= 0:
        raise ValueError("GPU stage timings did not resolve the raster workload.")
    pfm = Path(captured["artifacts"]["linear"])
    memory = scene_report["local_memory"]
    mib = 1024**2
    record.update({
        "pfm": str(pfm), "pfm_sha256": sha256(pfm),
        "gpu_stage_ms": timings, "gpu_stage_total_ms": total,
        "camera": captured["camera"], "effective_settings": captured["effective_settings"],
        "fallback_reasons": captured["fallback_reasons"], "denied_resources": captured["denied_resources"],
        "resident_meshes": scene_report["resident_meshes"], "entities": scene_report["entities"],
        "post_upload_local_memory_mib": memory["usage_bytes"] / mib if memory is not None else None,
        "local_memory_budget_mib": memory["budget_bytes"] / mib if memory is not None else None,
    })
    return record


def cornell_benchmark(args, exe, scene, output, flags):
    print(f"{scene.stem} at {args.cornell_size} with a {args.reference_samples} spp reference", flush=True)
    candidates = {}
    captures = {}
    samples = args.reference_samples
    reference_flags = ["--path-samples", str(samples)]
    if args.reference_bounces is not None:
        reference_flags.extend(["--path-bounces", str(args.reference_bounces)])
    for name in ("reference", "reference_repeat"):
        directory = output / f"cornell-{name}"
        record, _, captured = capture(exe, scene, directory, args.cornell_size, flags, reference_flags, args.timeout)
        if (captured["output"] != "path-reference" or captured["requested_samples_per_pixel"] != samples or
                captured["samples_per_pixel"] != samples or not captured["artifacts"]["linear"]):
            raise RuntimeError(f"Unexpected path reference capture. See {record['capture_report']}")
        validate_product(captured, list(map(int, args.cornell_size.split("x"))), reference=True)
        bounces = captured["reference_bounces"]
        if args.reference_bounces is not None and bounces != args.reference_bounces:
            raise RuntimeError(f"Unexpected Path Reference bounce limit. See {record['capture_report']}")
        pfm = Path(captured["artifacts"]["linear"])
        captures[name] = {**record, "samples_per_pixel": samples, "reference_bounces": bounces,
                          "camera": captured["camera"], "path_sequence": captured["path_sequence"],
                          "effective_settings": captured["effective_settings"],
                          "pfm": str(pfm), "pfm_sha256": sha256(pfm)}
    raster = raster_capture(exe, scene, output / "cornell-raster", args.cornell_size,
                            flags, "ray", True, args.timeout)
    captures["raster"] = raster
    for field in ("camera", "path_sequence", "effective_settings", "reference_bounces"):
        if captures["reference"][field] != captures["reference_repeat"][field]:
            raise ValueError(f"Path Reference replay changed {field}.")
    if captures["reference"]["camera"] != raster["camera"]:
        raise ValueError("Raster camera does not match Path Reference.")
    visibility = raster["providers"]["visibility"]
    if visibility["fallback"] is not None:
        print(f"  Shadow provider fell back to {visibility['effective']} ({visibility['fallback']})", flush=True)
    reference = read_pfm(Path(captures["reference"]["pfm"]), args.cornell_size)
    if not any(reference):
        raise ValueError("Black reference provides no Cornell lighting evidence.")
    for name in ("reference_repeat", "raster"):
        candidates[name] = rgb_error(reference, read_pfm(Path(captures[name]["pfm"]), args.cornell_size))
    same_reference = captures["reference"]["pfm_sha256"] == captures["reference_repeat"]["pfm_sha256"]
    print(f"  Reference replay {'matched byte for byte' if same_reference else 'differed'}", flush=True)
    print(f"  Raster-to-reference linear RGB RMSE {candidates['raster']['linear_rgb_rmse']:.6g}", flush=True)
    return {"scene": str(scene), "scene_sha256": sha256(scene), "resolution": args.cornell_size,
            "reference_exact_replay": same_reference, "captures": captures, "linear_errors": candidates}


def timing_summary(values):
    if None in values:
        return None
    return {"median": statistics.median(values), "min": min(values), "max": max(values)}


def culling_summary(records):
    stages = [record["gpu_stage_ms"] for record in records]
    stage_summaries = {name: timing_summary([trial[name] for trial in stages]) for name in stages[0]}
    return {
        "gpu_stage_total_ms": timing_summary([record["gpu_stage_total_ms"] for record in records]),
        "process_seconds": timing_summary([record["process_seconds"] for record in records]),
        "median_stage_ms": {name: summary["median"] if summary else None for name, summary in stage_summaries.items()},
    }


def scale_benchmark(args, exe, scene, output, flags):
    print(f"{scene.name} at {args.scale_size} with {args.trials} paired culling trials", flush=True)
    pairs = []
    checked_pfms = {}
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
                checked_pfms[pfm_hash] = any(read_pfm(Path(pair[mode]["pfm"]), args.scale_size))
        pairs.append({"warmup": warmup, "order": order, "captures": pair,
                      "exact_pfm_match": pair["on"]["pfm_sha256"] == pair["off"]["pfm_sha256"]})
    trials = [pair for pair in pairs if not pair["warmup"]]
    summaries = {mode: culling_summary([pair["captures"][mode] for pair in trials]) for mode in ("on", "off")}
    captures = [record for pair in trials for record in pair["captures"].values()]
    exact = len({record["pfm_sha256"] for record in captures}) == 1
    culling_on_observed = all(pair["captures"]["on"]["stages"]["culling"]["executed"] for pair in trials)
    culling_off_observed = all(not pair["captures"]["off"]["stages"]["culling"]["executed"] for pair in trials)
    controls = {"gpu_frustum_culling", "gpu_shadow_culling", "gpu_occlusion_culling", "depth_prediction", "wave_culling"}
    def fixed_settings(record):
        return {key: value for key, value in record["effective_settings"].items() if key not in controls}

    matched = all(record["camera"] == captures[0]["camera"] and not record["fallback_reasons"]
                  and not record["denied_resources"] and fixed_settings(record) == fixed_settings(captures[0]) for record in captures)
    nonblack = all(checked_pfms[record["pfm_sha256"]] for record in captures)
    culling_policy = all(record["effective_settings"]["gpu_frustum_culling"] == (mode == "on")
                         for pair in trials for mode, record in pair["captures"].items())
    qualified = exact and nonblack and culling_on_observed and culling_off_observed and matched and culling_policy and not args.validate
    ratio = None
    if qualified:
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
        "culling_off_observed": culling_off_observed, "matched_controls": matched, "nonblack": nonblack,
        "culling_policy_observed": culling_policy, "qualified": qualified, "pairs": pairs,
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
    parser.add_argument("--exe", type=Path, default=ROOT / "cmake-build-clang-release" / "TajsEngine.exe",
                        help="Staged or installed TajsEngine.exe")
    parser.add_argument("--out", type=Path, default=ROOT / ".codex" / "temp" / "benchmarks",
                        help="Parent directory for uniquely named runs")
    parser.add_argument("--validate", action="store_true", help="Enable D3D12 validation for correctness runs")
    parser.add_argument("--reference-level", type=Path,
                        default=ROOT / "cmake-build-clang-development" / "tests" / "rendering" / "Content" / "Levels" / "Cornell.tscene",
                        help="Level for the raster and Path Reference comparison")
    parser.add_argument("--cornell-size", type=image_size, default="192x108")
    parser.add_argument("--reference-samples", type=int, default=64)
    parser.add_argument("--reference-bounces", type=int, choices=range(1, 9),
                        help="Use an explicit Path Reference bounce limit. The default uses project settings.")
    parser.add_argument("--scale-scene", type=Path, help="Optional larger .tscene, .gltf, or .glb")
    parser.add_argument("--scale-size", type=image_size, default="640x360")
    parser.add_argument("--trials", type=int, default=3, help="Measured culling pairs")
    parser.add_argument("--warmups", type=int, default=1, help="Discarded whole-process culling pairs")
    parser.add_argument("--timeout", type=int, default=600, help="Seconds allowed per capture process")
    args = parser.parse_args()
    if not 1 <= args.reference_samples <= 4096 or args.trials < 1 or args.warmups < 0 or args.timeout < 1:
        parser.error("Use 1–4096 reference samples, at least one trial, nonnegative warmups, and a positive timeout.")
    exe = args.exe.resolve()
    assets = exe.parent / "assets"
    cornell = args.reference_level.resolve()
    if not exe.is_file() or not assets.is_dir():
        parser.error("Set --exe to a built or installed TajsEngine executable with its runtime assets beside it.")
    if cornell.suffix.lower() != ".tscene":
        parser.error("--reference-level must be an existing .tscene file.")
    scale = args.scale_scene.resolve() if args.scale_scene else None
    if scale and (scale.suffix.lower() not in (".tscene", ".gltf", ".glb")):
        parser.error("--scale-scene must be an existing .tscene, .gltf, or .glb file.")
    flags = ["--validate"] if args.validate else []
    args.out.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="lab-hardware-", dir=args.out.resolve()))
    build = build_fingerprint(exe, assets)
    scenes = {scene: sha256(scene) for scene in [cornell, scale] if scene is not None}
    report = {
        "schema_version": 2, "utc": datetime.now(timezone.utc).isoformat(), "backend": "hardware",
        "d3d12_validation": args.validate, "executable": str(exe), **build,
        "timing_scope": "Fresh process per capture. GPU intervals are for the final frame and exclude initialization and readback.",
        "warmup_pairs": args.warmups if scale else 0, "measured_pairs": args.trials if scale else 0,
    }
    try:
        report["cornell"] = cornell_benchmark(args, exe, cornell, output, flags)
        if scale:
            report["scale"] = scale_benchmark(args, exe, scale, output, flags)
        if not report["cornell"]["reference_exact_replay"]:
            raise RuntimeError("Cornell Path Reference replay diverged.")
        if scale and not report["scale"]["all_trial_pfms_equal"]:
            raise RuntimeError("Culling changed the rendered image.")
        if scale and not args.validate and not report["scale"]["qualified"]:
            raise RuntimeError("Culling timings failed qualification.")
        if build != build_fingerprint(exe, assets) or any(sha256(path) != digest for path, digest in scenes.items()):
            raise RuntimeError("The executable, shaders, or a scene entry file changed during the run. Repeat the run with fixed inputs.")
    except (OSError, RuntimeError, ValueError, KeyError, TypeError) as error:
        report["error"] = str(error)
        print(f"Lab benchmark: {error}", file=sys.stderr)
    destination = output / "lab.json"
    destination.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(f"Report: {destination}", flush=True)
    return 1 if "error" in report else 0


if __name__ == "__main__":
    sys.exit(main())
