"""Measure real editor Scene throughput on a repeatable camera motion with and without playback."""

import argparse
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import threading
import time


def summarize(rows, playing):
    if any(bool(row["animations_playing"]) != playing for row in rows):
        raise ValueError("Unexpected animation state during measurement")
    durations = [b["received_ms"] - a["received_ms"] for a, b in zip(rows, rows[1:])]
    elapsed = sum(durations)
    frames = rows[-1]["scene_frames"] - rows[0]["scene_frames"]
    if frames <= 0 or elapsed <= 0:
        raise ValueError("No Scene progress")
    result = dict(scene_frames=frames, elapsed_ms=elapsed, scene_fps=1000 * frames / elapsed,
                  presented=rows[-1]["presented"] - rows[0]["presented"],
                  players=rows[0]["animation_players"], playing=rows[0]["animations_playing"],
                  step_median_ms=statistics.median(durations),
                  step_p95_ms=sorted(durations)[math.ceil(len(durations) * .95) - 1])
    samples = [row["diagnostics"] for row in rows]
    if "viewport_animation_layout" in samples[0]:
        result.update(layout_samples=sum(s["viewport_animation_layout"] for s in samples),
                      total_samples=len(samples), sections=samples[-1]["viewport_sections"],
                      dynamic_sections=samples[-1]["viewport_dynamic_sections"])
    if "viewport_simulating" in samples[0] and any(bool(s["viewport_simulating"]) != playing for s in samples):
        raise ValueError("Unexpected Simulate state during measurement")
    if "viewport_cached_poses" in samples[0]:
        result["cached_pose_updates"] = samples[-1]["viewport_cached_poses"] - samples[0]["viewport_cached_poses"]
    # Multiple presentations may report the same last completed viewport frame.
    completed = {s["viewport_record_ns"]: s for s in samples if s.get("viewport_record_ns")}
    for metric, divisor in (("cadence_us", 1000), ("gpu_us", 1000), ("cpu_record_ns", 1e6)):
        values = [s["viewport_" + metric] / divisor for s in completed.values() if s.get("viewport_" + metric)]
        if values:
            result[metric.rsplit("_", 1)[0] + "_median_ms"] = statistics.median(values)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--scene", type=Path, default=Path("projects/Lab/Content/Levels/Lab.tscene"))
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--playing-only", action="store_true")
    parser.add_argument("--trace", action="store_true", help="Export the editor diagnostics session")
    parser.add_argument("--steps", type=int, default=60)
    parser.add_argument("--warmup", type=int, default=20)
    parser.add_argument("--timeout", type=float, default=420)
    args = parser.parse_args()
    if min(args.steps, args.warmup, args.timeout) <= 0 or args.steps % 2 or args.warmup % 2:
        parser.error("Use positive even step and warmup counts and a positive timeout")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    script = out / "motion.tsv"
    phases = ["playing"] if args.playing_only else ["playing", "paused"]
    commands = [] if args.playing_only else ["wait-state\tanimation_players\tgt\t0", "wait-state\tanimations_playing\teq\t0", "click\tviewport.simulate"]
    commands.append("wait-state\tanimations_playing\tgt\t0")
    commands.insert(0, "wait-state\tscene_frames\tgt\t0")
    for phase in phases:
        if phase == "paused":
            commands.extend(["click\tviewport.simulate", "wait-state\tanimations_playing\teq\t0"])
        commands.extend(f"camera-step\t0\t0\t0\t{.003 if i % 2 == 0 else -.003}\t0"
                        for i in range(args.steps + args.warmup))
        commands.append("remember\t" + phase + "\tscene_frames")
    script.write_text("\n".join(commands) + "\n", encoding="utf-8")
    rows = []
    cmd = [args.exe.resolve(strict=True), "--open", args.scene.resolve(), "--ui-script", script]
    if args.trace:
        cmd.extend(["--diagnostics-session", out / "trace"])
    first_frame_ms = None
    env = dict(os.environ, LOCALAPPDATA=str(out / "Profile"))
    start = time.perf_counter_ns() / 1e6
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env) as process:
        watchdog = threading.Timer(args.timeout, process.kill)
        watchdog.start()
        try:
            with (out / "editor.log").open("wb") as log:
                for line in process.stdout:
                    stamp = time.perf_counter_ns() / 1e6
                    log.write(line)
                    if line.startswith(b'{"op":'):
                        row = json.loads(line)
                        if first_frame_ms is None and row["scene_frames"] > 0:
                            first_frame_ms = stamp - start
                        if row["op"] in ("camera-step", "remember"):
                            rows.append(dict(row, received_ms=stamp))
            if process.wait():
                raise RuntimeError(f"Editor failed or timed out, see {out / 'editor.log'}")
        finally:
            watchdog.cancel()
    (out / "steps.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
    count = args.steps + args.warmup + 1
    if len(rows) != len(phases) * count:
        raise ValueError("Missing camera steps")
    result = {phase: summarize(rows[i * count + args.warmup:(i + 1) * count], phase == "playing")
              for i, phase in enumerate(phases)}
    result["first_scene_report_ms"] = first_frame_ms
    report = json.dumps(result, indent=2)
    (out / "summary.json").write_text(report, encoding="utf-8")
    print(report)


if __name__ == "__main__":
    main()
