"""Run alternating CPU-only recorder/Tracy trials against one Windows executable."""
import argparse
import hashlib
import itertools
import json
from pathlib import Path
import statistics
import subprocess

MODES = ("control", "native", "tracy")
WORKLOADS = ("cpu_scope_pair", "cpu_scope_and_frame")
METRICS = ("producer_ns_per_iteration", "including_drain_ns_per_iteration")


def run(exe, capture, out, trial, mode, workload):
    trace = out / f"{trial:02}-{mode}.tracy"
    log = out / f"{trial:02}-{mode}-client.log"
    with log.open("wb") as stream:
        client = None
        if mode == "tracy":
            client = subprocess.Popen([capture, "-a", "127.0.0.1", "-o", trace],
                                      stdout=stream, stderr=stream, shell=False)
        try:
            proc = subprocess.run([exe, "--diagnostics-probe", "--overhead", mode, workload],
                                  shell=False, capture_output=True, encoding="utf-8", timeout=30)
            (out / f"{trial:02}-{mode}.stderr.txt").write_text(proc.stderr, encoding="utf-8")
            proc.check_returncode()
            result = json.loads(proc.stdout)
            if result["mode"] != mode or result["workload"] != workload or result["tracy_connected"] != (client is not None):
                raise ValueError(f"{mode}: unexpected observer state")
            if result.get("native_collection") != "synchronous":
                raise ValueError(f"{mode}: expected a synchronous native recorder; use the updated engine build")
            if client is not None:
                exit_code = client.wait(timeout=20)
                if exit_code != 0:
                    raise RuntimeError(f"Tracy capture client exited with status {exit_code}; see {log}")
                if not trace.is_file() or trace.stat().st_size == 0:
                    raise RuntimeError(f"No Tracy capture was written; see {log}")
        finally:
            if client is not None and client.poll() is None:
                client.kill()
                client.wait()
    (out / f"{trial:02}-{mode}.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def summarize(rounds):
    return {metric: {mode: statistics.median(statistics.median(round_[mode][metric]) for round_ in rounds)
                     for mode in MODES}
            for metric in METRICS}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--tracy-capture", type=Path, required=True, help="Local capture client matching the engine's Tracy version")
    parser.add_argument("--out", type=Path, required=True, help="New directory for trace and trial evidence")
    parser.add_argument("--trials", type=int, default=6)
    parser.add_argument("--workload", choices=WORKLOADS, action="append", help="Repeat to select more than one; default all")
    args = parser.parse_args()
    if not 6 <= args.trials <= 30 or args.trials % 6:
        parser.error("--trials must be a multiple of 6 from 6 to 30")
    exe, capture, out = args.exe.resolve(strict=True), args.tracy_capture.resolve(strict=True), args.out.resolve()
    if any(path.suffix.lower() != ".exe" or not path.is_file() for path in (exe, capture)):
        parser.error("--exe and --tracy-capture must name existing Windows executables")
    out.mkdir(parents=True, exist_ok=False)
    with exe.open("rb") as file:
        sha = hashlib.file_digest(file, "sha256").hexdigest()
    result = {"build_sha256": sha, "trials": args.trials, "workloads": {}}
    for workload in dict.fromkeys(args.workload or WORKLOADS):
        destination = out / workload
        destination.mkdir()
        rounds = [{mode: run(exe, capture, destination, trial, mode, workload) for mode in order}
                  for trial, order in zip(range(1, args.trials + 1), itertools.cycle(itertools.permutations(MODES)))]
        if len({item["checksum"] for round_ in rounds for item in round_.values()}) != 1:
            raise ValueError(f"{workload}: checksums differ between conditions")
        result["workloads"][workload] = {
            "median_trial_ns_per_iteration": summarize(rounds),
            "paired_delta_ns_per_iteration": {
                metric: {f"{a}_minus_{b}": statistics.median(
                    statistics.median(round_[a][metric]) - statistics.median(round_[b][metric]) for round_ in rounds)
                         for a, b in (("native", "control"), ("tracy", "native"), ("tracy", "control"))}
                for metric in METRICS}}
    (out / "summary.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
