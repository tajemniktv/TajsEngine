"""Plan or execute interleaved native-engine profiling workloads with provenance.

Planning performs no rendering. Execution is an explicit command, suitable only
after competing GPU work has finished. Process startup and scene GPU series are
reported separately; this runner never substitutes startup wall time for GPU time.
"""

import argparse
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import sys

from diagnostics_tools import read_json, run_external, sha256, write_new

ROOT = Path(__file__).resolve().parents[2]


def workload_plan(config, executables, root, output, repetitions, background="unknown", lab=None):
    if (not isinstance(config, dict) or type(config.get("schema_version")) is not int or config["schema_version"] != 1
            or not isinstance(config.get("workloads"), list) or not config["workloads"]):
        raise ValueError("Expected workload schema version 1")
    if type(repetitions) is not int or not 1 <= repetitions <= 100:
        raise ValueError("Repetitions must be between 1 and 100")
    runs = []
    lab = lab or root / "projects" / "Lab"
    names = set()
    for workload in config["workloads"]:
        if not isinstance(workload, dict):
            raise ValueError("Each workload must be an object")
        name = workload.get("name")
        if not isinstance(name, str) or not name or any(c not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_" for c in name):
            raise ValueError("Workload name must use letters, digits, hyphens and underscores")
        if name in names:
            raise ValueError("Duplicate workload name")
        names.add(name)
        arguments = workload.get("arguments")
        if not isinstance(arguments, list) or not all(isinstance(a, str) for a in arguments):
            raise ValueError("Workload arguments must be a string array")
        if any(a in ("--diagnostics-session", "--capture-dir", "--capture-report", "--diagnostics-context") for a in arguments):
            raise ValueError("The runner owns capture/session output paths and diagnostics context")
        cache = workload.get("cache_state", "fresh process; driver and disk cache state uncontrolled")
        phase = workload.get("phase", "offscreen_capture")
        if not isinstance(cache, str) or not cache or not isinstance(phase, str) or not phase:
            raise ValueError("Workload cache state and phase must be nonempty strings")
        warmup = workload.get("warmup_scene_frames", 0)
        timeout = workload.get("timeout_seconds", 600)
        if type(warmup) is not int or not 0 <= warmup <= 100000 or type(timeout) is not int or not 1 <= timeout <= 7200:
            raise ValueError("Invalid workload measurement bounds; expected integer counts")
        quality = workload.get("quality_policy", "raw PFM identity when available")
        linear = workload.get("require_linear_output", False)
        if not isinstance(quality, str) or not quality or type(linear) is not bool:
            raise ValueError("Workload quality policy must be a nonempty string and require_linear_output a boolean")
        for repetition in range(repetitions):
            # Alternate A/B and B/A to avoid always placing one condition later.
            order = list(executables.items())
            if repetition % 2:
                order.reverse()
            for variant, executable in order:
                destination = output / name / f"{repetition:03d}-{variant}"
                command = [str(executable), *[a.replace("{repo}", str(root)).replace("{lab}", str(lab)) for a in arguments],
                           "--capture-dir", str(destination / "images"),
                           "--capture-report", str(destination / "capture.json"),
                           "--diagnostics-session", str(destination / "session"),
                           "--diagnostics-context", f"cache_state={cache}",
                           "--diagnostics-context", f"phase={phase}",
                           "--diagnostics-context", f"background={background}"]
                runs.append({"workload": name, "variant": variant, "repetition": repetition,
                             "directory": str(destination), "command": command,
                             "warmup_scene_frames": warmup, "timeout_seconds": timeout,
                             "quality_policy": quality, "require_linear_output": linear,
                             "cache_state": cache, "phase": phase})
    return runs


def require_clean_capture(session):
    if not isinstance(session, dict) or session.get("format") != "tajs.diagnostics.session" or type(session.get("version")) is not int or session["version"] != 1:
        raise ValueError("Unsupported native diagnostics session")
    if session.get("complete") is not True or session.get("truncated") is not False:
        raise ValueError("Native capture is incomplete or truncated")
    for key in ("dropped_events", "dropped_frames"):
        if type(session.get(key)) is not int or session[key] != 0:
            raise ValueError(f"Native capture has missing/invalid coverage: {key}")
    first, last = session.get("statistics_begin"), session.get("statistics_end")
    if not isinstance(first, dict) or not isinstance(last, dict):
        raise ValueError("Native capture lacks recorder statistics")
    for key in ("contention_drops", "event_queue_overflows", "frame_queue_overflows"):
        if type(first.get(key)) is not int or type(last.get(key)) is not int or first[key] < 0 or last[key] != first[key]:
            raise ValueError(f"Native capture lost records or has invalid statistics: {key}")
    manifest = session.get("manifest")
    metadata = manifest.get("metadata") if isinstance(manifest, dict) else None
    if not isinstance(metadata, dict) or any(metadata.get(key) != "0" for key in ("pending_event_reservations", "pending_frame_reservations")):
        raise ValueError("Native capture has pending or unknown final publication coverage")


def render_settings_identity_mode(frames):
    """Keep legacy overloaded revisions separate from explicit content identities."""
    modes = set()
    for frame in frames:
        if "render_settings_identity" not in frame:
            modes.add("legacy")
            continue
        value = frame["render_settings_identity"]
        if type(value) is not int or not 1 <= value <= (1 << 64) - 1:
            raise ValueError("Invalid explicit render settings identity")
        modes.add("explicit")
    if len(modes) > 1:
        raise ValueError("Capture mixes legacy and explicit render settings identity")
    return next(iter(modes)) if modes else "unavailable"


def summarize_session(path, warmup):
    session = read_json(path)
    require_clean_capture(session)
    if type(warmup) is not int or warmup < 0:
        raise ValueError("Warmup count must be a nonnegative integer")
    if not isinstance(session.get("frames"), list):
        raise ValueError("Native session lacks frame records")
    if any(f["kind"] == 1 and (f["status"] in (5, 6, 7) or f["gpu_status"] in (5, 6, 7)) for f in session["frames"]):
        raise ValueError("Native scene capture includes failed, canceled or dropped GPU/CPU work")
    # FrameKind::Scene=1; Status::Valid=0 in session schema one. Other signals
    # remain in the native artifact rather than being merged into this series.
    frames = [f for f in session["frames"] if f["kind"] == 1 and f["status"] == 0 and f["gpu_status"] == 0
              and not f["reused_image"] and not f["generated"]]
    frames.sort(key=lambda f: f["sequence"])
    identity_mode = render_settings_identity_mode(frames)
    population = frames[warmup:]
    if not population:
        raise ValueError("Native scene capture has no valid GPU samples after warmup exclusion")
    series = [f["gpu_elapsed_ms"] for f in population]
    if any(isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or value < 0 for value in series):
        raise ValueError("Invalid scene GPU series")
    # No tail claim from a tiny capture. Raw IDs and series remain inspectable.
    return {"scene_gpu_ms": series, "scene_frame_ids": [f["id"] for f in population],
            "warmup_scene_frames_excluded": min(warmup, len(frames)), "count": len(series),
            "median_scene_gpu_ms": sorted(series)[(len(series) - 1) // 2] if series else None,
            "median_method": "nearest_rank p50, matching native session comparison",
            "tail_statistics_reported": False,
            "capture_complete": session["complete"], "truncated": session["truncated"],
            "render_settings_identity_mode": identity_mode,
            "dropped_events": session["dropped_events"], "dropped_frames": session["dropped_frames"],
            "manifest": session["manifest"]}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("plan", "run"))
    parser.add_argument("--workloads", type=Path, default=Path(__file__).with_name("workloads.json"))
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path)
    parser.add_argument("--analyzer", type=Path, help="Historical standalone session analyzer")
    parser.add_argument("--repo", type=Path, default=ROOT)
    parser.add_argument("--lab", type=Path, help="Lab fixture root; defaults to <repo>/projects/Lab")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--repetitions", type=int, default=4)
    parser.add_argument("--background-workload", default="unknown")
    args = parser.parse_args(argv)
    executables = {"before": args.before.resolve()}
    if args.after:
        executables["after"] = args.after.resolve()
    config = read_json(args.workloads)
    runs = workload_plan(config, executables, args.repo.resolve(), args.output.resolve(), args.repetitions, args.background_workload,
                         args.lab.resolve() if args.lab else None)
    plan = {"schema_version": 1, "kind": "tajs_regression_runs", "created_utc": datetime.now(timezone.utc).isoformat(),
            "background_workload": args.background_workload, "driver_caches_modified": False,
            "measurement_status": "planned", "runs": runs}
    if args.command == "plan":
        print(json.dumps(plan, indent=2))
        return 0
    if args.output.exists():
        raise ValueError("Use a new output directory")
    for executable in executables.values():
        if not executable.is_file():
            raise ValueError(f"Executable not found: {executable}")
    analyzer = (args.analyzer or args.after or args.before).resolve()
    if args.after and not analyzer.is_file():
        raise ValueError(f"Native session analyzer not found: {analyzer}")
    args.output.mkdir(parents=True)
    plan["executables"] = {name: {"path": str(exe), "sha256": sha256(exe)} for name, exe in executables.items()}
    plan["measurement_status"] = "running"
    write_new(args.output / "plan.json", plan)
    completed = []
    failed = False
    for index, run in enumerate(runs):
        destination = Path(run["directory"])
        destination.mkdir(parents=True)
        print(f"[{index + 1}/{len(runs)}] {run['workload']} {run['variant']} run {run['repetition']}", flush=True)
        result = {**run, **run_external(run["command"], destination / "process.log", run["timeout_seconds"])}
        result["process_wall_scope"] = "fresh process including startup, asset loading, rendering, readback and diagnostics export"
        try:
            if result["exit_code"] != 0:
                raise RuntimeError("Engine process failed; inspect process.log")
            result["session"] = summarize_session(destination / "session" / "session.json", run["warmup_scene_frames"])
            result["raw_images"] = [{"name": path.name, "path": str(path), "sha256": sha256(path)}
                                    for path in sorted((destination / "images").glob("*.pfm"))]
            if run["require_linear_output"] and not result["raw_images"]:
                raise RuntimeError("Workload requires raw linear PFM evidence, but no PFM was produced")
            result["status"] = "complete"
        except (OSError, ValueError, RuntimeError, KeyError) as error:
            result["status"] = "error"
            result["error"] = str(error)
            failed = True
        write_new(destination / "run.json", result)
        completed.append(result)
        # A complete per-run report survives interruption. Aggregate replacement
        # is atomic and never rewrites the original native measurements.
        aggregate = args.output / "results.writing"
        aggregate.write_text(json.dumps({**plan, "measurement_status": "partial", "results": completed}, indent=2), encoding="utf-8")
        aggregate.replace(args.output / "results.json")
        if failed:
            break
    comparisons = []
    if args.after and not failed:
        pairs = {}
        for run in completed:
            pairs.setdefault((run["workload"], run["repetition"]), {})[run["variant"]] = run
        for (name, repetition), pair in pairs.items():
            destination = args.output / name / f"{repetition:03d}-comparison.json"
            command = [str(analyzer), *([] if args.analyzer else ["--diagnostics"]), "compare",
                       str(Path(pair["before"]["directory"]) / "session"),
                       str(Path(pair["after"]["directory"]) / "session"), "--output", str(destination)]
            outcome = run_external(command, destination.with_suffix(".log"), 60)
            before_images = {image["name"]: image["sha256"] for image in pair["before"]["raw_images"]}
            after_images = {image["name"]: image["sha256"] for image in pair["after"]["raw_images"]}
            quality = ("unavailable" if not before_images or not after_images else
                       "exact" if before_images == after_images else "different")
            comparisons.append({"workload": name, "repetition": repetition, "native_comparison": str(destination),
                                "analyzer_exit_code": outcome["exit_code"],
                                "comparison_scope": "whole native session; warmup-excluded scene series is reported separately",
                                "configuration_qualified": outcome["exit_code"] == 0,
                                "quality_qualified": quality == "exact",
                                "qualified_conditions": outcome["exit_code"] == 0 and quality == "exact",
                                "raw_quality": quality,
                                "equal_output": quality == "exact"})
            if outcome["exit_code"] not in (0, 2):
                failed = True
    report = {**plan, "measurement_status": "error" if failed else "complete", "results": completed, "comparisons": comparisons,
              "performance_claim": "raw observations; comparisons require matched configuration, scene, quality and uncontended conditions"}
    temporary = args.output / "results.writing"
    temporary.write_text(json.dumps(report, indent=2, allow_nan=False), encoding="utf-8")
    temporary.replace(args.output / "results.json")
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError) as error:
        print(f"Regression runner: {error}", file=sys.stderr)
        raise SystemExit(1)
