"""Measure completed offscreen frames along the Hillside and Cornell camera routes."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import tempfile

from lab import ROOT, build_fingerprint, capture, image_size, read_pfm, rgb_error, sha256


FIXTURES = {
    "hillside": (ROOT / "cmake-build-clang-development/tests/hillside/Hillside.tproject", "Content/Scenes/Main.tscene"),
    "cornell": (ROOT / "cmake-build-clang-development/tests/rendering/Lab.tproject", "Content/Levels/Cornell.tscene"),
}


def pose(name, t):
    # Absolute metres and radians, +Z forward. Keep camera speed independent of the host.
    if name == "hillside":
        return [0.25, 1.64, -11 + 16 * t, 0.18 * math.sin(math.tau * t), 0.045]
    x = 1.8 * t - 0.9
    z = -5.9 + 3.2 * t
    return [x, 1.35, z, math.atan2(-x, -z), 0]


def distribution(values):
    if not values or any(v is None or not math.isfinite(v) or v < 0 for v in values):
        raise ValueError("Missing or invalid timing in the measured interval.")
    ordered = sorted(values)
    return {"count": len(values), "p50": statistics.median(values),
            "p95": ordered[math.ceil(0.95 * len(values)) - 1],
            "p99": ordered[math.ceil(0.99 * len(values)) - 1], "max": ordered[-1]}


def summarize(captures, poses, warmups, technique):
    previous = 0
    for index, (frame, pose_values) in enumerate(zip(captures, poses, strict=True)):
        camera = frame["camera"]
        actual = [*camera["position_m"], camera["yaw_rad"], camera["pitch_rad"]]
        if not all(math.isclose(a, b, abs_tol=2e-6) for a, b in zip(actual, pose_values, strict=True)):
            raise ValueError(f"Unexpected camera pose at frame {index}.")
        sample = frame["route_sample"]
        if (sample["submission_id"] <= previous or frame["output"] != "lighting" or frame["technique"] != technique
                or not frame["stages"]["lighting"]["executed"]):
            raise ValueError(f"Expected a fresh {technique} lighting submission at frame {index}.")
        previous = sample["submission_id"]
    frames = captures[warmups:]
    samples = [frame["route_sample"] for frame in frames]
    result = {key: distribution([sample[key] for sample in samples])
              for key in ("gpu_ms", "cpu_record_ms", "draw_wait_ms")}
    if result["gpu_ms"]["p50"] <= 0:
        raise ValueError("GPU timestamps did not resolve the workload.")
    result["gpu_stage_ms"] = {}
    for stage in frames[0]["stages"]:
        executed = [frame["stages"][stage] for frame in frames if frame["stages"][stage]["executed"]]
        if executed:
            result["gpu_stage_ms"][stage] = distribution([s["milliseconds"] for s in executed])
    result["adapter_luid"] = samples[0]["adapter_luid"]
    result["provider_changes"] = [{"frame": i, "providers": frame["providers"]}
                                  for i, frame in enumerate(frames)
                                  if i == 0 or frame["providers"] != frames[i - 1]["providers"]]
    for key in ("terrain_chunks", "terrain_triangles"):
        values = [sample[key] for sample in samples]
        result[key] = {"min": min(values), "max": max(values)}
    return result


def asset_digest(directory):
    digest = hashlib.sha256()
    for folder in ("Packs", "Sources"):
        for path in sorted((directory / folder).rglob("*")):
            if path.is_file():
                digest.update(path.relative_to(directory).as_posix().encode())
                digest.update(bytes.fromhex(sha256(path)))
    return digest.hexdigest()


def run_route(args, output, name, project, relative_scene):
    directory = output / name
    directory.mkdir()
    if args.setting:
        # Use the engine's settings parser on a private copy. Never edit the checked-in projects.
        root = directory / "project"
        shutil.copytree(project.parent, root)
        project = root / project.name
        command = [str(args.exe), "--project", str(project)]
        for key, value in args.setting:
            command.extend(["--set-render-setting", key, value])
        subprocess.run(command, timeout=args.timeout, check=True)
    scene = project.parent / relative_scene
    poses = [pose(name, 0)] * args.warmups + [pose(name, (i + 1) / args.frames) for i in range(args.frames)]
    route = directory / "route.json"
    route.write_text(json.dumps(poses, allow_nan=False) + "\n", encoding="utf-8")
    digest = asset_digest(project.parent)
    settings = sha256(project)
    flags = ["--technique", args.technique, "--output", "lighting", "--linear"]
    record, report, final = capture(args.exe, scene, directory / "capture", args.size,
                                    [], flags, args.timeout, route=route)
    if digest != asset_digest(project.parent) or settings != sha256(project):
        raise ValueError(f"{name} inputs changed during capture.")
    summary = summarize(report["captures"], poses, args.warmups, args.technique)
    if name == "hillside" and not summary["terrain_chunks"]["min"]:
        raise ValueError("Hillside did not exercise terrain LOD selection.")
    pfm = Path(final["artifacts"]["linear"])
    pixels = read_pfm(pfm, args.size)
    if max(pixels) == min(pixels):
        raise ValueError(f"Uniform final image for {name}.")
    summary.update({
        "route": str(route), "route_sha256": sha256(route), "assets_sha256": digest,
        "project_sha256": settings,
        "project_render_settings": json.loads(subprocess.check_output([args.exe, "--storage", "read", project]))["render_settings"],
        "final_capture": record, "upscaling": final["upscaling"], "local_memory": report["local_memory"],
        "committed_resources": report["gpu_committed_resources"]["total"],
        "linear_sha256": sha256(pfm), "display_sha256": sha256(Path(final["artifacts"]["display"])),
        "linear_rgb_mean": statistics.fmean(pixels),
    })
    if args.compare:
        prior = json.loads(args.compare.read_text(encoding="utf-8"))
        baseline = prior["routes"][name]
        if (prior["size"] != args.size or baseline["route_sha256"] != summary["route_sha256"]
                or baseline["assets_sha256"] != digest):
            raise ValueError(f"Different size, camera route or assets in {args.compare} for {name}.")
        reference = Path(baseline["final_capture"]["artifacts"]["linear"])
        if sha256(reference) != baseline["linear_sha256"]:
            raise ValueError(f"Baseline image changed: {reference}")
        summary["endpoint_difference"] = rgb_error(read_pfm(reference, args.size), pixels)
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "cmake-build-clang-development/TajsEngine.exe",
                        help="Override the executable selected by tools/tajs.py benchmark motion --preset")
    parser.add_argument("--hillside", type=Path, help="Use an existing project instead of generating Hillside")
    parser.add_argument("--out", type=Path, default=ROOT / ".codex/temp/benchmarks")
    parser.add_argument("--size", type=image_size, default="640x360")
    parser.add_argument("--frames", type=int, default=120, help="Measured poses per route")
    parser.add_argument("--warmups", type=int, default=12, help="Discarded draws at the initial pose")
    parser.add_argument("--technique", choices=("hard", "filtered", "soft", "ray", "near_rays_far_maps", "off"), default="hard")
    parser.add_argument("--setting", nargs=2, action="append", metavar=("KEY", "VALUE"),
                        help="Override a render setting in private fixture copies. Repeat as needed.")
    parser.add_argument("--compare", type=Path, help="Compare final linear images to a previous motion.json")
    parser.add_argument("--timeout", type=int, default=600, help="Seconds per process")
    args = parser.parse_args()
    if args.frames < 2 or args.warmups < 0 or args.frames + args.warmups > 4096 or args.timeout < 1:
        parser.error("Use at least two frames, nonnegative warmups, at most 4096 total draws and a positive timeout.")
    if any(key == "shadow_method" for key, _ in args.setting or []):
        parser.error("Use --technique to choose the shadow method.")
    if any(args.out.resolve().is_relative_to(project.parent) for project, _ in FIXTURES.values()):
        parser.error("Choose --out outside the source fixture projects.")
    args.exe = args.exe.resolve()
    assets = args.exe.parent / "assets"
    if not args.exe.is_file() or not assets.is_dir():
        parser.error(f"Expected a built TajsEngine with runtime assets at {args.exe}.")
    args.out.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="motion-", dir=args.out.resolve()))
    build = build_fingerprint(args.exe, assets)
    report = {
        "schema_version": 1, "utc": datetime.now(timezone.utc).isoformat(), "executable": str(args.exe), **build,
        "timing_scope": "Offscreen, one synchronous draw per pose. GPU from first to last stage timestamp. "
                        "CPU record excludes preparation. Draw wait includes preparation, submission and GPU completion. "
                        "No presentation or image readback inside the measured interval.",
        "size": args.size, "frames": args.frames, "warmups": args.warmups, "technique": args.technique,
        "settings": args.setting, "compare": str(args.compare.resolve()) if args.compare else None, "routes": {},
    }
    try:
        for name, (project, scene) in FIXTURES.items():
            if name == "hillside":
                if args.hillside:
                    project = args.hillside.resolve()
                else:
                    generator = ROOT / "cmake-build-clang-development/TajsEngine.exe"
                    subprocess.run([generator, "--test", "--test-in-process", "--gtest_filter=SceneOutdoor.PublishedCaveWalkAndReturn",
                                    "--test-artifacts", output / "fixture"], check=True, timeout=120)
                    project, = (output / "fixture").rglob("Hillside.tproject")
            result = run_route(args, output, name, project, scene)
            report["routes"][name] = result
            gpu = result["gpu_ms"]
            print(f"{name} offscreen GPU p50 {gpu['p50']:.3f} ms, p95 {gpu['p95']:.3f} ms, p99 {gpu['p99']:.3f} ms",
                  flush=True)
            for change in result["provider_changes"]:
                for provider, choice in change["providers"].items():
                    if choice["fallback"]:
                        print(f"  Frame {change['frame']} {provider} fell back to {choice['effective']} ({choice['fallback']})")
            if args.compare:
                print(f"  Final linear RGB RMSE {result['endpoint_difference']['linear_rgb_rmse']:.6g}")
        if build != build_fingerprint(args.exe, assets):
            raise ValueError("Executable or shaders changed during capture.")
    except (OSError, RuntimeError, ValueError, TypeError, KeyError, subprocess.SubprocessError) as error:
        report["error"] = str(error)
        print(f"Motion benchmark: {error}", file=sys.stderr)
    destination = output / "motion.json"
    destination.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(f"Report: {destination}")
    return int("error" in report)


if __name__ == "__main__":
    sys.exit(main())
