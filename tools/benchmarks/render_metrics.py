"""Summarize repeated native renderer measurements and compare linear captures."""

import math
from pathlib import Path
import statistics

from lab import read_pfm, rgb_error
from motion import distribution


_GROUPS = ("cpu_ms", "gpu_ms", "memory_bytes", "counters")
_PHASES = ("cold", "warm", "warmup", "steady", "changing")


def _validate(run):
    previous = 0
    for frame in run:
        if frame["phase"] not in _PHASES:
            raise ValueError(f"Unknown benchmark phase {frame['phase']!r}.")
        if frame.get("generated", False):
            raise ValueError("A generated frame cannot stand in for a renderer submission.")
        if "submission_id" in frame:
            submission = frame["submission_id"]
            if type(submission) is not int or submission <= previous:
                raise ValueError("Expected distinct renderer submissions in increasing order.")
            previous = submission
        for group in _GROUPS:
            for name, value in frame[group].items():
                if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
                    raise ValueError(f"Invalid {group}.{name} sample {value!r}.")
        if not frame["cpu_ms"] or frame["gpu_ms"].get("frame", 0) <= 0:
            raise ValueError("Missing CPU measurements or unresolved GPU frame interval.")


def _repeated_metric(samples):
    # An absent stage contributes no active sample. Preserve run positions so
    # consumers can distinguish a fully cached lap from a fast execution.
    medians = [statistics.median(values) if values else None for values in samples]
    active = [median for median in medians if median is not None]
    pooled = [value for values in samples for value in values]
    return {
        **distribution(pooled),
        "min": min(pooled),
        "stddev": statistics.stdev(pooled) if len(pooled) > 1 else None,
        "run_medians": medians,
        "run_median_stddev": statistics.stdev(active) if len(active) > 1 else None,
    }


def summarize(runs):
    """Pool equal-length repetitions by phase, keeping all warmup costs separate.

    The native gpu_ms.frame interval is authoritative. Stage timings may overlap.
    Missing counters and inactive stages are omitted by the recorder.
    """
    if not runs or not runs[0]:
        raise ValueError("Expected at least one measured frame.")
    sequence = [frame["phase"] for frame in runs[0]]
    for run in runs:
        _validate(run)
        if [frame["phase"] for frame in run] != sequence:
            raise ValueError("Benchmark phase sequence changed between runs.")

    result = {}
    for phase in dict.fromkeys(sequence):
        batches = [[frame for frame in run if frame["phase"] == phase] for run in runs]
        summary = {"frames": len(batches[0]) * len(runs), "runs": len(runs)}
        for group in _GROUPS:
            metrics = {key for batch in batches for frame in batch for key in frame[group]}
            summary[group] = {
                key: _repeated_metric([[frame[group][key] for frame in batch if key in frame[group]] for batch in batches])
                for key in sorted(metrics)
            }
        result[phase] = summary
    return result


def compare_linear(reference: Path, candidate: Path, size: tuple[int, int]) -> dict:
    """Compare RGB radiance, including signed drift of the image-wide mean."""
    resolution = f"{size[0]}x{size[1]}"
    expected = read_pfm(reference, resolution)
    # Native-resolution deterministic replays are usually byte identical.
    # Validate the reference as usual and skip a second decode and RGB loop.
    if reference.read_bytes() == candidate.read_bytes():
        baseline = statistics.fmean(expected)
        return dict(linear_rgb_mae=0., linear_rgb_rmse=0., linear_rgb_max_abs_error=0.,
                    linear_rgb_relative_rmse=0. if baseline else None, reference_rgb_mean=baseline,
                    candidate_rgb_mean=baseline, relative_energy_change=0. if baseline else None, exact=True)
    observed = read_pfm(candidate, resolution)
    errors = rgb_error(expected, observed)
    baseline = statistics.fmean(expected)
    actual = statistics.fmean(observed)
    return {
        **errors,
        "reference_rgb_mean": baseline,
        "candidate_rgb_mean": actual,
        "relative_energy_change": (actual - baseline) / baseline if baseline else None,
        "exact": errors["linear_rgb_max_abs_error"] == 0,
    }
