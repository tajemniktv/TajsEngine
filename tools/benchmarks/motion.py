"""Measure completed offscreen frames on generated fixtures or imported Lab geometry."""

import argparse
from collections import Counter
from contextlib import nullcontext
from datetime import datetime, timezone
import hashlib
import heapq
import json
import math
from pathlib import Path
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile

from lab import ROOT, build_fingerprint, capture, image_size, read_pfm, rgb_error, sha256, snapshot, validate_stage_timings


FIXTURES = {
    "hillside": (ROOT / "cmake-build-clang-development/tests/hillside/Hillside.tproject", "Content/Scenes/Main.tscene"),
    "cornell": (ROOT / "cmake-build-clang-development/tests/rendering/Lab.tproject", "Content/Levels/Cornell.tscene"),
}

LAB = ROOT / "projects/Lab/Lab.tproject"
GEOMETRY = {
    "intel-sponza": (LAB, "Content/Imported/IntelSponza/NewSponza_Main_Yup_003/NewSponza_Main_Yup_003.tscene"),
    "hidden-alley": (LAB, "Content/Imported/HiddenAlley/ph_hidden_alley/ph_hidden_alley.tscene"),
    "lab-chess": (LAB, "Content/Levels/Lab.tscene"),
    "chess-dolly": (LAB, "Content/Levels/Lab.tscene"),
    "box-close": (LAB, "Content/Imported/glTF/Box/Box.tscene"),
    "rock-ring": (LAB, "Content/Imported/glTF/NodePerformanceTest/NodePerformanceTest.tscene"),
    "verdant-trail": (LAB, "Content/Imported/VerdantTrail/verdant_trail/verdant_trail.tscene"),
    "moon": (LAB, "Content/Imported/Moon/ph_moon/ph_moon.tscene"),
}


def geometry_pose(name, step):
    """Reproduce the short turn, sweep wider, translate, cut back and repeat."""
    if name in ("chess-dolly", "box-close", "rock-ring"):
        # Travel out and back across detail thresholds, including the same
        # endpoint for image comparison. Positive pitch looks upwards.
        angle = math.tau * ((step % 240) / 240)
        side = math.sin(angle)
        travel = .5 * (1 - math.cos(angle))
        if name == "box-close":
            return [.27 * side, .27, -1.65 + .52 * travel, -.19 * side, -.12 + .07 * side]
        if name == "rock-ring":
            x = 624 - 485 * travel
            y = 260 - 246 * travel
            return [x, y, 65 * side, -math.pi / 2 - .25 * side, -math.atan2(y, x)]
        return [.92 + 2.5 * side, 23.49 + 8 * travel, -32.12 - 12 * travel,
                -.22 * side, -.56 + .09 * side]
    if name == "intel-sponza":
        angle = math.tau * ((step % 240) / 240)
        return [5 * math.cos(angle), 1.65, .5 * math.sin(angle), -math.pi / 2 + .75 * math.sin(angle), .15]
    if name == "lab-chess":
        side = math.sin(math.tau * ((step % 60) / 60))
        return [.92 + .08 * side, 23.49, -32.12 + .05 * side, .56 * side, -.56 + .1 * side]
    if name == "verdant-trail":
        # A continuous loop from the imported camera. Revisit the same
        # footprint after a lateral sweep to exercise mip eviction.
        angle = math.tau * ((step % 120) / 120)
        side = math.sin(angle)
        return [.154 + .35 * side, .468, -1.905 + .55 * (1 - math.cos(angle)),
                .294 + .61 * side, .094 + .11 * math.sin(2 * angle)]
    i = step % 256
    if name == "hidden-alley":
        x, y, z, yaw, pitch = -0.072, 1.3, -4.425, 0., 0.
        short = min(i, 65)
        yaw += .004 * (30 - abs(short % 60 - 30))
        wide = min(max(i - 65, 0), 50)
    elif name == "moon":
        x, y, z, yaw, pitch = 16.505, -1.430, -7.075, -1.0786, -.01917
        yaw += .004 * min(i, 24)
        wide = min(max(i - 24, 0), 91)
    else:
        raise ValueError(f"Unknown geometry fixture {name}")
    # Return through the same positions, then teleport back at the loop boundary.
    x += .01 * max(0, 70 - abs(i - 185))
    return [x, y, z, yaw + wide * .011, pitch + wide * .002]


def spikes(values):
    result = {}
    for limit in (16.67, 33.33, 50, 100):
        count = longest = streak = 0
        recoveries = []
        for index, value in enumerate(values):
            if streak and value <= limit:
                recoveries.append(index)
            streak = streak + 1 if value > limit else 0
            longest = max(longest, streak)
            count += value > limit
        result[str(limit)] = {"frames": count, "longest_run": longest, "recovery_indices": recoveries,
                              "unrecovered_tail": streak, "excess_ms": math.fsum(v - limit for v in values if v > limit)}
    return result


def pose(name, t):
    # Absolute metres and radians, +Z forward. Keep camera speed independent of the host.
    if name == "hillside":
        return [0.25, 1.64, -11 + 16 * t, 0.18 * math.sin(math.tau * t), 0.045]
    if name != "cornell":
        raise ValueError(f"Unknown motion fixture {name}")
    x = 1.8 * t - 0.9
    z = -5.9 + 3.2 * t
    return [x, 1.35, z, math.atan2(-x, -z), 0]


def distribution(values):
    if not values or any(type(v) not in (int, float) or not math.isfinite(v) or v < 0 for v in values):
        raise ValueError("Missing or invalid timing in the measured interval.")
    ordered = sorted(values)
    return {"count": len(values), "p50": statistics.median(values),
            "p95": ordered[math.ceil(0.95 * len(values)) - 1],
            "p99": ordered[math.ceil(0.99 * len(values)) - 1], "max": ordered[-1]}


def page_quality_metrics(captures, warmups):
    """Count reduced-quality frames separately from upload and cooking activity."""
    pages = [frame["route_sample"]["detail_pages"] for frame in captures[warmups:]]
    for sample in pages:
        counts = [sample[key] for key in ("partial_pages", "degraded", "resident", "requested", "over_budget")]
        if (any(type(n) is not int or n < 0 for n in counts)
                or not sample["partial_pages"] <= sample["degraded"] <= sample["resident"]
                or sample["resident"] + sample["over_budget"] != sample["requested"]):
            raise ValueError("Inconsistent detail page counts")
        if sample["fully_resident"] and (sample["degraded"] or sample["over_budget"]):
            raise ValueError("Fully resident detail pages include degraded or unfunded ranges")
    return {
        "partial_frames": sum(bool(p["partial_pages"]) for p in pages),
        "degraded_frames": sum(bool(p["degraded"]) for p in pages),
        "unfunded_frames": sum(bool(p["over_budget"]) for p in pages),
        "peak_partial_pages": max(p["partial_pages"] for p in pages),
        "peak_degraded_pages": max(p["degraded"] for p in pages),
        "endpoint": pages[-1],
    }


def mip_gap_inputs(mips, index):
    row = {key: mips.get(key) for key in ("streamed", "coarser_than_requested", "gpu_budget_blocked",
                                          "gpu_admission_blocked", "gpu_over_budget_bytes", "memory_pressure")}
    for key, value in row.items():
        expected = bool if key == "memory_pressure" else int
        if value is not None and (type(value) is not expected or value < 0):
            raise ValueError(f"Invalid {key} at pose {index}.")
    if (row["coarser_than_requested"] is not None and row["streamed"] is not None
            and row["coarser_than_requested"] > row["streamed"]):
        raise ValueError(f"Too many coarse products at pose {index}.")
    return row


def mip_gaps(captures, warmups, trace):
    """Track intervals trailing the current view request. Demand can change while a gap closes."""
    changes = {event["pose"] for event in trace}
    gaps = []
    previous = None
    active = None
    for index in range(max(0, warmups - 1), len(captures)):
        mips = captures[index]["material_mips"]
        row = mip_gap_inputs(mips, index)
        if None in row.values() or not mips.get("mip_policy"):
            return None
        configuration = (mips["mip_policy"], row["streamed"])
        count = row["coarser_than_requested"]
        if previous is not None and (index in changes or previous[0] != configuration):
            if active:
                active["end"] = "configuration_change"
                active = None
            previous = None
        if active and not count:
            active.update(end="zero_gap", zero_gap_pose=index)
            active = None
        if index >= warmups and count:
            if active is None:
                motion = None
                if index:
                    old, new = captures[index - 1]["camera"], captures[index]["camera"]
                    motion = dict(translation_m=math.dist(new["position_m"], old["position_m"]),
                                  yaw_rad=new["yaw_rad"] - old["yaw_rad"], pitch_rad=new["pitch_rad"] - old["pitch_rad"])
                active = dict(first_pose=index, first_products=count, previous_products=previous[1] if previous else None,
                              entry_motion=motion, end="route_end", zero_gap_pose=None,
                              peak_products=count, peak_pose=index, pressure_or_denial_frames=0)
                gaps.append(active)
            active.update(last_pose=index, last_products=count)
            if count > active["peak_products"]:
                active.update(peak_pose=index, peak_products=count)
            active["pressure_or_denial_frames"] += any(row[key] for key in (
                "memory_pressure", "gpu_budget_blocked", "gpu_admission_blocked", "gpu_over_budget_bytes"))
        previous = configuration, count
    return gaps


def cooking_metrics(captures, warmups, initial):
    samples = [frame["route_sample"] for frame in captures]
    pending = [s["detail_pages"]["pending_sources"] for s in samples]
    transitions = [i for i, count in enumerate(pending) if (pending[i - 1] if i else initial) > count]
    return {
        "pending_at_publication": initial,
        "pending_at_first_draw": pending[0],
        "pending_at_endpoint": pending[-1],
        "measured_pending_frames": sum(count > 0 for count in pending[warmups:]),
        "progress": [dict(draw_index=i, pending=pending[i], warmup=i < warmups,
                          draw_wait_ms=samples[i]["draw_wait_ms"]) for i in transitions],
    }


def chart_metrics(captures, warmups):
    """Keep initial work out of the cost of republishing an already visible mesh."""
    groups = {"warmup": [], "publication": [], "other": []}
    for index, frame in enumerate(captures):
        sample = frame["route_sample"]
        mips = frame["material_mips"]
        counters = [mips.get(key) for key in ("chart_builds", "chart_vertices", "chart_cache_hits")]
        elapsed = mips.get("chart_build_ms")
        publications = sample.get("geometry_updates", {}).get("publications")
        if None in (*counters, elapsed, publications):
            return None
        if (any(type(n) is not int or n < 0 for n in (*counters, publications))
                or type(elapsed) not in (int, float) or not math.isfinite(elapsed) or elapsed < 0
                or not counters[0] and (counters[1] or elapsed)):
            raise ValueError(f"Invalid material chart work at pose {index}.")
        group = "warmup" if index < warmups else "publication" if publications else "other"
        groups[group].append((index, mips, sample["draw_wait_ms"]))
    result = {}
    for group, rows in groups.items():
        if not rows:
            continue
        peak = max(rows, key=lambda row: row[1]["chart_build_ms"])
        result[group] = {
            "frames": len(rows),
            "build_frames": sum(bool(m["chart_builds"]) for _, m, _ in rows),
            "meshes_built": sum(m["chart_builds"] for _, m, _ in rows),
            "vertices": sum(m["chart_vertices"] for _, m, _ in rows),
            "cache_hits": sum(m["chart_cache_hits"] for _, m, _ in rows),
            "build_ms": distribution([m["chart_build_ms"] for _, m, _ in rows]),
            "peak_build_pose": peak[0] if peak[1]["chart_builds"] else None,
            "draw_wait_ms": distribution([elapsed for _, _, elapsed in rows]),
        }
    return result


def linear_grid(pixels, source, output):
    """Pixel-center bilinear comparison on the common display grid, before tone mapping."""
    if source == output:
        return pixels
    from array import array
    sw, sh = map(int, source.split("x"))
    w, h = map(int, output.split("x"))

    def axis(before, after):
        for i in range(after):
            v = max(0., min(before - 1., (i + .5) * before / after - .5))
            yield int(v), min(int(v) + 1, before - 1), v - int(v)

    columns = list(axis(sw, w))
    result = array("f")
    for first, last, fy in axis(sh, h):
        row = [(1 - fy) * pixels[first * sw * 3 + i] + fy * pixels[last * sw * 3 + i] for i in range(sw * 3)]
        for left, right, fx in columns:
            for c in range(3):
                result.append((1 - fx) * row[3 * left + c] + fx * row[3 * right + c])
    return result


def endpoint_error(reference, candidate, size):
    """Distinguish isolated high-radiance differences from broad geometry changes."""
    width, height = map(int, size.split("x"))
    if len(reference) != width * height * 3:
        raise ValueError("Reference RGB dimensions disagree with the capture")
    metrics = rgb_error(reference, candidate)
    largest = []
    total = changed = 0
    for i in range(0, len(reference), 3):
        dr = candidate[i] - reference[i]
        dg = candidate[i + 1] - reference[i + 1]
        db = candidate[i + 2] - reference[i + 2]
        squared = dr * dr + dg * dg + db * db
        if not squared:
            continue
        changed += 1
        total += squared
        if len(largest) < 100:
            heapq.heappush(largest, (squared, i))
        elif squared > largest[0][0]:
            heapq.heapreplace(largest, (squared, i))
    worst = None
    if largest:
        _, offset = max(largest)
        row, x = divmod(offset // 3, width)
        # Native PFM rows start at the bottom. Report viewport coordinates.
        worst = dict(x=x, y=height - row - 1, reference=list(reference[offset:offset + 3]),
                     candidate=list(candidate[offset:offset + 3]))
    return dict(metrics, changed_pixels=changed, worst_pixel=worst,
                top_100_squared_error_fraction=min(1., math.fsum(v for v, _ in largest) / total) if total else None)


def summarize(captures, poses, warmups, technique):
    if not 0 <= warmups < len(captures):
        raise ValueError("Expected at least one measured pose after warmup.")
    previous_frame = previous_submission = 0
    adapter = captures[0]["route_sample"]["adapter_luid"]
    stage_keys = captures[0]["stages"].keys()
    for index, (frame, pose_values) in enumerate(zip(captures, poses, strict=True)):
        camera = frame["camera"]
        actual = [*camera["position_m"], camera["yaw_rad"], camera["pitch_rad"]]
        # Capture serializes native float poses. At larger world coordinates
        # two decimal representations of one float can differ by micrometres.
        if len(actual) != 5 or not all(type(a) in (int, float) and math.isfinite(a)
                   and (math.isclose(a, b, abs_tol=2e-6) or struct.pack("f", a) == struct.pack("f", b))
                   for a, b in zip(actual, pose_values, strict=True)):
            raise ValueError(f"Unexpected camera pose at frame {index}.")
        sample = frame["route_sample"]
        if (not isinstance(adapter, list) or sample["adapter_luid"] != adapter or len(adapter) != 2
                or any(type(n) is not int for n in adapter)):
            raise ValueError(f"Invalid or changed adapter at frame {index}.")
        if frame["stages"].keys() != stage_keys:
            raise ValueError(f"Stage inventory changed at frame {index}.")
        validate_stage_timings(frame["stages"])
        path = frame.get("transport", {}).get("effective") == "path"
        stage = "reference" if path else "lighting"
        product = frame["stages"].get(stage, {})
        cached_warmup = path and index < warmups and product.get("cached")
        if (type(sample["frame_id"]) is not int or sample["frame_id"] <= previous_frame
                or type(sample["submission_id"]) is not int or sample["submission_id"] <= previous_submission
                or frame["output"] != "lighting" or frame["technique"] != technique
                or not (product.get("executed") or cached_warmup)):
            raise ValueError(f"Expected a fresh {technique} lighting submission at frame {index}.")
        previous_frame, previous_submission = sample["frame_id"], sample["submission_id"]
    frames = captures[warmups:]
    samples = [frame["route_sample"] for frame in frames]
    result = {key: distribution([sample[key] for sample in samples])
              for key in ("gpu_ms", "cpu_record_ms", "draw_wait_ms")}
    if any(sample["gpu_ms"] == 0 or sample["draw_wait_ms"] == 0 for sample in samples):
        raise ValueError("A measured draw has no elapsed GPU or wall time.")
    result["spikes_ms"] = {key: spikes([sample[key] for sample in samples])
                           for key in ("gpu_ms", "cpu_record_ms", "draw_wait_ms")}
    worst = max(range(len(samples)), key=lambda i: samples[i]["draw_wait_ms"])
    result["worst_draw"] = {"step": worst + 1, "pose": poses[warmups + worst], "sample": samples[worst]}
    result["gpu_stage_ms"] = {}
    for stage in frames[0]["stages"]:
        executed = [frame["stages"][stage] for frame in frames if frame["stages"][stage]["executed"]]
        if executed:
            result["gpu_stage_ms"][stage] = distribution([s["milliseconds"] for s in executed])
    intervals = {}
    for sample in samples:
        for record in sample.get("geometry_intervals", []):
            intervals.setdefault((record["stage"], record["label"]), []).append(record)
    result["geometry_intervals"] = [
        {"stage": stage, "label": label,
         **{key: distribution([row[key] for row in rows])
            for key in ("primitives", "vertex_invocations", "clip_input", "clip_output", "pixel_invocations", "passing_samples")}}
        for (stage, label), rows in intervals.items()
    ]
    sections = [sample["geometry_sections"] for sample in samples]
    result["geometry_sections"] = {
        key: distribution([row[key] for row in sections]) if all(key in row for row in sections) else None
        for key in sorted(set().union(*sections))
    }
    result["page_patch_frames"] = sum(sample["page_patch"] for sample in samples)
    result["geometry_cpu_ms"] = {}
    for key in ("select", "assemble", "publish"):
        active = [sample["geometry_cpu_ms"][key] for sample in samples if sample["geometry_cpu_ms"][key] != 0]
        if active:
            result["geometry_cpu_ms"][key] = distribution(active)
    uploads = [sample["visibility_upload"] for sample in samples]
    result["resident_geometry_views"] = distribution([upload["resident_views"] for upload in uploads])
    result["visibility_uploads"] = {}
    for mode in ("build", "patch", "reuse"):
        selected = [i for i, upload in enumerate(uploads)
                    if ("patch" if upload["patched"] else "build" if upload["header_bytes"] else "reuse") == mode]
        if not selected:
            continue
        result["visibility_uploads"][mode] = {
            "frames": len(selected),
            "meshes": sum(uploads[i]["meshes"] for i in selected),
            "payload_bytes": sum(uploads[i]["payload_bytes"] for i in selected),
            "header_bytes": sum(uploads[i]["header_bytes"] for i in selected),
            "cpu_record_ms": distribution([samples[i]["cpu_record_ms"] for i in selected]),
            "draw_wait_ms": distribution([samples[i]["draw_wait_ms"] for i in selected]),
        }
    result["adapter_luid"] = samples[0]["adapter_luid"]
    result["provider_changes"] = [{"frame": i, "providers": frame["providers"]}
                                  for i, frame in enumerate(frames)
                                  if i == 0 or frame["providers"] != frames[i - 1]["providers"]]
    for key in ("terrain_chunks", "terrain_triangles"):
        values = [sample[key] for sample in samples]
        result[key] = {"min": min(values), "max": max(values)}
    return result


def asset_digest(directory, cache=None):
    digest = hashlib.sha256()
    for folder in ("Packs", "Sources"):
        for path in sorted((directory / folder).rglob("*")):
            if path.is_file():
                digest.update(path.relative_to(directory).as_posix().encode())
                stat = path.stat()
                key = (path, stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns)
                value = cache.get(key) if cache is not None else None
                if value is None:
                    value = sha256(path)
                    if path.suffix == ".pack" and path.stem != value:
                        raise ValueError(f"Pack content does not match its identity: {path}")
                    if cache is not None:
                        cache[key] = value
                digest.update(bytes.fromhex(value))
    return digest.hexdigest()


def pair_statistics(pairs, metrics=("gpu_ms", "draw_wait_ms", "cpu_record_ms")):
    """Negative deltas mean the candidate run took less time. Scope is assessed separately."""
    result = {}
    for metric in metrics:
        for percentile in ("p50", "p95", "p99", "max"):
            control = [row["control"][metric][percentile] for row in pairs]
            candidate = [row["candidate"][metric][percentile] for row in pairs]
            delta = [b - a for a, b in zip(control, candidate, strict=True)]
            result[f"{metric}.{percentile}"] = {
                "control_median": statistics.median(control), "candidate_median": statistics.median(candidate),
                "control_stddev": statistics.pstdev(control), "candidate_stddev": statistics.pstdev(candidate),
                "paired_delta": delta, "median_delta": statistics.median(delta),
                "improved_pairs": sum(value < 0 for value in delta),
            }
    return result


def geometry_settings(control, enabled):
    settings = {"gpu_geometry": enabled}
    if control == "source":
        settings.update(mesh_paging_enabled=enabled, static_mesh_lod_enabled=enabled, mesh_cluster_culling=enabled)
    return settings


RAY_COUNTS = ("ray_queries", "ray_any_hit_queries", "ray_blockers")


def geometry_observations(captures, warmups):
    """Keep enough evidence to compare the same measured pose across both processes."""
    for pose_index, frame in enumerate(captures[warmups:], warmups):
        def count(source, key):
            value = source.get(key)
            if value is not None and (type(value) is not int or value < 0):
                raise ValueError(f"Invalid {key} at pose {pose_index}.")
            return value

        def flag(source, key):
            value = source.get(key)
            if value is not None and type(value) is not bool:
                raise ValueError(f"Invalid {key} at pose {pose_index}.")
            return value

        sample = frame["route_sample"]
        demand = sample.get("geometry_demand") or {}
        sections = sample["geometry_sections"]
        detail = sample.get("detail_pages", {})
        effective = frame["effective_settings"]
        mips = frame["material_mips"]
        routing = {key: count(sections, key) for key in ("paged", "dense", "recovered", "admission")}
        pages = {key: count(detail, key) for key in
                 ("pending_sources", "pages", "requested", "admitted", "resident", "partial_pages", "degraded", "over_budget",
                  "unmet_pages", "recovery_growth_bytes", "backing_denied", "row_denied", "device_denied")}
        pages.update({key: flag(detail, key) for key in ("fully_resident", "feedback_overflow")})
        material = mip_gap_inputs(mips, pose_index)
        material.update({key: count(mips, key) for key in ("effective_kib", "pinned", "pending", "resident_bytes",
                                                          "requested_bytes", "deferred", "pressure_reduced", "pending_bytes")})
        # Matching totals can conceal a coverage alias or an ineligible
        # product on just one arm. Missing reasons are unknown, even when
        # both captures omitted them.
        pins = mips.get("pin_counts")
        if pins is not None and (not isinstance(pins, dict)
                                 or any(not key or type(n) is not int or n <= 0 for key, n in pins.items())
                                 or sum(pins.values()) != material["pinned"]):
            raise ValueError(f"Invalid pin counts at pose {pose_index}.")
        material["pin_counts"] = pins
        # With no stream, zeroed level fields do not establish any sampled mip.
        if material["streamed"]:
            material.update({key: count(mips, key) for key in ("requested_mip", "merged_mip", "admitted_mip", "resident_mip")})
        # These counters include publication. Pose zero has no prior sample to subtract.
        previous = captures[pose_index - 1]["material_mips"] if pose_index else {}
        transfers = {}
        for key in ("uploaded_bytes", "copied_bytes", "reused_bytes", "stale"):
            before, after = count(previous, key), count(mips, key)
            transfers[key] = None if None in (before, after) else after - before
            if transfers[key] is not None and transfers[key] < 0:
                raise ValueError(f"Invalid {key} at pose {pose_index}.")
        # summarize validates that every required pass was either executed or cached.
        stages = {name: "inactive" if not stage["required"] else "cached" if stage["cached"] else "executed"
                  for name, stage in frame["stages"].items()}
        yield {
            "pose": pose_index, "geometry_provider": demand.get("provider"), "camera": demand.get("camera"),
            "shadows": demand.get("shadows"), "rays": demand.get("rays"), "geometry_sections": routing,
            "detail_pages": pages, "material_mips": material, "material_transfers": transfers,
            "material_footprint_requests": count(mips, "requests"), "stages": stages,
            # Selection, submission and optional pipeline statistics are
            # different observations. Never infer a GPU draw from a page.
            "mesh_lod": sample.get("mesh_lod"), "page_levels": frame.get("mesh_residency", {}).get("levels"),
            "geometry_updates": sample.get("geometry_updates"),
            "geometry_submissions": sample.get("geometry_submissions"),
            "geometry_intervals": sample.get("geometry_intervals"),
            "ray_instrumented": flag(sample, "ray_instrumented"), "ray_counter_stage": sample.get("ray_counter_stage"),
            **{key: count(sample, key) for key in RAY_COUNTS},
            # Equal map counts can hide different missing lights, faces or page masks.
            "shadow_work": frame.get("shadow_work"),
            # Frame and publication numbers are local to each process.
            "shadow_receiver": {key: value for key, value in frame.get("shadow_receiver", {}).items()
                                if key not in ("frame", "scene_revision")},
            "shadow_lights": {key: flag(frame.get("capabilities", {}), key)
                              for key in ("has_shadow_casting_sun", "has_local_shadow_lights")},
            "material_sampling_policy": {**(effective.get("material_sampling_policy") or {}),
                                         "mip_policy": mips.get("mip_policy"), "full_chain_reader": mips.get("full_chain_reader")},
            "primary_material_sampling": effective.get("primary_material_sampling"),
            "providers": frame["providers"], "fallback_reasons": frame["fallback_reasons"],
            "denied_resources": frame["denied_resources"],
        }


def geometry_exposure(observations, cooking, instrumentation="timing"):
    """Keep publication routes separate from instrumented pipeline and depth counts."""
    def active(group, *keys):
        if any(row[group][key] is None for row in observations for key in keys):
            return None
        return sum(any(row[group][key] for key in keys) for row in observations)

    def levels(key):
        if any(row["material_mips"]["streamed"] is None for row in observations):
            return None
        values = [row["material_mips"].get(key) for row in observations if row["material_mips"]["streamed"]]
        return [min(values), max(values)] if values and None not in values else None

    paged = active("geometry_sections", "paged")
    recovered = active("geometry_sections", "recovered")
    frames = len(observations)
    if paged is None or recovered is None:
        pages = "unknown"
    elif not paged:
        pages = "recovery_only" if recovered else "none"
    else:
        pages = "throughout" if paged == frames else "intermittent"
    # A final publication can be the most expensive draw even though nothing remains pending.
    finished = sum(not event["warmup"] and not event["pending"] for event in cooking["progress"])
    result = {"frames": frames, "page_routing": pages, "paged_frames": paged, "recovered_frames": recovered,
              "page_denial_frames": active("detail_pages", "backing_denied", "row_denied", "device_denied"),
              "feedback_overflow_frames": active("detail_pages", "feedback_overflow"),
              "dense_frames": active("geometry_sections", "dense"), "streamed_frames": active("material_mips", "streamed"),
              "pinned_frames": active("material_mips", "pinned"), "pending_mip_frames": active("material_mips", "pending"),
              "cooking_frames": cooking["measured_pending_frames"] + finished, "deferred_mip_frames": active("material_mips", "deferred"),
              "coarser_mip_frames": active("material_mips", "coarser_than_requested"),
              "finest_requested_mip_range": levels("requested_mip"), "finest_admitted_mip_range": levels("admitted_mip"),
              "finest_resident_mip_range": levels("resident_mip"),
              "geometry_demand": [], "mip_policy": [], "full_chain_readers": [], "missing": {}}
    result["shadow_stages"] = {
        name: dict(Counter(row["stages"].get(name, "unknown") for row in observations))
        for name in ("visibility", "shadow", "local_shadows", "local_shadow_mask")
    }
    result["sun_frames"] = active("shadow_lights", "has_shadow_casting_sun")
    result["local_shadow_light_frames"] = active("shadow_lights", "has_local_shadow_lights")
    if instrumentation == "geometry":
        counters = result["geometry_counters"] = {}
        for row in observations:
            measured = set()
            for record in row["geometry_intervals"] or []:
                stage = record["stage"]
                if row["stages"].get(stage) != "executed":
                    raise ValueError(f"Geometry interval for inactive {stage} at pose {row['pose']}.")
                totals = counters.setdefault(stage, dict(intervals=0, frames=0, primitives=0, passing_samples=0))
                totals["intervals"] += 1
                totals["frames"] += stage not in measured
                measured.add(stage)
                for key in ("primitives", "passing_samples"):
                    value = record[key]
                    if type(value) is not int or value < 0:
                        raise ValueError(f"Invalid {stage} {key} at pose {row['pose']}.")
                    totals[key] += value
            if row["providers"].get("primary", {}).get("effective") == "raster" and "depth_prepass" not in measured:
                result["missing"].setdefault("geometry_intervals.depth_prepass", row["pose"])
    for key in ("fallback_reasons", "denied_resources"):
        result[key] = dict(Counter(reason for row in observations for reason in row[key]))
    fallbacks = {}
    for row in observations:
        for name, provider in row["providers"].items():
            if provider.get("fallback"):
                key = (name, provider["requested"], provider["effective"], provider["fallback"])
                event = fallbacks.setdefault(key, dict(provider=name, **provider, frames=0, first_pose=row["pose"]))
                event["frames"] += 1
        demand = {key: row[key] for key in ("geometry_provider", "camera", "shadows", "rays")}
        policy = row["material_sampling_policy"] or {}
        if demand not in result["geometry_demand"]:
            result["geometry_demand"].append(demand)
        if policy.get("mip_policy") and policy["mip_policy"] not in result["mip_policy"]:
            result["mip_policy"].append(policy["mip_policy"])
        if policy.get("full_chain_reader") and policy["full_chain_reader"] not in result["full_chain_readers"]:
            result["full_chain_readers"].append(policy["full_chain_reader"])
        fields = {**demand, "mip_policy": policy.get("mip_policy"),
                  "primary_material_sampling": row["primary_material_sampling"], "providers": row["providers"]}
        for key, value in fields.items():
            if not value:
                result["missing"].setdefault(key, row["pose"])
        for key in ("material_footprint_requests", "mesh_lod", "page_levels", "geometry_updates",
                    "geometry_submissions", "geometry_intervals", "shadow_work"):
            if row[key] is None:
                result["missing"].setdefault(key, row["pose"])
        for group in ("geometry_sections", "detail_pages", "material_mips", "material_transfers", "shadow_lights"):
            for key, value in row[group].items():
                if value is None:
                    result["missing"].setdefault(f"{group}.{key}", row["pose"])
    result["provider_fallbacks"] = list(fallbacks.values())
    return result


def geometry_comparison(pair, observations, control):
    """Flag differences hidden by equal settings or equal totals, even on one intermediate pose."""
    reasons = []
    if control == "source":
        reasons.append("source control changes paging, simplification and cluster draws")
    for role in ("control", "candidate"):
        exposure = pair[role]["exposure"]
        if exposure["missing"]:
            reasons.append(f"{role} has incomplete observations")
        counters = exposure.get("geometry_counters", {})
        if "depth_prepass" in counters and not any(counters.get(stage, {}).get("passing_samples")
                                                   for stage in ("depth_prepass", "occlusion_culling")):
            reasons.append(f"{role} had no passing camera depth samples")
        if (role == "candidate" or control == "paged") and exposure["page_routing"] != "throughout":
            reasons.append(f"{role} page routing is {exposure['page_routing']}")
        if exposure["recovered_frames"]:
            reasons.append(f"{role} used exact recovery")
        if exposure["cooking_frames"]:
            reasons.append(f"{role} had pending geometry cooks")
        for event in exposure["provider_fallbacks"]:
            if event["provider"] in ("primary", "visibility", "output"):
                reasons.append(f"{role} {event['provider']} fell back at pose {event['first_pose']}")
        expected = "virtualized" if role == "candidate" else {"paged": "fixed_pages", "source": "exact_indexed"}[control]
        if any(row["geometry_provider"] != expected for row in exposure["geometry_demand"]):
            reasons.append(f"{role} demand did not consistently report {expected}")
    differences = {}
    for a, b in zip(observations["control"], observations["candidate"], strict=True):
        for key in a.keys() - {"geometry_provider", "pose"}:
            if a[key] != b[key] and key not in differences:
                left, right = a[key], b[key]
                if isinstance(left, dict) and isinstance(right, dict):
                    unchanged = {k for k in left.keys() & right.keys() if left[k] == right[k]}
                    left = {k: v for k, v in left.items() if k not in unchanged}
                    right = {k: v for k, v in right.items() if k not in unchanged}
                differences[key] = {"pose": a["pose"], "control": left, "candidate": right}
    return {"scope": "configuration" if reasons or differences else "matched_reported_controls",
            "reasons": reasons, "first_differences": dict(sorted(differences.items()))}


def paired_geometry(args, directory, name, project, relative_scene):
    # The caller owns a private snapshot. Each process starts a fresh renderer.
    pairs = []
    baseline = None
    # The snapshot is private. Check immutable files by identity during the
    # run and rehash all bytes before accepting the last pair.
    cache = {}
    for index in range(args.geometry_pairs):
        order = ["control", "candidate"] if index % 2 == 0 else ["candidate", "control"]
        pair = {"order": order}
        observations = {"control": [], "candidate": []}
        for role in order:
            enabled = role == "candidate"
            changes = geometry_settings(args.geometry_control, enabled)
            command = [args.exe, "--project", project]
            for key, value in changes.items():
                command.extend(["--set-render-setting", key, str(value).lower()])
            subprocess.run(command, timeout=args.timeout, check=True)
            folder = directory / f"{index + 1:02d}-{role}"
            folder.mkdir()
            run = measure_route(args, folder, name, project, relative_scene, asset_cache=cache,
                                pair_observations=observations[role])
            identity = {key: run[key] for key in ("assets_sha256", "route_sha256", "scene_manifest", "adapter_luid", "fixed_camera")}
            identity["settings"] = {k: v for k, v in run["project_render_settings"].items() if k not in changes}
            if args.instrumentation == "rays":
                identity["ray_counter_stage"] = run["throughput"]["ray_counter_stage"]
            if baseline is None:
                baseline = identity
            for key, value in identity.items():
                if value != baseline[key]:
                    raise ValueError(f"{folder} differs outside the selected geometry provider ({key})")
            if any(run["project_render_settings"][k] != v for k, v in changes.items()):
                raise ValueError(f"{folder} did not retain the requested geometry settings")
            if run["effective_gpu_geometry"] != [enabled]:
                raise ValueError(f"{folder} did not retain the selected GPU geometry setting throughout measurement")
            run["exposure"] = geometry_exposure(observations[role], run["geometry_cooking"], args.instrumentation)
            run["instrumentation"] = args.instrumentation
            pair[role] = run
            (folder / "summary.json").write_text(json.dumps(run, indent=2, allow_nan=False), encoding="utf-8")
            if args.instrumentation == "geometry":
                work = f"geometry counters {run['exposure']['geometry_counters']}"
            elif args.instrumentation == "rays":
                work = f"{run['throughput']['ray_counter_stage']} ray queries {run['throughput']['ray_queries']}"
            elif args.instrumentation == "receiver":
                probe = run["shadow_receiver"]
                work = f"receiver {probe['receiver']}, {probe['source']} {probe['ray_result']}, caster {probe['caster']}"
            else:
                work = f"GPU p99 {run['gpu_ms']['p99']:.3f} ms, draw p99 {run['draw_wait_ms']['p99']:.3f} ms"
            print(f"{folder.name} {work}, page routing {run['exposure']['page_routing']}, "
                  f"mip policy {run['exposure']['mip_policy']}", flush=True)
        comparison = geometry_comparison(pair, observations, args.geometry_control)
        pair["comparison"] = comparison
        if comparison["scope"] == "configuration":
            details = [*comparison["reasons"], *(f"{key} differs at pose {value['pose']}"
                       for key, value in comparison["first_differences"].items())]
            print(f"Pair {index + 1} compares configurations. " + ". ".join(details), flush=True)
        a, b = [read_pfm(Path(pair[r]["final_capture"]["artifacts"]["linear"]), args.size)
                for r in ("control", "candidate")]
        pair["endpoint_difference"] = endpoint_error(a, b, args.size)
        pairs.append(pair)
    if asset_digest(project.parent) != baseline["assets_sha256"]:
        raise ValueError("Geometry assets changed during paired runs")
    if args.instrumentation != "timing":
        return {"control_method": args.geometry_control, "pairs": pairs, "diagnostic_only": True,
                "timing_scope": "Diagnostic only. Instrumented draws are excluded from paired timing statistics."}
    return {"control_method": args.geometry_control, "pairs": pairs, "statistics": pair_statistics(pairs),
            "timing_scope": "Whole-route deltas only. Page counts describe routed sections. Mip ranges describe stream demand "
                            "and residency. Matching reported controls cannot establish identical work or image quality."}


def path_sweep(args, directory, project, relative_scene):
    """Fixed-camera sampling study. Every trial is a fresh native renderer."""
    scene = project.parent / relative_scene
    def ray_diagnostics(enabled):
        subprocess.run([args.exe, "--project", project, "--set-diagnostics-setting", "ray_counters",
                        str(enabled).lower()], check=True, timeout=args.timeout)

    # Reference always uses the ordinary shader. A counter variant may
    # change register pressure or floating-point results on a given driver.
    if args.instrumentation == "rays":
        ray_diagnostics(False)
    reference, _, frame = capture(args.exe, scene, directory / "reference", args.size, ["--linear"],
                                  ["--path-samples", str(args.path_sweep)], args.timeout)
    if (frame["output"] != "path-reference" or frame["samples_per_pixel"] != args.path_sweep
            or not reference["build"]["commit"]):
        raise ValueError("Incomplete path sweep reference.")
    if args.instrumentation == "rays":
        ray_diagnostics(True)
    camera = frame["camera"]
    pose_values = [*camera["position_m"], camera["yaw_rad"], camera["pitch_rad"]]
    image = Path(frame["artifacts"]["linear"])
    exact = read_pfm(image, args.size)
    if max(exact) == min(exact):
        raise ValueError("Uniform path reference.")
    result = {"reference": dict(reference, configuration=configuration_trace([frame]),
                                camera=camera, spp=args.path_sweep, sha256=sha256(image)), "trials": []}
    for scale, spp in ((1, 1), (.5, 1), (.5, 2), (1, 2)):
        folder = directory / f"scale-{scale}-spp-{spp}"
        folder.mkdir()
        subprocess.run([args.exe, "--project", project, "--set-render-setting", "path_scale", str(scale),
                        "--set-render-setting", "path_samples_per_frame", str(spp)], check=True, timeout=args.timeout)
        poses = [pose_values] * (args.frames + args.warmups)
        trial = measure_route(args, folder, "cornell", project, relative_scene, poses)
        for state in trial["configuration_trace"]:
            settings = state["configuration"]["effective_settings"]
            if (settings["path_seed"] != frame["effective_settings"]["reference_seed"]
                    or settings["path_max_bounces"] != frame["reference_bounces"]
                    or settings["path_scale"] != scale or settings["path_samples_per_frame"] != spp):
                raise ValueError("Path sweep diverged from the fixed seed, bounce count or sampling controls.")
        w, h = map(int, trial["linear_size"].split("x"))
        if trial["throughput"]["pixel_samples"] != w * h * spp * args.frames:
            raise ValueError("Path sweep pixel sample count does not match the selected grid and rate.")
        raw = read_pfm(Path(trial["final_capture"]["artifacts"]["linear"]), trial["linear_size"])
        trial["endpoint_difference"] = endpoint_error(exact, linear_grid(raw, trial["linear_size"], args.size), args.size)
        trial["comparison_grid"] = {"size": args.size, "filter": "none" if scale == 1 else "bilinear_linear_rgb"}
        end = json.loads(Path(trial["final_capture"]["capture_report"]).read_text(encoding="utf-8"))["scenes"][0]["captures"][-1]
        if end["camera"] != camera or end["samples_per_pixel"] != (args.frames + args.warmups) * spp:
            raise ValueError("Endpoint camera or accumulated samples changed during the path sweep.")
        trial.update(scale=scale, samples_per_frame=spp, accumulated_spp=end["samples_per_pixel"])
        result["trials"].append(trial)
        (folder / "summary.json").write_text(json.dumps(trial, allow_nan=False, indent=2), encoding="utf-8")
    return result


def run_route(args, output, name, project, relative_scene):
    directory = output / name
    directory.mkdir()
    if not args.setting and args.instrumentation == "project":
        return measure_route(args, directory, name, project, relative_scene)
    # Keep multi-GiB private Lab snapshots only for the lifetime of the capture.
    scratch_dir = tempfile.TemporaryDirectory(dir=directory) if name in GEOMETRY else nullcontext(directory)
    with scratch_dir as scratch:
        root = Path(scratch) / "project"
        if name in GEOMETRY:
            project, scenes = snapshot(project, root, include_sources=False, pack_cache=args.pack_cache)
            if relative_scene not in scenes:
                raise ValueError(f"Missing imported scene {relative_scene}")
        else:
            shutil.copytree(project.parent, root)
            project = root / project.name
        command = [str(args.exe), "--project", str(project)]
        if args.instrumentation != "project":
            diagnostics = {"enabled": True, "gpu_timestamps": True, "ray_counters": args.instrumentation == "rays",
                           "submission_counters": args.instrumentation == "geometry", "detailed_gpu": False}
            for key, value in diagnostics.items():
                command.extend(["--set-diagnostics-setting", key, str(value).lower()])
        for key, value in args.setting or []:
            command.extend(["--set-render-setting", key, value])
        subprocess.run(command, timeout=args.timeout, check=True)
        if args.path_sweep:
            return path_sweep(args, directory, project, relative_scene)
        if args.geometry_pairs:
            return paired_geometry(args, directory, name, project, relative_scene)
        return measure_route(args, directory, name, project, relative_scene)


def verify_extent(frame, output):
    sizes = frame["upscaling"]
    expected = output
    if frame["transport"]["effective"] == "path":
        effective = frame["effective_settings"]
        expected = [max(1, min(axis, math.floor((effective[key] or axis) * effective["path_scale"] + .5)))
                    for key, axis in zip(("path_width", "path_height"), output, strict=True)]
    if sizes["render_size"] != expected or sizes["display_size"] != output or sizes["provider"]:
        raise ValueError(f"Unexpected motion resolution {sizes}, expected {expected} rendered at {output} output.")


def verify_route_products(frames):
    """A motion route changes pose only, with one endpoint readback."""
    lens = None
    for index, frame in enumerate(frames):
        fixed = {key: value for key, value in frame["camera"].items()
                 if key not in ("position_m", "yaw_rad", "pitch_rad")}
        if lens is None:
            lens = fixed
        if lens != fixed:
            raise ValueError(f"Projection or fixed camera parameters changed at pose {index}.")
        if frame["transport"]["reference_override"] or frame["frame_generation_inputs"]["effective"]:
            raise ValueError(f"Unexpected reference override or frame generation at pose {index}.")
        if index + 1 < len(frames) and (any(frame["artifacts"].values()) or frame["linear_product"] is not None):
            raise ValueError(f"Unexpected intermediate readback at pose {index}.")
    endpoint = frames[-1]
    product = "raw_path_radiance" if endpoint["transport"]["effective"] == "path" else "composited_scene_radiance"
    if not endpoint["artifacts"]["linear"] or not endpoint["artifacts"]["display"] or endpoint["linear_product"] != product:
        raise ValueError(f"Expected display and {product} endpoint artifacts.")
    return lens


def configuration_trace(captures):
    """Preserve every fallback and effective change without duplicating long stable spans."""
    trace = []
    for index, frame in enumerate(captures):
        configuration = {key: frame[key] for key in (
            "authored_settings", "view_overrides", "requested_settings", "effective_settings",
            "inactive_settings", "capabilities", "denied_resources", "providers", "fallback_reasons")}
        configuration["render_size"] = frame["upscaling"]["render_size"]
        if not configuration["effective_settings"]:
            raise ValueError(f"Missing effective configuration at pose {index}.")
        if not trace or configuration != trace[-1]["configuration"]:
            trace.append({"pose": index, "configuration": configuration})
    return trace


def transport_rates(frames, instrumentation):
    samples = [frame["route_sample"] for frame in frames]
    elapsed = sum(s["gpu_ms"] for s in samples)
    if not elapsed > 0:
        raise ValueError("No elapsed GPU time for throughput.")
    counts = [s["pixel_samples"] for s in samples]
    if any(type(n) is not int or n < 0 or (f["transport"]["effective"] == "path" and n == 0)
           for f, n in zip(frames, counts, strict=True)):
        raise ValueError("Invalid pixel sample count for the active transport.")
    # A submission owns a single counter buffer. Changing its owner mid-route
    # invalidates a rate even when the total happens to stay the same.
    owners = set()
    totals = dict.fromkeys(RAY_COUNTS, 0)
    complete = True
    for index, (frame, sample) in enumerate(zip(frames, samples, strict=True)):
        stage = sample.get("ray_counter_stage")
        active = sample["ray_instrumented"]
        values = [sample.get(key) for key in RAY_COUNTS]
        if type(active) is not bool or not active and (stage is not None or any(v is not None for v in values)):
            raise ValueError(f"Invalid ray instrumentation at measured frame {index}.")
        if not active:
            complete = False
            continue
        if instrumentation in ("timing", "geometry", "receiver"):
            raise ValueError("Unexpected ray instrumentation.")
        if (stage not in ("reference", "reflections", "ao", "visibility")
                or not frame["stages"].get(stage, {}).get("executed")
                or (stage == "reference") != (frame["transport"]["effective"] == "path")):
            raise ValueError(f"Missing or invalid ray counter stage at measured frame {index}.")
        owners.add(stage)
        if all(v is None for v in values):
            complete = False
            continue
        if any(type(v) is not int or v < 0 for v in values) or not values[0] >= values[1] >= values[2]:
            raise ValueError(f"Invalid ray query or blocker count at measured frame {index}.")
        for key, value in zip(RAY_COUNTS, values, strict=True):
            totals[key] += value
    valid = complete and len(owners) == 1
    if instrumentation == "rays" and not valid:
        raise ValueError("Missing, overflowed or mixed-stage ray counters.")
    return {"scope": "sum of scene GPU intervals", "gpu_ms": elapsed,
            "pixel_samples": sum(counts), "msamples_per_second": sum(counts) / (1000 * elapsed),
            "ray_instrumented": bool(owners), "ray_counter_stage": next(iter(owners)) if len(owners) == 1 else None,
            **(totals if valid else dict.fromkeys(RAY_COUNTS)),
            "rays_per_second": totals["ray_queries"] * 1000 / elapsed if valid else None}


def atlas_metrics(captures, warmups):
    events = []
    for index, frame in enumerate(captures):
        update = frame["route_sample"]["geometry_updates"]
        # A publication can repack both the primary and pose atlases.
        counts = [update[key] for key in ("publications", "repacks", "upload_bytes", "gpu_copy_bytes", "peak_overlap_bytes")]
        if (any(type(n) is not int or n < 0 for n in counts) or update["repacks"] > 2 * update["publications"]
                or (not update["publications"] and any(counts))):
            raise ValueError(f"Inconsistent geometry publication at pose {index}.")
        if update["publications"]:
            events.append({"pose": index, **update, "last_action": frame["ray_atlas_update"]["action"],
                           "last_pose_action": frame["ray_pose_atlas_update"]["action"]})
    measured = [event for event in events if event["pose"] >= warmups]
    return {"events": events, "publications": sum(event["publications"] for event in measured),
            "repacks": sum(event["repacks"] for event in measured),
            "upload_bytes": sum(event["upload_bytes"] for event in measured),
            "gpu_copy_bytes": sum(event["gpu_copy_bytes"] for event in measured),
            "peak_replacement_bytes": max((event["peak_overlap_bytes"] for event in measured), default=0)}


def check_limits(result, limits):
    metrics = {"publications": result["atlas"]["publications"], "repacks": result["atlas"]["repacks"], "p95_ms": result["draw_wait_ms"]["p95"],
               "worst_ms": result["draw_wait_ms"]["max"],
               "peak_bytes": result["local_memory"]["sampled_peak_usage_bytes"],
               "peak_committed_bytes": result["committed_resources"]["peak_allocated_bytes"]}
    if not limits or not isinstance(limits, dict):
        raise ValueError("Provide nonempty motion limits.")
    failures = []
    for key, limit in limits.items():
        if key not in metrics or type(limit) not in (int, float) or not math.isfinite(limit) or limit < 0:
            raise ValueError(f"Invalid motion limit {key}={limit}")
        value = metrics[key]
        if not math.isfinite(value) or value < 0 or value > limit:
            failures.append(f"{key}={value} exceeds {limit}")
    if failures:
        raise ValueError(", ".join(failures))


def check_receiver(captures, request):
    for index, frame in enumerate(captures):
        if request is None or index + 1 != len(captures):
            if "shadow_receiver" in frame:
                raise ValueError(f"Unexpected shadow receiver at pose {index}.")
            continue
        probe = frame.get("shadow_receiver")
        if (not isinstance(probe, dict) or probe.get("scope") != "opaque_or_masked"
                or probe.get("pixel") != list(request[:2]) or probe.get("light_slot") != request[2]
                or probe.get("frame") != frame["route_sample"]["frame_id"]
                or any(type(value) is not int for value in (*probe["pixel"], probe["light_slot"], probe["frame"]))
                or not probe.get("source") or not probe.get("ray_result") or not {"receiver", "caster"} <= probe.keys()):
            raise ValueError(f"Missing or mismatched shadow receiver at pose {index}.")
        if frame["stages"].get("view_layers", {}).get("executed"):
            if type(probe.get("composited_entity")) is not int or probe["composited_entity"] < 0:
                raise ValueError(f"Missing composited entity for shadow receiver at pose {index}.")
        return probe


def measure_route(args, directory, name, project, relative_scene, fixed_poses=None, asset_cache=None, pair_observations=None):
    scene = project.parent / relative_scene
    if fixed_poses is not None:
        poses = fixed_poses
    elif name in GEOMETRY:
        poses = [geometry_pose(name, 0)] * args.warmups + [geometry_pose(name, i + 1) for i in range(args.frames)]
    else:
        poses = [pose(name, 0)] * args.warmups + [pose(name, (i + 1) / args.frames) for i in range(args.frames)]
    route = directory / "route.json"
    route.write_text(json.dumps(poses, allow_nan=False) + "\n", encoding="utf-8")
    digest = asset_digest(project.parent, asset_cache)
    settings = sha256(project)
    manifest = sha256(scene)
    route_digest = sha256(route)
    flags = ["--technique", args.technique, "--output", "lighting", "--linear"]
    if name in ("box-close", "intel-sponza") or args.benchmark_sun:
        flags.append("--benchmark-sun")
    if args.interactive_publication:
        flags.append("--interactive-publication")
    if args.shadow_receiver:
        flags.extend(["--shadow-receiver", ",".join(map(str, args.shadow_receiver))])
    record, report, final = capture(args.exe, scene, directory / "capture", args.size,
                                    [], flags, args.timeout, route=route)
    if (digest != asset_digest(project.parent, asset_cache) or settings != sha256(project)
            or manifest != sha256(scene) or route_digest != sha256(route)):
        raise ValueError(f"{name} inputs changed during capture.")
    summary = summarize(report["captures"], poses, args.warmups, args.technique)
    receiver = check_receiver(report["captures"], args.shadow_receiver)
    if receiver:
        summary.update(shadow_receiver=receiver, diagnostic_only=True)
    if pair_observations is not None:
        pair_observations.extend(geometry_observations(report["captures"], args.warmups))
    summary["fixed_camera"] = verify_route_products(report["captures"])
    build = record["build"]
    if not build["commit"] or not build["configuration"]:
        raise ValueError("Motion benchmarks require a binary built with source identity.")
    summary["throughput"] = transport_rates(report["captures"][args.warmups:], args.instrumentation)
    summary.update(build=build, scene=relative_scene, poses=poses, benchmark_sun="--benchmark-sun" in flags,
                   configuration_trace=configuration_trace(report["captures"]),
                   atlas=atlas_metrics(report["captures"], args.warmups))
    if report["interactive_publication"] != args.interactive_publication:
        raise ValueError("Unexpected scene publication mode")
    summary["interactive_publication"] = report["interactive_publication"]
    summary["publication_ms"] = report["publication_ms"]
    summary["local_memory"] = report["local_memory"]
    summary["upload_staging"] = report["upload_staging"]
    summary["material_mips"] = report["captures"][-1]["material_mips"]
    summary["peak_material_payload_bytes"] = max(
        frame["material_mips"]["resident_bytes"] + frame["material_mips"]["pending_bytes"]
        for frame in report["captures"][args.warmups:])
    summary["page_quality"] = page_quality_metrics(report["captures"], args.warmups)
    summary["mip_gaps"] = mip_gaps(report["captures"], args.warmups, summary["configuration_trace"])
    summary["geometry_cooking"] = cooking_metrics(report["captures"], args.warmups, report["pending_at_publication"])
    summary["material_charts"] = chart_metrics(report["captures"], args.warmups)
    if args.instrumentation in ("timing", "rays", "receiver"):
        for frame in report["captures"]:
            sample = frame["route_sample"]
            if sample["detailed_gpu"] or sample.get("geometry_intervals") or any(
                    stage["gpu_commands"] is not None for stage in sample["geometry_submissions"].values()):
                raise ValueError(f"Unexpected GPU instrumentation during {args.instrumentation} run.")
    if args.instrumentation == "geometry" and not summary["geometry_intervals"] and pair_observations is None:
        raise ValueError("No pipeline statistics were recorded for the measured route.")
    summary["scene_manifest"] = manifest
    if name in GEOMETRY or fixed_poses is not None:
        summary["route_version"] = 1
        summary["effective_gpu_geometry"] = sorted({f["effective_settings"]["gpu_geometry"] for f in report["captures"][args.warmups:]})
        extent = list(map(int, args.size.split("x")))
        for frame in report["captures"]:
            verify_extent(frame, extent)
    if name == "hillside" and not summary["terrain_chunks"]["min"]:
        raise ValueError("Hillside did not exercise terrain LOD selection.")
    pfm = Path(final["artifacts"]["linear"])
    linear_size = "x".join(map(str, final["upscaling"]["render_size"]))
    summary["linear_size"] = linear_size
    pixels = read_pfm(pfm, linear_size)
    if max(pixels) == min(pixels):
        raise ValueError(f"Uniform final image for {name}.")
    summary.update({
        "route": str(route), "route_sha256": route_digest, "assets_sha256": digest,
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
                or baseline["assets_sha256"] != digest or baseline.get("scene_manifest") != summary.get("scene_manifest")):
            raise ValueError(f"Different size, camera route or assets in {args.compare} for {name}.")
        reference = Path(baseline["final_capture"]["artifacts"]["linear"])
        if sha256(reference) != baseline["linear_sha256"]:
            raise ValueError(f"Baseline image changed: {reference}")
        prior_size = baseline.get("linear_size", prior["size"])
        grid = args.size if prior_size != linear_size else linear_size
        summary["endpoint_difference"] = endpoint_error(
            linear_grid(read_pfm(reference, prior_size), prior_size, grid),
            linear_grid(pixels, linear_size, grid), grid)
        summary["comparison_grid"] = {"size": grid, "filter": "bilinear_linear_rgb" if prior_size != linear_size else "none"}
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--path-sweep", type=int, metavar="REFERENCE_SPP",
                        help="Stationary Cornell sweep over 1/2 and full dimensions, 1 and 2 SPP per draw.")
    parser.add_argument("--limits", type=Path, help="JSON limits for one unpaired route, applied after warmup")
    parser.add_argument("--route", choices=(*FIXTURES, *GEOMETRY),
                        help="Default runs Hillside and Cornell. Imported loops take 60, 120, 240 or 256 draws.")
    parser.add_argument("--exe", type=Path, default=ROOT / "cmake-build-clang-development/TajsEngine.exe",
                        help="Override the executable selected by tools/tajs.py benchmark motion --preset")
    parser.add_argument("--hillside", type=Path, help="Use an existing project instead of generating Hillside")
    parser.add_argument("--out", type=Path, default=ROOT / ".codex/temp/benchmarks")
    parser.add_argument("--size", type=image_size, default="640x360")
    parser.add_argument("--pack-cache", type=Path, help="Reuse a separate copy of the immutable Packs folder on the output volume.")
    parser.add_argument("--benchmark-sun", action="store_true", help="Replace analytic lights with a fixed sun on the camera route.")
    parser.add_argument("--interactive-publication", action="store_true",
                        help="Use viewport scene publication. Draws still wait for completion and include asynchronous transitions.")
    parser.add_argument("--geometry-control", choices=("paged", "source"),
                        help="Paired control. Source disables static simplification, paging and cluster draws.")
    parser.add_argument("--geometry-pairs", type=int, default=0,
                        help="Alternate conventional and GPU detail on one private imported scene snapshot.")
    parser.add_argument("--frames", type=int, default=120, help="Measured poses per route")
    parser.add_argument("--warmups", type=int, default=12, help="Discarded draws at the initial pose")
    parser.add_argument("--technique", choices=("hard", "filtered", "soft", "ray", "off"), default="hard")
    parser.add_argument("--setting", nargs=2, action="append", metavar=("KEY", "VALUE"),
                        help="Override a render setting in private fixture copies. Repeat as needed.")
    diagnostics = parser.add_mutually_exclusive_group()
    diagnostics.add_argument("--instrumentation", choices=("project", "timing", "geometry", "rays"), default="project",
                             help="Use project diagnostics, timing only, geometry counters or ray counters.")
    diagnostics.add_argument("--shadow-receiver", metavar="X,Y,LIGHT",
                             help="Inspect one opaque or masked receiver at the final pose. Diagnostic only.")
    parser.add_argument("--compare", type=Path, help="Compare final linear images to a previous motion.json")
    parser.add_argument("--timeout", type=int, default=600, help="Seconds per process")
    args = parser.parse_args()
    if args.shadow_receiver is not None:
        if not args.route or args.technique == "off" or args.limits or args.path_sweep is not None:
            parser.error("--shadow-receiver requires one route with shadows and excludes limits and path sweeps.")
        values = args.shadow_receiver.split(",")
        if len(values) != 3 or any(not v.isascii() or not v.isdecimal() or len(v) > 10 for v in values):
            parser.error("--shadow-receiver expects three zero-based integers X,Y,LIGHT.")
        args.shadow_receiver = tuple(map(int, values))
        width, height = map(int, args.size.split("x"))
        x, y, light = args.shadow_receiver
        if x >= width or y >= height or light >= 2**32:
            parser.error("--shadow-receiver pixel or light slot is out of range.")
        args.instrumentation = "receiver"
    if args.frames < 2 or args.warmups < 0 or args.frames + args.warmups > 4096 or args.timeout < 1:
        parser.error("Use at least two frames, nonnegative warmups, at most 4096 total draws and a positive timeout.")
    if any(key in ("shadow_method", "shadow_filter") for key, _ in args.setting or []):
        parser.error("Use --technique to choose the shadow method and filter.")
    if args.path_sweep is not None:
        if (args.path_sweep < 16 or args.route != "cornell" or args.compare or args.limits or args.geometry_pairs
                or args.instrumentation not in ("timing", "rays")):
            parser.error("--path-sweep needs Cornell, at least 16 reference SPP, timing or rays, and no other comparison.")
        authored = dict(args.setting or [])
        controls = dict(lighting_transport="path", path_continuous="true",
                        reference_max_bounces=authored.get("path_max_bounces", "3"),
                        reference_roulette_start=authored.get("path_roulette_start", "3"),
                        reference_roulette_min=authored.get("path_roulette_min", "5"),
                        reference_roulette_max=authored.get("path_roulette_max", "95"),
                        reference_uniform_tlas=authored.get("path_uniform_tlas", "false"),
                        reference_mesh_light_sampling=authored.get("mesh_light_sampling", "false"),
                        path_width="0", path_height="0", path_denoise="false", path_fixed_lod="false",
                        static_mesh_lod_enabled="false", mesh_paging_enabled="false", path_seed="42", reference_seed="42",
                        reconstruction_enabled="false", frame_generation="false")
        if any(key in controls or key in ("path_samples_per_frame", "path_scale") for key, _ in args.setting or []):
            parser.error("Path sweep owns geometry, reconstruction and sampling settings.")
        args.setting = list(controls.items()) + (args.setting or [])
        args.interactive_publication = True
    if args.limits and (args.geometry_pairs or not args.route):
        parser.error("--limits requires a single unpaired --route.")
    if args.pack_cache and args.route not in GEOMETRY:
        parser.error("--pack-cache requires an imported Lab route")
    if args.geometry_control and not args.geometry_pairs:
        parser.error("--geometry-control requires --geometry-pairs.")
    if args.geometry_pairs:
        args.geometry_control = args.geometry_control or "paged"
        if args.geometry_pairs < 1 or args.route not in GEOMETRY or args.compare or args.instrumentation == "project":
            parser.error("Use positive --geometry-pairs with an imported route, explicit diagnostics or timing and no --compare.")
        controlled = geometry_settings(args.geometry_control, True)
        if any(key in controlled for key, _ in args.setting or []):
            parser.error(f"--geometry-pairs controls {', '.join(controlled)}.")
    fixtures = {**FIXTURES, **GEOMETRY}
    if args.route in GEOMETRY:
        if not LAB.exists():
            parser.error(f"Missing imported Lab project at {LAB}")
        defaults = dict(primary_visibility="raster", lighting_transport="composable",
                        reconstruction_enabled="false", frame_generation="false", geometry_detail="custom",
                        static_mesh_lod_enabled="true", static_mesh_lod_error_pixels="5", mesh_paging_enabled="true",
                        mesh_page_budget_kib="32768", mesh_cluster_culling="false", gpu_shadow_culling="true",
                        directional_shadow_pages="true", paged_local_shadows="true", shadow_updates="custom",
                        shadow_update_budget="0")
        if args.route in ("intel-sponza", "verdant-trail", "lab-chess", "chess-dolly", "box-close", "rock-ring"):
            defaults.update(static_mesh_lod_error_pixels="0.5", mesh_cluster_culling="true",
                            gpu_frustum_culling="true", gpu_geometry="true", directional_shadow_pages="false")
        if args.geometry_pairs:
            defaults.update(mesh_cluster_culling="true", gpu_frustum_culling="true")
        defaults.update(args.setting or [])
        args.setting = list(defaults.items())
    if any(args.out.resolve().is_relative_to(project.parent) for project, _ in fixtures.values()):
        parser.error("Choose --out outside the source fixture projects.")
    args.exe = args.exe.resolve()
    assets = args.exe.parent / "assets"
    if not args.exe.is_file() or not assets.is_dir():
        parser.error(f"Expected a built TajsEngine with runtime assets at {args.exe}.")
    args.out.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="motion-", dir=args.out.resolve()))
    build = build_fingerprint(args.exe, assets)
    report = {
        "instrumentation": args.instrumentation,
        "schema_version": 1, "utc": datetime.now(timezone.utc).isoformat(), "executable": str(args.exe), **build,
        "timing_scope": "Offscreen, one synchronous draw per pose. GPU from first to last stage timestamp. "
                        "CPU record excludes preparation. Draw wait includes preparation, submission and GPU completion. "
                        "No presentation or image readback inside the measured interval.",
        "size": args.size, "frames": args.frames, "warmups": args.warmups, "technique": args.technique,
        "settings": args.setting, "compare": str(args.compare.resolve()) if args.compare else None, "routes": {},
    }
    if args.shadow_receiver:
        report.update(diagnostic_only=True, shadow_receiver=args.shadow_receiver,
                      timing_scope="The last pose instruments the opaque or masked receiver. Exclude this route from timing comparisons.")
    try:
        for name in ([args.route] if args.route else FIXTURES):
            project, scene = fixtures[name]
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
            if args.path_sweep:
                for trial in result["trials"]:
                    print(f"Path {trial['linear_size']} at {trial['samples_per_frame']} SPP per draw, "
                          f"{trial['throughput']['msamples_per_second']:.3f} Msamples/s")
                continue
            if args.limits:
                report["limits"] = json.loads(args.limits.read_text(encoding="utf-8"))
                check_limits(result, report["limits"])
            if args.geometry_pairs:
                if args.instrumentation == "timing":
                    for key in ("gpu_ms.p99", "draw_wait_ms.p99"):
                        metric = result["statistics"][key]
                        print(f"{name} {key} median paired delta {metric['median_delta']:.3f} ms "
                              f"({metric['improved_pairs']}/{args.geometry_pairs} lower candidate times)")
                print(result["timing_scope"])
                continue
            if args.shadow_receiver:
                print(f"{name} diagnostic only. Shadow receiver {result['shadow_receiver']}")
                continue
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
