"""Measure all project scenes using native static camera routes and direct lighting only."""

import argparse
import math
import json
import platform
from pathlib import Path
import subprocess
import tempfile
import time

from lab import ROOT, build_fingerprint, read_pfm, sha256, snapshot
from motion import summarize, verify_route_products


SIZE = [1920, 1080]
SETTINGS = dict(primary_visibility="raster", opaque_shading="visibility_buffer",
                lighting_transport="composable", surface_emission=True, direct_diffuse=True,
                direct_specular=True, shadows_enabled=True, shadow_updates="custom",
                shadow_update_budget=0, directional_shadow_pages=False, ao_enabled=False,
                diffuse_indirect_enabled=False, specular_indirect_enabled=False,
                environment_lighting=False, visible_background=False, transmission=False,
                participating_media=False, reconstruction_enabled=False, frame_generation=False,
                eye_adaptation=False, exposure_ev=0, geometry_detail="custom",
                static_mesh_lod_enabled=False, terrain_cell_proxies=False,
                mesh_paging_enabled=False, mip_streaming_enabled=False)


def configure(exe, project, settings):
    command = [exe, "--project", project, "--set-diagnostics-setting", "ray_counters", "false",
               "--set-diagnostics-setting", "submission_counters", "false",
               "--set-diagnostics-setting", "detailed_gpu", "false"]
    for key, value in settings.items():
        command.extend(["--set-render-setting", key, str(value).lower()])
    subprocess.run(command, check=True)


def validate_stationary_route(frames, expected):
    if not frames or len(frames) != expected:
        raise ValueError(f"Expected {expected} stationary frames.")
    verify_route_products(frames)
    for index, frame in enumerate(frames):
        sample = frame["route_sample"]
        if frame["camera"] != frames[0]["camera"]:
            raise ValueError(f"Stationary camera changed at frame {index}.")
        if type(sample["gpu_ms"]) not in (int, float) or not math.isfinite(sample["gpu_ms"]) or sample["gpu_ms"] <= 0:
            raise ValueError(f"Unresolved frame timing at {index}.")
        if frame["transport"]["effective"] != "composable":
            raise ValueError(f"Unexpected transport at frame {index}.")


def measure(report, args, settings):
    frames = report["captures"]
    validate_stationary_route(frames, args.warmup + args.frames)
    camera = frames[0]["camera"]
    pose = [*camera["position_m"], camera["yaw_rad"], camera["pitch_rad"]]
    result = summarize(frames, [pose] * (args.warmup + args.frames), args.warmup, args.technique)
    issues = set()
    for frame in frames:
        sizes = frame["upscaling"]
        if sizes["render_size"] != SIZE or sizes["display_size"] != SIZE or sizes["provider"]:
            issues.add("non-native resolution")
        sample = frame["route_sample"]
        if frame["denied_resources"]:
            issues.add("denied resources")
        if (sample["detailed_gpu"] or sample["ray_instrumented"] or sample["geometry_intervals"] or frame["capabilities"]["ray_counters"]
                or any(stage["gpu_commands"] is not None for stage in sample["geometry_submissions"].values())):
            issues.add("instrumented")
        for key, expected in settings.items():
            value = frame["effective_settings"].get(key)
            if value != expected:
                issues.add(f"{key}={value}")
        issues.update(frame["fallback_reasons"])
    memory = report["local_memory"]
    committed = report["gpu_committed_resources"]
    if committed["total"]["peak_allocated_bytes"] > memory["budget_bytes"]:
        issues.add("peak tracked allocation exceeded final budget")
    if memory["sampled_peak_usage_bytes"] > memory["budget_bytes"]:
        issues.add("sampled local memory exceeded final budget")
    if committed["optional_growth"]["reductions"] or committed["optional_growth"]["denials"]:
        issues.add("optional resource admission changed")
    # A perfectly black direct-only image may be correct for an unlit scene.
    # Keep it in the inventory, but do not treat it as visible lighting coverage.
    image = Path(frames[-1]["artifacts"]["linear"])
    if not any(read_pfm(image, f"{SIZE[0]}x{SIZE[1]}")):
        issues.add("black direct-only image")
    result["gpu_detail_frames"] = sum(
        frame["effective_settings"]["gpu_geometry"] and
        any(frame["route_sample"]["geometry_sections"][key] for key in ("paged", "dense"))
        for frame in frames[args.warmup:])
    result.update(camera=camera, local_memory=memory, allocations=committed["total"],
                  first_frame=frames[0]["route_sample"], resident_meshes=report["resident_meshes"],
                  shadow_work=frames[-1]["shadow_work"], quality_issues=sorted(issues),
                  linear_sha256=sha256(image))
    return result


def check_device_failure(log):
    text = log.read_bytes().lower()
    if any(token in text for token in (b"graphics device removed", b"0x887a0005", b"0x887a0006", b"0x887a0007")):
        raise RuntimeError(f"GPU device failure, stopping survey before retry. See {log}")


def capture(args, project, directory, settings, scenes, scene=None):
    directory.mkdir()
    path = directory / "capture.json"
    command = [args.exe, "--open", project.parent / scene if scene else project,
               "--capture-dir", directory, "--capture-report", path, "--size", "1920x1080",
               "--camera-route", args.out / "route.json", "--output", "lighting",
               "--technique", args.technique, "--linear"]
    if args.benchmark_sun:
        command.append("--benchmark-sun")
    if scene is None:
        command.append("--all-scenes")
    log_path = directory / "capture.log"
    try:
        with log_path.open("wb") as log:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=args.timeout)
    except subprocess.SubprocessError:
        check_device_failure(log_path)
        raise
    report = json.loads(path.read_text(encoding="utf-8"))
    if (report.get("benchmark_sun", False) != args.benchmark_sun or report["schema_version"] != 1 or report["status"] != "success"
            or report["resolution"] != SIZE or report["timing_scope"] != "camera_route"):
        raise ValueError(f"Invalid report {path}")
    results = {}
    for item in report["scenes"]:
        name = Path(item["path"]).relative_to(project.parent).as_posix()
        try:
            results[name] = measure(item, args, settings)
        except (ValueError, KeyError, TypeError, OSError, RuntimeError) as exc:
            results[name] = {"error": str(exc)}
    if results.keys() != ({scene} if scene else scenes.keys()) or len(report["scenes"]) != len(results):
        raise ValueError(f"Scene inventory mismatch in {path}")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, default=ROOT / "projects/Lab/Lab.tproject")
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--technique", choices=("hard", "filtered"), default="hard")
    parser.add_argument("--geometry-policy", choices=("source", "gpu"), default="source",
                        help="Use exact source geometry or GPU detail at 0.5 pixels with a 32 MiB page budget.")
    parser.add_argument("--benchmark-sun", action="store_true", help="Replace analytic lights with one fixed shadow-casting sun.")
    parser.add_argument("--compare", type=Path, help="Prior lab.json from the same project, rig and sampling configuration.")
    parser.add_argument("--runs", type=int, default=2)
    parser.add_argument("--warmup", type=int, default=12)
    parser.add_argument("--frames", type=int, default=36)
    parser.add_argument("--timeout", type=int, default=1200)
    args = parser.parse_args()
    if args.warmup < 1 or args.frames < 1 or args.warmup + args.frames > 4096 or args.runs < 2:
        parser.error("Use positive warmup and measured counts totaling at most 4096, and at least two runs.")
    args.exe = args.exe.resolve(strict=True)
    args.out = args.out.resolve()
    source = args.project.resolve(strict=True)
    if args.out.is_relative_to(source.parent):
        parser.error("Output must be outside the project.")
    args.out.mkdir(parents=True)
    with tempfile.TemporaryDirectory(dir=args.out) as scratch:
        project, scenes = snapshot(source, Path(scratch) / "project", include_sources=False)
        return survey(args, project, scenes)


def survey_settings(technique, policy):
    gpu = policy == "gpu"
    settings = dict(SETTINGS, shadow_method=technique, gpu_geometry=gpu,
                    mesh_cluster_culling=True, gpu_frustum_culling=True)
    if gpu:
        settings.update(static_mesh_lod_enabled=True, static_mesh_lod_error_pixels=0.5,
                        mesh_paging_enabled=True, mesh_page_budget_kib=32768)
    return settings


def survey(args, project, scenes):
    settings = survey_settings(args.technique, args.geometry_policy)
    configure(args.exe, project, settings)
    (args.out / "route.json").write_text(json.dumps([None] * (args.warmup + args.frames)), encoding="utf-8")
    outputs = []
    summary = dict(commit=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                   os=platform.platform(), benchmark_sun=args.benchmark_sun, build=build_fingerprint(args.exe, args.exe.parent / "assets"), scenes=scenes,
                   project_sha256=sha256(project), settings=settings, size=SIZE, warmup=args.warmup,
                   frames=args.frames, runs=outputs)
    if not summary["build"]["shader_sha256"]:
        raise ValueError("No staged shader identities")
    baseline = None
    if args.compare:
        baseline = json.loads(args.compare.read_text(encoding="utf-8"))
        for key in ("os", "project_sha256", "scenes", "settings", "size", "warmup", "frames", "benchmark_sun"):
            if baseline.get(key, False) != summary[key]:
                raise ValueError(f"Unmatched Lab comparison: {key}")
        if not baseline["valid"] or len(baseline["runs"]) != args.runs or baseline["changed_images"]:
            raise ValueError("Unstable Lab baseline or mismatched repeats")
        summary["baseline"] = str(args.compare.resolve())
    print(f"Measuring {len(scenes)} scenes at native 1920x1080", flush=True)
    failed = False
    for run in range(args.runs):
        started = time.monotonic()
        entry = {"run": run + 1}
        try:
            results = capture(args, project, args.out / f"run-{run}", settings, scenes)
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            print(f"Batch failed, retrying individual scenes: {exc}", flush=True)
            entry["batch_error"] = str(exc)
            failed = True
            results = {}
            for i, scene in enumerate(scenes):
                try:
                    results.update(capture(args, project, args.out / f"run-{run}-{i}", settings, scenes, scene))
                except (OSError, ValueError, subprocess.SubprocessError) as error:
                    results[scene] = {"error": str(error)}
        failed |= any("error" in result for result in results.values())
        if outputs:
            for name, result in results.items():
                first = outputs[0]["results"][name]
                if "error" in result or "error" in first:
                    continue
                mismatch = [key for key in ("camera", "adapter_luid") if first[key] != result[key]]
                if mismatch:
                    result["error"] = f"Unmatched repeat: {mismatch}"
                    failed = True
        if baseline:
            previous = baseline["runs"][run]["results"]
            comparisons = {}
            for name, result in results.items():
                reference = previous[name]
                if "error" in result or "error" in reference:
                    failed = True
                    continue
                mismatch = [k for k in ("camera", "adapter_luid", "quality_issues", "linear_sha256")
                            if result[k] != reference[k]]
                comparisons[name] = dict(mismatch=mismatch, gpu_delta_ms={
                    key: result["gpu_ms"][key] - reference["gpu_ms"][key] for key in ("p50", "p95", "p99")})
                failed |= bool(mismatch)
            entry["comparison"] = comparisons
        entry.update(results=results, seconds=time.monotonic() - started)
        outputs.append(entry)
        summary["changed_images"] = [s for s in scenes if len({
            r["results"][s].get("linear_sha256") for r in outputs}) > 1]
        # A complete survey may contain deliberately dark scenes. Report
        # eligibility for direct-light comparisons separately from integrity.
        summary["eligible_scenes"] = [s for s in scenes if s not in summary["changed_images"]
                                      and all("error" not in r["results"][s] and not r["results"][s].get("quality_issues", True)
                                              for r in outputs)]
        summary["gpu_detail_scenes"] = [s for s in summary["eligible_scenes"]
                                        if all(r["results"][s]["gpu_detail_frames"] == args.frames for r in outputs)]
        summary["valid"] = False
        (args.out / "lab.json").write_text(json.dumps(summary, indent=2, allow_nan=False), encoding="utf-8")
        print(f"Run {run + 1}: {entry['seconds']:.1f}s, {sum('error' in r for r in results.values())} errors, "
              f"{sum(bool(r.get('quality_issues')) for r in results.values())} quality flags", flush=True)
    if summary["build"] != build_fingerprint(args.exe, args.exe.parent / "assets"):
        raise ValueError("Executable or shaders changed during scene measurements")
    summary["valid"] = not failed and not summary["changed_images"]
    (args.out / "lab.json").write_text(json.dumps(summary, indent=2, allow_nan=False), encoding="utf-8")
    return int(not summary["valid"])


if __name__ == "__main__":
    raise SystemExit(main())
