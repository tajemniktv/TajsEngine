"""Analyze a finite instrumentation study from existing captures; launches nothing.

Input: {exe, exe_sha256, runs:[{case, repeat, session, pfm, engine_exit,
process_wall_seconds, ...}]}. The earlier schema_version=1 / condition /
repetition / linear_output spelling is also accepted. Conditions: control,
markers_off, timestamps_off, ray_counters. Each condition needs a distinct
immutable project copy differing only in diagnostics_settings. Interleave cases.
"""

import argparse
import hashlib
from itertools import islice
import json
import math
from pathlib import Path
import sys

from diagnostics_tools import read_json, sha256, write_new
from regression import render_settings_identity_mode, require_clean_capture

CONDITIONS = {"control": None, "markers_off": ("gpu_markers", False),
              "timestamps_off": ("gpu_timestamps", False), "ray_counters": ("ray_counters", True)}


def median(values):
    return sorted(values)[(len(values) - 1) // 2] if values else None


def project_identities(directory):
    root = Path(directory)
    linked = lambda path: path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())
    if linked(root) or not root.is_dir():
        raise ValueError("Project identity requires a directory without a link or junction")
    native, render = hashlib.sha256(), hashlib.sha256()
    count = 0
    entries = list(islice(root.rglob("*"), 100001))
    if len(entries) > 100000:
        raise ValueError("Project identity traversal exceeds its entry bound")
    # Native Windows filesystem::path compares case-sensitive UTF-16 components.
    # PureWindowsPath's default ordering case-folds, so do not sort Path objects.
    entries.sort(key=lambda path: tuple(part.encode("utf-16-be") for part in path.relative_to(root).parts))
    for path in entries:
        if linked(path):
            raise ValueError("Project identity does not follow links or junctions")
        suffix = path.suffix.lower()
        if not path.is_file() or not (suffix in (".tproject", ".tlevel", ".tasset", ".tbulk") or
                                      (suffix == ".bin" and path.parent.name.lower() == "bulk")):
            continue
        name = path.relative_to(root).as_posix().encode("utf-8")
        digest = sha256(path)
        normalized = digest
        if suffix == ".tproject":
            project = read_json(path)
            project.pop("diagnostics_settings", None)
            normalized = hashlib.sha256(json.dumps(project, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode()).hexdigest()
        prefix = str(len(name)).encode() + b":" + name + b":"
        native.update(prefix + digest.encode() + b"\n")
        render.update(prefix + normalized.encode() + b"\n")
        count += 1
    if not count:
        raise ValueError("Project has no native identity files")
    return native.hexdigest(), render.hexdigest()


def executable_identity(specification, recorded_only):
    recorded = specification.get("exe_sha256")
    path = specification.get("exe")
    if recorded_only or path is not None:
        if not isinstance(recorded, str) or len(recorded) != 64 or any(c not in "0123456789abcdef" for c in recorded):
            raise ValueError("Study runner must record a lowercase SHA-256 executable identity")
    identity = {"validation_mode": "recorded_identity" if recorded_only else "current_artifact",
                "recorded_sha256": recorded, "current_path": path, "current_path_sha256": None,
                "current_path_status": "not_supplied", "historical_binary_verified": False,
                "session_hash_consensus_required": recorded is not None}
    if path is not None:
        try:
            actual = sha256(path)
            identity["current_path_sha256"] = actual
            identity["current_path_status"] = "matches_recorded" if actual == recorded else "differs"
            identity["historical_binary_verified"] = actual == recorded
        except (OSError, ValueError) as error:
            if not recorded_only:
                raise
            identity["current_path_status"] = "missing" if isinstance(error, FileNotFoundError) else "unavailable"
            identity["current_path_error"] = str(error)
        if not recorded_only and not identity["historical_binary_verified"]:
            raise ValueError("Study executable changed after execution")
    identity["scope"] = ("Runner and every session must retain the same recorded executable hash. Current-path mismatch/missing is disclosed; "
                         "a rebuilt executable is never substituted for the historical binary." if recorded_only else
                         "The current executable artifact must match its recorded hash when supplied.")
    return identity


def summarize(specification, warmup=8, samples=64, recorded_executable_identity=False):
    if not isinstance(specification, dict) or not isinstance(specification.get("runs"), list):
        raise ValueError("Expected an instrumentation study run list")
    if "schema_version" in specification and (type(specification["schema_version"]) is not int or specification["schema_version"] != 1):
        raise ValueError("Expected instrumentation study schema version 1")
    if type(warmup) is not int or type(samples) is not int or not 0 <= warmup < samples:
        raise ValueError("Warmup must leave measured scene frames")
    executable = executable_identity(specification, recorded_executable_identity)
    executable_hash = executable["recorded_sha256"]
    runs, pairs, projects = [], {}, {}
    for entry in specification["runs"]:
        condition = entry.get("case", entry.get("condition"))
        repetition = entry.get("repeat", entry.get("repetition"))
        if "case" in entry and (type(entry.get("engine_exit")) is not int or entry["engine_exit"] != 0):
            raise ValueError("Study engine process failed or lacks a successful exit code")
        if condition not in CONDITIONS or type(repetition) is not int or repetition < 0:
            raise ValueError("Invalid study condition or repetition")
        if condition in pairs.setdefault(repetition, {}):
            raise ValueError("Duplicate study condition/repetition")
        path = Path(entry["session"])
        session = read_json(path / "session.json" if path.is_dir() else path)
        require_clean_capture(session)
        if (path.parent if path.is_file() else path).joinpath("incomplete.json").exists():
            raise ValueError("Native session still has an incomplete-export marker")
        manifest = session["manifest"]
        metadata, instrumentation = manifest["metadata"], manifest["instrumentation"]
        if instrumentation.get("tracy_connection_changed") == "true" or instrumentation.get("tracy_connected_at_start") != "false":
            raise ValueError("Study requires a stable disconnected Tracy client; connected collection is a separate observer condition")
        project_path = metadata["project_directory"]
        if project_path not in projects:
            projects[project_path] = project_identities(project_path)
        native_content, render_content = projects[project_path]
        if native_content != metadata["project_sha256"]:
            raise ValueError("Project content changed after capture; retained immutable case projects are required")
        policy = json.loads(instrumentation["diagnostics_settings"])
        if not isinstance(policy, dict):
            raise ValueError("Diagnostics policy must be an object")
        if any(event["label"] in ("Diagnostics settings changed", "Render settings changed") and
               session["trigger"] <= event["begin"] <= session["end"] for event in session["events"]):
            raise ValueError("Study settings changed during collection")
        frames = sorted((frame for frame in session["frames"] if frame["kind"] == 1 and not frame["generated"] and not frame["reused_image"]),
                        key=lambda frame: frame["sequence"])
        if len(frames) != samples or frames[0]["sample_begin"] != 0 or frames[-1]["sample_end"] != samples:
            raise ValueError(f"{condition} must retain all {samples} one-sample scene frames")
        for index, frame in enumerate(frames):
            if frame["status"] != 0 or frame["sample_begin"] != index or frame["sample_end"] != index + 1:
                raise ValueError("Study contains failed, reset, missing or different sample batches")
        identity_mode = render_settings_identity_mode(frames)
        content_identities = {frame.get("render_settings_identity") for frame in frames}
        populations = {(frame["host_id"], frame["view_id"], frame["renderer_id"]) for frame in frames}
        if len(populations) != 1 or len(content_identities) != 1 or any(len({frame[key] for frame in frames}) != 1 for key in
                                       ("settings_revision", "scene_revision", "camera_revision", "width", "height")):
            raise ValueError("Study requires one static rendering population per run")
        expected_gpu = 2 if condition == "timestamps_off" else 0
        if any(frame["gpu_status"] != expected_gpu for frame in frames):
            raise ValueError("GPU timestamp availability disagrees with the declared observer condition")
        if any(frame["label"].endswith(".instrumented") != (condition == "ray_counters") for frame in frames):
            raise ValueError("Actual shader instrumentation disagrees with the declared observer condition")
        measured = frames[warmup:]
        cpu = [frame["cpu_elapsed_ms"] for frame in measured]
        gpu = [frame["gpu_elapsed_ms"] for frame in measured] if expected_gpu == 0 else []
        if any(isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or value < 0 for value in cpu + gpu):
            raise ValueError("Invalid measured frame duration")
        frequency = session["clock_frequency"]
        if type(frequency) is not int or frequency <= 0:
            raise ValueError("Invalid native CPU clock frequency")
        scopes = [event for event in session["events"] if event["kind"] in (0, 4) and event["status"] == 0]
        def scope_cost(label):
            selected = [event for event in scopes if event["label"] == label]
            return sum((event["end"] - event["begin"]) * 1000 / frequency for event in selected) if selected else None
        waits = sum((event["end"] - event["begin"]) * 1000 / frequency for event in scopes if event["kind"] == 4)
        wall = entry.get("process_wall_seconds")
        if wall is not None and (isinstance(wall, bool) or not isinstance(wall, (int, float)) or not math.isfinite(wall) or wall < 0):
            raise ValueError("Invalid process wall duration")
        workload = {key: manifest["workload"][key] for key in ("camera", "settings", "effective_settings", "extent", "integrator")}
        if any(not isinstance(value, str) or value in ("", "unknown", "unavailable") for value in workload.values()):
            raise ValueError("Study requires exact captured workload identity")
        linear_hash = sha256(entry.get("pfm", entry.get("linear_output")))
        if "pfm_sha256" in entry and entry["pfm_sha256"] != linear_hash:
            raise ValueError("Linear PFM changed after execution")
        if executable_hash is not None and metadata["executable_sha256"] != executable_hash:
            raise ValueError("Native session executable does not match the study runner")
        result = {"condition": condition, "repetition": repetition, "session": str(path), "policy": policy,
                  "render_settings_identity_mode": identity_mode, "render_settings_identity": frames[0].get("render_settings_identity"),
                  "render_content_sha256": render_content, "linear_sha256": linear_hash,
                  "executable_sha256": metadata["executable_sha256"], "shader_sha256": metadata["shader_sha256"],
                  "device": metadata["device"], "driver": metadata["driver"],
                  "workload": workload, "instrumentation": {key: value for key, value in instrumentation.items() if key != "diagnostics_settings"},
                  "measured_scene_frames": len(measured), "cpu_record_median_ms": median(cpu), "gpu_pass_median_ms": median(gpu),
                  "pipeline_creation_wall_ms": scope_cost("Renderer.Pipelines.CreateAll"),
                  "counter_pipeline_creation_wall_ms": scope_cost("Ray.Diagnostics.CreatePipelines"),
                  "explicit_cpu_wait_inclusive_sum_ms": waits, "explicit_cpu_wait_count": sum(event["kind"] == 4 for event in scopes),
                  "process_wall_seconds": wall, "cpu_record_ms": cpu, "gpu_pass_ms": gpu}
        runs.append(result)
        pairs[repetition][condition] = result
    if not pairs or any(set(pair) != set(CONDITIONS) for pair in pairs.values()):
        raise ValueError("Every repetition needs each of the four declared conditions")
    comparisons = []
    reference = next(iter(pairs.values()))["control"]
    for repetition, pair in sorted(pairs.items()):
        control = pair["control"]
        if any(control["policy"].get(key) is not True for key in ("enabled", "cpu_scopes", "sparse_events", "observer_cost", "gpu_markers", "gpu_timestamps")) or control["policy"].get("ray_counters") is not False:
            raise ValueError("Control must enable coarse/observer collection and markers/timestamps, with ray counters disabled")
        if control["policy"] != reference["policy"]:
            raise ValueError("Control diagnostics policy changed between repetitions")
        for condition, run in pair.items():
            for key in ("render_content_sha256", "executable_sha256", "shader_sha256", "device", "driver", "workload", "instrumentation",
                        "render_settings_identity_mode"):
                if run[key] != reference[key]:
                    raise ValueError(f"Study input identity differs: {condition}.{key}")
            expected_policy = dict(control["policy"])
            if CONDITIONS[condition]:
                key, value = CONDITIONS[condition]
                expected_policy[key] = value
            if run["policy"] != expected_policy:
                raise ValueError(f"Unexpected diagnostics policy difference for {condition}")
            if run["linear_sha256"] != control["linear_sha256"]:
                raise ValueError(f"Final linear PFM differs from matched control in repetition {repetition}")
            if condition == "control":
                continue
            delta = {"condition": condition, "repetition": repetition}
            for metric in ("cpu_record_median_ms", "gpu_pass_median_ms"):
                before, after = control[metric], run[metric]
                delta[metric + "_delta"] = after - before if before is not None and after is not None else None
                delta[metric + "_delta_percent"] = (after / before - 1) * 100 if before not in (None, 0) and after is not None else None
            comparisons.append(delta)
    by_condition = {}
    for condition in CONDITIONS:
        condition_runs = [run for run in runs if run["condition"] == condition]
        by_condition[condition] = {}
        for key in ("cpu_record_median_ms", "gpu_pass_median_ms", "process_wall_seconds"):
            series = [run[key] for run in condition_runs if run[key] is not None]
            by_condition[condition][key] = {"observations": series, "median": median(series),
                                           "min": min(series) if series else None, "max": max(series) if series else None}
    return {"schema_version": 1, "kind": "tajs_instrumentation_study_analysis", "passed": True,
            "executable_identity": executable,
            "repetitions": len(pairs), "warmup_scene_frames": warmup, "runs": runs, "paired_observations": comparisons,
            "by_condition": by_condition, "median_method": "nearest-rank p50 of each run, then of run observations",
            "normal_regression_comparable": False,
            "interpretation": "Diagnostic configuration deliberately changes. Exact PFM and normalized render-content checks qualify this observer-cost study only; CPU recording wall, GPU pass intervals, explicit waits and process/startup costs remain distinct. Scope wall times can include driver waits and descheduling; inclusive nested spans must not be added. Coarse native collection remains active in every condition, so this study does not measure total native-recorder overhead or connected Tracy cost. Four repetitions do not establish significance or zero overhead."}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("study", type=Path)
    parser.add_argument("--warmup", type=int, default=8)
    parser.add_argument("--samples", type=int, default=64)
    parser.add_argument("--recorded-executable-identity", action="store_true",
                        help="Analyze archived measurements using required runner/session hash consensus; disclose a missing or rebuilt current executable")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    result = summarize(read_json(args.study), args.warmup, args.samples, args.recorded_executable_identity)
    write_new(args.output, result)
    print(json.dumps({"passed": result["passed"], "repetitions": result["repetitions"],
                      "executable_identity": result["executable_identity"], "output": str(args.output)}))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"Instrumentation study: {error}", file=sys.stderr)
        raise SystemExit(1)
