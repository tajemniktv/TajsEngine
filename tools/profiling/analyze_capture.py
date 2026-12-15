"""Analyze an existing native capture without launching the engine or a GPU tool.

CPU scope values are elapsed wall time, including descheduling and driver waits.
Parent/child inclusive times overlap and must never be added as separate costs.
This analysis supplements the strict native session reader/comparator.
"""

import argparse
from collections import defaultdict
import json
import math
from pathlib import Path
import sys

from diagnostics_tools import read_json, write_new
from regression import render_settings_identity_mode, require_clean_capture


def interval_union(intervals):
    total = 0
    last = None
    for begin, end in sorted(intervals):
        if end < begin:
            raise ValueError("Reversed analysis interval")
        if last is None:
            last = [begin, end]
        elif begin > last[1]:
            total += last[1] - last[0]
            last = [begin, end]
        else:
            last[1] = max(last[1], end)
    return total + (last[1] - last[0] if last else 0)


def queue_evidence(frame, valid, intervals, clocks, envelopes, compositions, calibrations):
    """Only correlate sibling intervals on the same submission and GPU clock."""
    first = min(start for start, _ in intervals)
    last = max(end for _, end in intervals)
    frequency, queue = next(iter(clocks))
    longest = max(valid, key=lambda event: event["value"])
    covered = interval_union((event["payload"][0], event["payload"][1]) for event in valid)
    result = {"queue_id": queue, "longest_stage": longest["label"], "longest_stage_ms": longest["value"],
              "outside_active_stages_ms": (last - first - covered) * 1000 / frequency}
    submission = frame["submission_id"]
    matches = [(a, b) for a, b, hz, owner in envelopes.get(submission, [])
               if (hz, owner) == (frequency, queue) and a <= first and last <= b]
    if len(matches) != 1:
        return result
    start, stop = matches[0]
    result["submission_envelope_ms"] = (stop - start) * 1000 / frequency
    ui = [(a, b) for a, b, hz, owner in compositions.get(submission, [])
          if (hz, owner) == (frequency, queue) and start <= a <= b <= stop]
    if ui:
        result["submission_ui_union_ms"] = interval_union(ui) * 1000 / frequency
    pairs = calibrations.get(frame["recording_id"], [])
    if len(pairs) == 1:
        origin, _, hz, _ = pairs[0]
        if hz == frequency and origin <= start:
            result["calibration_to_envelope_start_ms"] = (start - origin) * 1000 / frequency
    return result


def analyze(session, expected_frames=None, expected_size=None, expected_samples=None, require_static=False):
    errors = []
    try:
        require_clean_capture(session)
    except ValueError as error:
        errors.append(str(error))
    frequency = session.get("clock_frequency")
    if type(frequency) is not int or frequency <= 0:
        raise ValueError("Capture clock frequency must be a positive integer")
    begin, end, trigger = (session[key] for key in ("begin", "end", "trigger"))
    if any(type(value) is not int for value in (begin, end, trigger)) or not 0 <= begin <= trigger <= end:
        raise ValueError("Invalid native capture window")
    scale = 1000.0 / frequency
    events, frames = session["events"], session["frames"]
    valid_spans = [event for event in events if event["kind"] in (0, 4) and event["status"] == 0]
    by_id = {event["id"]: event for event in valid_spans}
    children = defaultdict(list)
    for event in valid_spans:
        children[(event["thread"], event["parent_id"])].append(event)
    rows = []
    grouped = defaultdict(lambda: {"count": 0, "inclusive_sum_ms": 0.0, "maximum_ms": 0.0})
    thread_intervals, thread_waits = defaultdict(list), defaultdict(list)
    for event in valid_spans:
        elapsed = (event["end"] - event["begin"]) * scale
        nested = [(max(event["begin"], child["begin"]), min(event["end"], child["end"]))
                  for child in children[(event["thread"], event["id"])]
                  if child["begin"] <= event["end"] and child["end"] >= event["begin"]]
        rows.append({"label": event["label"], "kind": event["kind"], "category": event["category"],
                     "thread": event["thread"], "id": event["id"],
                     "parent": by_id.get(event["parent_id"], {}).get("label"),
                     "begin_from_trigger_ms": (event["begin"] - trigger) * scale,
                     "inclusive_ms": elapsed,
                     "recorded_child_exclusive_wall_ms": max(0.0, elapsed - interval_union(nested) * scale),
                     "boundary_truncated": event.get("boundary_truncated", False)})
        group = grouped[(event["label"], event["kind"])]
        group["count"] += 1
        group["inclusive_sum_ms"] += elapsed
        group["maximum_ms"] = max(group["maximum_ms"], elapsed)
        thread_intervals[event["thread"]].append((event["begin"], event["end"]))
        if event["kind"] == 4:
            thread_waits[event["thread"]].append((event["begin"], event["end"]))
    aggregates = [{"label": key[0], "kind": key[1], **value} for key, value in grouped.items()]
    scene = sorted((frame for frame in frames if frame["kind"] == 1 and not frame["reused_image"] and not frame["generated"]),
                   key=lambda frame: frame["sequence"])
    try:
        identity_mode = render_settings_identity_mode(scene)
    except ValueError as error:
        errors.append(str(error))
        identity_mode = "invalid"
    if expected_frames is not None and len(scene) != expected_frames:
        errors.append(f"Expected {expected_frames} scene frames, found {len(scene)}")
    if len({frame["id"] for frame in scene}) != len(scene):
        errors.append("Duplicate Scene frame identity")
    passes = defaultdict(list)
    envelopes, compositions, calibrations = defaultdict(list), defaultdict(list), defaultdict(list)
    for event in events:
        if event["kind"] == 6:
            passes[(event["frame_id"], event["related_id"])].append(event)
        if event["status"] != 0 or event.get("boundary_truncated"):
            continue
        if event["kind"] == 6 and event["label"] == "GPU.Submission.Envelope":
            envelopes[event["related_id"]].append(event["payload"])
        elif event["kind"] == 6 and event["label"] == "UI.Composition.Complete":
            compositions[event["related_id"]].append(event["payload"])
        elif event["kind"] == 12 and event["label"] == "GPU.Queue.ClockCalibration":
            calibrations[event["related_id"]].append(event["payload"])
    stage_checks = []
    for frame in scene:
        if frame["status"] != 0 or frame["gpu_status"] != 0:
            errors.append(f"Scene frame {frame['id']} has nonvalid CPU/GPU status")
        if any(not frame[key] for key in ("id", "renderer_id", "recording_id", "submission_id", "fence_value")):
            errors.append(f"Scene frame {frame['id']} lacks durable submission lineage")
        if frame["scene_image_id"] != frame["id"]:
            errors.append(f"Scene frame {frame['id']} has inconsistent image identity")
        if expected_size is not None and (frame["width"], frame["height"]) != tuple(expected_size):
            errors.append(f"Scene frame {frame['id']} has unexpected render extent")
        elapsed = frame["gpu_elapsed_ms"]
        if isinstance(elapsed, bool) or not isinstance(elapsed, (int, float)) or not math.isfinite(elapsed) or elapsed < 0:
            raise ValueError("Invalid scene GPU duration")
        recorded = passes[(frame["id"], frame["submission_id"])]
        valid = [event for event in recorded if event["status"] == 0]
        # Cached and inactive stages retain timestamp boundaries. The elapsed
        # scene interval includes those gaps and counts overlapping time once.
        before_checks = len(errors)
        clocks = set()
        intervals = []
        for event in recorded:
            first, last, gpu_frequency, queue = event["payload"]
            if gpu_frequency <= 0 or last < first or queue == 0:
                errors.append(f"GPU pass {event['id']} lacks valid raw clock/queue evidence")
                continue
            clocks.add((gpu_frequency, queue))
            intervals.append((first, last))
            if event["status"] == 0 and not math.isclose((last - first) * 1000.0 / gpu_frequency, event["value"],
                                                          rel_tol=1e-8, abs_tol=1e-6):
                errors.append(f"GPU pass {event['id']} interval disagrees with raw timestamp ticks")
        if len(clocks) > 1:
            errors.append(f"Scene frame {frame['id']} spans incompatible GPU clocks")
        elif intervals:
            span = max(end for _, end in intervals) - min(begin for begin, _ in intervals)
            if not math.isclose(span * 1000.0 / next(iter(clocks))[0], elapsed, rel_tol=1e-8, abs_tol=1e-6):
                errors.append(f"Scene frame {frame['id']} disagrees with its raw GPU timestamp span")
        verified = bool(valid) and len(errors) == before_checks
        evidence = queue_evidence(frame, valid, intervals, clocks, envelopes, compositions, calibrations) if verified else None
        stage_checks.append({"frame_id": frame["id"], "submission_id": frame["submission_id"],
                             "valid_passes": len(valid), "scene_interval_verified": verified, "queue_evidence": evidence,
                             "gpu_elapsed_ms": elapsed,
                             "sample_begin": frame["sample_begin"], "sample_end": frame["sample_end"]})
    if expected_samples is not None and (not scene or scene[-1]["sample_end"] != expected_samples):
        errors.append(f"Final scene sample count does not equal {expected_samples}")
    populations = defaultdict(list)
    for frame in scene:
        key = (frame["host_id"], frame["view_id"]) if frame["view_id"] else (0, frame["renderer_id"])
        populations[key].append(frame)
    variations = []
    for key, population in populations.items():
        changed = [field for field in ("settings_revision", "scene_revision", "camera_revision", "project_generation", "renderer_id", "width", "height")
                   if len({frame[field] for frame in population}) > 1]
        if identity_mode != "invalid" and len({frame.get("render_settings_identity") for frame in population}) > 1:
            changed.append("render_settings_identity")
        if changed:
            variations.append({"population": list(key), "changed_fields": changed})
        last_sample = 0
        for frame in population:
            if frame["sample_end"] > frame["sample_begin"]:
                if frame["sample_begin"] < last_sample:
                    variations.append({"population": list(key), "accumulation_reset_frame": frame["id"]})
                last_sample = frame["sample_end"]
    if require_static and (len(populations) != 1 or variations):
        errors.append("Static scene qualification requires one unchanged population without accumulation resets")
    instrumentation = session["manifest"].get("instrumentation", {})
    if require_static and instrumentation.get("tracy_connection_changed") == "true":
        errors.append("Tracy connection changed during the static capture")
    valid_gpu = [frame["gpu_elapsed_ms"] for frame in scene if frame["gpu_status"] == 0]
    metadata = session["manifest"].get("metadata", {})
    identity_ms = None
    if "identity_begin_ticks" in metadata and "identity_end_ticks" in metadata:
        identity_ms = (int(metadata["identity_end_ticks"]) - int(metadata["identity_begin_ticks"])) * scale
    return {"schema_version": 2, "kind": "tajs_capture_analysis", "passed": not errors, "errors": errors,
            "clock": {"name": session["clock_name"], "frequency": frequency, "domain": session["clock_domain"]},
            "requested_window_ms": (end - begin) * scale, "pretrigger_window_ms": (trigger - begin) * scale,
            "trigger_to_stop_ms": (end - trigger) * scale,
            "cpu_scope_semantics": "Elapsed wall time, not CPU busy time; parents and children overlap; exclusive subtracts recorded direct-child union only",
            "longest_cpu_scopes": sorted(rows, key=lambda row: row["inclusive_ms"], reverse=True)[:20],
            "longest_exclusive_wall_scopes": sorted(rows, key=lambda row: row["recorded_child_exclusive_wall_ms"], reverse=True)[:20],
            "cpu_aggregate": sorted(aggregates, key=lambda row: row["inclusive_sum_ms"], reverse=True)[:30],
            "explicit_waits": [row for row in aggregates if row["kind"] == 4],
            "thread_wall_coverage": [{"thread": thread, "instrumented_union_ms": interval_union(intervals) * scale,
                                       "explicit_wait_union_ms": interval_union(thread_waits[thread]) * scale}
                                      for thread, intervals in thread_intervals.items()],
            "scene_frames": len(scene), "scene_gpu_elapsed_sum_ms": sum(valid_gpu), "scene_frame_checks": stage_checks,
            "scene_populations": len(populations), "workload_variations": variations, "identity_worker_elapsed_ms": identity_ms,
            "render_settings_identity_mode": identity_mode,
            "source_revision": metadata.get("source_revision"), "driver": metadata.get("driver"),
            "qualification_limit": "No FPS/display claim, no GPU execution, no cache reset; exact A/B eligibility still requires the native comparator"}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session", type=Path)
    parser.add_argument("--expect-scene-frames", type=int)
    parser.add_argument("--expect-samples", type=int)
    parser.add_argument("--expect-size", help="Exact render extent, e.g.320x240")
    parser.add_argument("--require-static", action="store_true")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args(argv)
    size = tuple(int(value) for value in args.expect_size.lower().split("x")) if args.expect_size else None
    if size is not None and (len(size) != 2 or min(size) <= 0):
        raise ValueError("Expected positive WIDTHxHEIGHT")
    path = args.session / "session.json" if args.session.is_dir() else args.session
    result = analyze(read_json(path), args.expect_scene_frames, size, args.expect_samples, args.require_static)
    result["source"] = str(path.resolve())
    if args.output:
        write_new(args.output, result)
        print(json.dumps({key: result[key] for key in ("passed", "errors", "scene_frames", "scene_gpu_elapsed_sum_ms", "trigger_to_stop_ms")}))
    else:
        print(json.dumps(result, indent=2, allow_nan=False))
    return 0 if result["passed"] else 2


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"Capture analysis: {error}", file=sys.stderr)
        raise SystemExit(1)
