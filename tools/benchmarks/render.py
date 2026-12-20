"""Benchmark one source submission at a time through the native renderer tests."""

import argparse
from array import array
import csv
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

from lab import ROOT, build_fingerprint, image_size, read_pfm, rgb_error, sha256
from motion import asset_digest, distribution, pair_statistics, spikes
from render_metrics import compare_linear, summarize

VERSION = 1
# Each control isolates a cost. Larger scenes are independent integration workloads.
CONTROLS = {
    "clear": None, "empty": None, "direct-1080": None, "direct-split": "direct-1080", "unlit": "empty", "pbr": "unlit",
    "directional": "pbr", "geometry": "directional", "coverage": "directional",
    "directional-diffuse": "directional", "directional-specular": "directional",
    "directional-depth": "directional", "geometry-depth": "geometry", "directional-cpu": "directional",
    "geometry-split-depth": "geometry-depth", "geometry-degenerate-depth": "geometry-depth",
    "directional-software": "directional",
    "textured": "directional", "layered": "textured", "point": "pbr", "spot": "point",
    "point-cluster": "point", "many-spread": "point-cluster", "many-overlap": "many-spread",
    "point-software": "point", "many-spread-raster": "many-spread", "many-overlap-raster": "many-overlap",
    "shadow-off": None, "shadow-static": "shadow-off", "shadow-moving": "shadow-static",
    "cornell": None, "material": None, "energy": None, "penumbra": None,
    "studio": None, "courtyard": None, "indoor": None, "outdoor": None, "dynamic": "indoor", "streaming": "outdoor",
}
PRIMITIVES = ("geo-cube", "geo-column", "geo-plane", "geo-sphere", "geo-cylinder", "geo-cone", "geo-capsule")
RESIDENT_RELIEF = "geo-relief-route-resident"
PAIRED_RELIEF = ("geo-relief-route", RESIDENT_RELIEF)
GEOMETRY = PRIMITIVES + ("geo-grid", "geo-grid-motion", "geo-corridor", "geo-overlap", "geo-occluded", "geo-partial", "geo-occlusion-route", "geo-mirrored", "geo-masked", "geo-cutout", "geo-seam", "geo-rigid", "geo-morph", "geo-skin", "geo-deform", "geo-relief", "geo-relief-route", "geo-relief-route-shared", "geo-relief-route-distinct", RESIDENT_RELIEF)
for geometry in GEOMETRY:
    CONTROLS[geometry + "-z"] = None
    CONTROLS[geometry] = geometry + "-z"
REFERENCE = {"cornell": (128, 128), "material": (160, 80), "penumbra": (160, 80), "energy": (160, 90)}
ANIMATED = {base + suffix for base in ("geo-rigid", "geo-morph", "geo-skin", "geo-deform", "geo-grid-motion") for suffix in ("", "-z")}
CHANGING = ANIMATED | {n for n in CONTROLS if n.startswith(("geo-relief-route","geo-occlusion-route"))} | { "dynamic", "streaming", "shadow-moving"}
SHADER_TRIALS = {
    "Add direct specular": ("directional-diffuse", "directional"),
    "Add direct diffuse": ("directional-specular", "directional"),
    "Add base color texture": ("directional", "textured"),
    "Add masked layer": ("textured", "layered"),
    "Split material resolve": ("direct-1080", "direct-split"),
    "Switch to software primary rays": ("directional", "directional-software"),
}
PERIOD = 12
DIRECT_CASES = ("direct-1080", "direct-split")
DIRECT_FRAME_BUDGET_MS = 16.67
HARDWARE_KEYS = ("adapter", "vendor_id", "device_id", "subsystem_id", "revision", "driver",
                 "shader_model", "gpu_validation", "api_validation", "gpu_markers", "resource_events")


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, allow_nan=False).encode()).hexdigest()


def sources(exe):
    def git(*args):
        return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()

    paths = ["tests/support/benchmark_scenes.h", "tests/support/lighting_route.h", "tests/support/render_fixture.h"]
    paths += ["tests/native/renderer/benchmark.cpp", "tests/support/benchmark_metrics.cpp",
              "tools/benchmarks/render.py", "tools/benchmarks/render_metrics.py", "tools/benchmarks/motion.py",
              "tools/benchmarks/lab.py"]
    paths += ["engine/scene/geometry_fixture.h", "engine/scene/geometry_fixture.cpp",
              "engine/assets/primitive_mesh.h", "engine/assets/primitive_mesh.cpp"]
    paths += [f"tests/fixtures/rendering/reference/{name.title()}.pbrt" for name in REFERENCE if name != "energy"]
    inputs = ROOT / "tests/fixtures/rendering/Content"
    paths.extend(p.relative_to(ROOT).as_posix() for p in sorted(inputs.rglob("*")) if p.is_file())
    staged = exe.parent / "tests/rendering"
    return {"fixture_pack": asset_digest(staged), "commit": git("rev-parse", "HEAD"),
            "changes": git("status", "--porcelain", "--untracked-files=normal", "--", "engine", "application", "tests", "tools"),
            "assets": {path: hashlib.sha256((ROOT / path).read_bytes().replace(b"\r\n", b"\n")).hexdigest()
                       for path in paths}}


def request(args, name):
    width, height = REFERENCE.get(name, args.size)
    return dict(schema=VERSION, fixture=name, geometry_policy=args.geometry_policy,
                geometry_culling=args.geometry_culling, geometry_instances=args.geometry_instances, width=width, height=height, warmup=args.warmup,
                frames=args.frames, present=args.present or name == "clear")


def validate_primary(name, decision, gpu):
    software = name in REFERENCE or name.endswith("-software")
    provider = "software_primary" if software else "raster"
    effective = decision["effective_settings"]
    if (decision["providers"]["primary"]["effective"] != provider
            or effective["primary_visibility"] != ("software_ray" if software else "raster")):
        raise ValueError(f"{name}: unexpected primary visibility provider")
    if name.endswith("-depth"):
        required = {"culling", "depth_prepass", "depth_pyramid", "occlusion_culling"}
        if (not required <= gpu.keys() or not effective["gpu_frustum_culling"]
                or not effective["gpu_occlusion_culling"] or effective["depth_prediction"] != "ordered_prefix"):
            raise ValueError(f"{name}: missing ordered Hi-Z work")


def validate_relief_route(rows, name, geometry_policy):
    settled = name.removesuffix("-z") == RESIDENT_RELIEF
    gpu_pages = geometry_policy == "gpu"
    sections = 1 if name.removesuffix("-z") in ("geo-relief-route", RESIDENT_RELIEF) else 513
    if any(r["counters"]["authored_sections"] != sections for r in rows):
        raise ValueError(f"{name}: incorrect static placement count")
    measured = [row for row in rows if row["phase"] == "changing"]
    for start in range(0, len(measured), PERIOD):
        cycle = measured[start:start + PERIOD]
        if [r["camera"][0] for r in cycle] != [-6, -6, -3, -3, 0, 0, 6, 6, 3, 3, 0, 0]:
            raise ValueError(f"{name}: relief camera route changed")
        uploads = [r["counters"]["detail_page_staging_bytes"] for r in cycle]
        if any(uploads[1::2]) or any(uploads) != (gpu_pages and not settled):
            raise ValueError(f"{name}: unexpected transition or stationary upload pattern {uploads}")
        if gpu_pages and any(r["cpu_ms"]["detail_assemble"] or
                             bool(r["counters"]["detail_page_patch"]) != bool(upload)
                             for r, upload in zip(cycle, uploads, strict=True)):
            raise ValueError(f"{name}: expected incremental replacement on upload frames only")
        if any(r["counters"]["detail_spare_bytes"] > 1024 * 1024 or
               r["counters"]["detail_recycled_buffers"] > int(bool(upload))
               for r, upload in zip(cycle, uploads, strict=True)):
            raise ValueError(f"{name}: invalid detail buffer retention or reuse")
        if gpu_pages and any(not r["counters"]["detail_pages_resident"] for r in cycle):
            raise ValueError(f"{name}: missing resident detail during motion")
        if gpu_pages and any(r["counters"]["detail_recovered_sections"] or
                             r["counters"]["detail_recovery_growth_bytes"] for r in cycle):
            raise ValueError(f"{name}: exact recovery invalidates a page-only comparison")
        if settled and gpu_pages and any(r["counters"]["detail_unmet_pages"] for r in cycle):
            raise ValueError(f"{name}: resident detail missed current demand")
        if settled and gpu_pages and any(
                not r["counters"]["detail_fully_resident"] or r["counters"]["detail_pages_resident"] < 2
                or r["counters"]["detail_pending_sources"] or r["counters"]["detail_page_loads"]
                or r["counters"]["mesh_page_uploads"] or r["detail_upload_ranges"] for r in cycle):
            raise ValueError(f"{name}: resident detail changed during measured motion")


def validate(data, config, diagnostic):
    name = config["fixture"]
    for field in ("fixture", "schema", "present", "geometry_policy", "geometry_culling", "geometry_instances"):
        if data[field] != config[field]:
            raise ValueError(f"{name}: native {field} differs from request")
    hw = data["hardware"]
    if (hw["api_validation"] or hw["gpu_validation"] or hw["ray_counters"] != diagnostic
            or hw["submission_counters"] != diagnostic or hw["detailed_gpu"] != diagnostic or data["diagnostic"] != diagnostic):
        raise ValueError(f"{name}: unexpected measurement instrumentation")
    rows = data["frames"]
    moving = name in CHANGING
    phases = ["cold", "warm"] + ["warmup"] * config["warmup"] + ["changing" if moving else "steady"] * config["frames"]
    if [r["phase"] for r in rows] != phases:
        raise ValueError(f"{name}: incomplete or misclassified frame sequence")
    size = [config["width"], config["height"]]
    if name.startswith("geo-occlusion-route"):
        yaw = (0, .28, .55, .55, .28, 0, 0, -.28, -.55, -.55, -.28, 0)
        if any(abs(row["camera"][3] - yaw[row["pose"]]) > 1e-6 for row in rows):
            raise ValueError(f"{name}: incorrect occlusion route yaw")
        if len({r["counters"]["scene_revision"] for r in rows}) != 1:
            raise ValueError(f"{name}: camera-only movement republished the scene")
    if name.startswith("geo-relief-route"):
        validate_relief_route(rows, name, config["geometry_policy"])
    previous = 0
    for i, row in enumerate(rows):
        if row["render_size"] != size or row["output_size"] != size:
            raise ValueError(f"{name}: internal or output resolution changed")
        if row["generated"] or row["submission_id"] <= previous:
            raise ValueError(f"{name}: expected unique source submissions")
        previous = row["submission_id"]
        if row["pose"] != ((i - 2) % PERIOD if moving and i >= 2 else 0):
            raise ValueError(f"{name}: incorrect route pose")
        if name in REFERENCE and row["path_samples"] != i + 1:
            raise ValueError(f"{name}: reference sample did not advance")
        if not {"prepare", "record", "acquire", "submit", "synchronize", "frame"} <= row["cpu_ms"].keys() or (
                "present" in row["cpu_ms"]) != config["present"]:
            raise ValueError(f"{name}: missing or unexpected CPU boundary")
        gpu = row["gpu_ms"]
        if name.startswith("geo-"):
            expected = {"scene", "direct_list", "direct_list_overlap", "direct_list_gap", "covered", "frame", "depth_prepass", "preview"}
            if not name.endswith("-z"):
                expected.add("surfaces")
            if config["geometry_culling"] in ("history", "ordered"):
                expected.update(("depth_pyramid", "occlusion_culling"))
            if gpu.keys() - {"culling"} != expected:
                raise ValueError(f"{name} frame {i}: incorrect geometry stages {sorted(gpu)}")
            if name.removesuffix("-z") in PRIMITIVES and row["counters"]["authored_sections"] != 1:
                raise ValueError(f"{name}: expected exactly one engine primitive")
            forbidden = ("authored_lights", "lighting_triangle_draws", "lighting_line_draws", "lighting_point_draws",
                         "lighting_indirect_calls", "lighting_fullscreen_draws", "path_pixel_samples", "mip_requests",
                         "mip_pending", "shadow_dirty_views", "shadow_updated_local_pages",
                         "shadow_redrawn_directional_pages", "probe_updates", "probe_queries", "probe_retained_cells",
                         "reflection_retained_pixels", "temporal_history_used", "ray_gpu_dispatches",
                         "ray_atlas_meshes", "visibility_atlas_payload_bytes", "visibility_atlas_header_bytes")
            counters = row["counters"]
            cutout = name in ("geo-cutout", "geo-cutout-z")
            # One RGBA8 chain from 32x32 down to 1x1, uploaded once.
            expected_bytes = 4 * sum(side * side for side in (32, 16, 8, 4, 2, 1)) if cutout else 0
            if counters["mip_uploaded_bytes_cumulative"] != expected_bytes:
                raise ValueError(f"{name} frame {i}: incorrect cumulative texture traffic")
            expected_uploads = int(i == 0 and cutout)
            if counters["texture_uploads"] != expected_uploads:
                raise ValueError(f"{name} frame {i}: incorrect coverage texture upload count")
            active = [key for key in forbidden if counters[key]]
            if active or row["cached_stages"]:
                raise ValueError(f"{name} frame {i}: unexpected work {active}, cached stages {row['cached_stages']}")
        if name == "directional-cpu" and "culling" in gpu:
            raise ValueError("Unexpected GPU camera culling")
        if name.endswith("-raster") and "receiver_lights" in gpu:
            raise ValueError("Unexpected receiver clustering on the raster control")
        if (not 0 <= gpu["direct_list"] <= gpu["covered"] <= gpu["frame"]
                or not gpu.get("direct_list_overlap", -1) >= 0
                or not abs(gpu.get("direct_list_gap", -1) + gpu["covered"] - gpu["frame"]) < 1e-6):
            raise ValueError(f"{name}: invalid GPU intervals")
        if row["memory_bytes"]["peak_allocated"] < row["memory_bytes"]["allocated"]:
            raise ValueError(f"{name}: invalid allocation ledger")
        if name != "clear":
            index = row["settings_index"]
            if type(index) is not int or not 0 <= index < len(data["settings"]):
                raise ValueError(f"{name} frame {i}: invalid settings index")
            decision = data["settings"][index]
            validate_primary(name, decision, gpu)
            if config["geometry_policy"] != "fixture":
                effective = decision["effective_settings"]
                if effective["gpu_geometry"] != (config["geometry_policy"] == "gpu"):
                    raise ValueError(f"{name}: geometry policy did not execute")
            trial = config["geometry_culling"]
            cold = trial == "history" and i == 0
            if config["geometry_instances"] and row["counters"]["authored_sections"] != config["geometry_instances"]:
                raise ValueError(f"{name}: wrong instance count")
            if trial != "fixture":
                effective = decision["effective_settings"]
                hiz = trial in ("history", "ordered")
                frustum = trial != "off"
                method = {"off": "off", "ordered": "ordered_prefix", "history": "enabled", "frustum": "off"}[trial]
                if (effective["gpu_frustum_culling"] != frustum or effective["gpu_occlusion_culling"] != hiz
                        or effective["depth_prediction"] != ("off" if cold else method)
                        or ("culling" in gpu) != frustum or any((key in gpu) != hiz for key in ("depth_pyramid", "occlusion_culling"))):
                    raise ValueError(f"{name} frame {i}: culling trial did not execute as requested")
            if decision["denied_resources"] or decision["fallback_reasons"] != (["depth_history_unavailable"] if cold else []):
                raise ValueError(f"{name}: unexpected provider fallback {decision['fallback_reasons']}")
            if name in ("directional", "directional-diffuse", "directional-specular", "textured", "layered"):
                effective = decision["effective_settings"]
                if (effective["direct_diffuse"] != (name != "directional-specular")
                        or effective["direct_specular"] != (name != "directional-diffuse")):
                    raise ValueError(f"{name}: unexpected direct contributions")
        if not diagnostic:
            continue
        counts = row["counters"]
        if name in ("geo-relief", "geo-relief-z","geo-seam","geo-seam-z") and config["geometry_policy"] == "gpu":
            if (not counts["detail_pages_resident"] or not counts["geometry.depth_prepass.indirect"]
                    or counts["geometry.depth_prepass.direct_fallbacks"]):
                raise ValueError(f"{name}: expected resident pages and indirect geometry without direct fallback")
        if name in REFERENCE and not counts.get("Ray.NearestQueries"):
            raise ValueError(f"{name}: no measured ray queries")
        if name.startswith(("directional", "point", "geometry")) or name in ("pbr", "coverage", "unlit"):
            area = size[0] * size[1] * (.125 if name == "coverage" else .5)
            if counts["visible_receivers"] != 1 or abs(counts["receiver_pixels"] - area) > sum(size):
                raise ValueError(f"{name}: receiver coverage changed")
        if name == "many-overlap" and not counts["overflow_tiles"]:
            raise ValueError("Dense lights did not exercise the overflow path")
        if name == "many-spread" and (counts["overflow_tiles"] or not counts["light_candidates"]):
            raise ValueError("Sparse lights did not exercise explicit candidates")


def launch(exe, directory, config, diagnostic):
    directory.mkdir(parents=True)
    (directory / "benchmark-input.json").write_text(json.dumps(dict(config, diagnostic=diagnostic)), encoding="utf-8")
    case = "Desktop.Presentation" if config["present"] else "Hardware.Offscreen"
    command = [exe, "--test", "--test-in-process", "--gtest_repeat=1", "--gtest_output=",
               f"--gtest_filter=RendererBenchmark{case}", "--test-artifacts", directory]
    log = directory / "native.log"
    with log.open("wb") as stream:
        completed = subprocess.run(command, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT, timeout=1800)
    files = list(directory.glob("*/samples.json"))
    if completed.returncode or len(files) != 1:
        raise RuntimeError(f"Native measurement failed or was skipped. See {log}")
    data = json.loads(files[0].read_text(encoding="utf-8"))
    validate(data, config, diagnostic)
    return data, files[0]


def native_source_build(data, commit):
    source = data["source_build"]
    if source.get("commit") != commit or type(source.get("dirty")) is not bool:
        raise ValueError(f"Native benchmark build identity {source!r} does not match runner checkout {commit}")
    return source


def evidence_file(output, path):
    return {"file": str(path.relative_to(output)), "sha256": sha256(path)}


def identity(data):
    # Include the ordered decisions and camera route, without volatile frame IDs.
    route = []
    for row in data["frames"]:
        decision = {}
        if "settings_index" in row:
            settings = data["settings"][row["settings_index"]]
            decision = {key: settings[key] for key in ("requested_settings", "effective_settings", "providers")}
        route.append((row["phase"], row["pose"], row.get("camera"), row.get("path_samples"), decision))
    return {"interval": "direct_queue_elapsed", "route_sha256": digest(route), "hardware": {k: data["hardware"][k] for k in HARDWARE_KEYS},
            "compiler": data["compiler"], "configuration": data["configuration"],
            "present_proxy": data.get("present_proxy")}


def compare_case(current, baseline, root, previous):
    if current["identity"] != baseline["identity"]:
        raise ValueError("Incompatible fixture, hardware, route, build configuration or rendering decisions")
    if current["runs"] != baseline["runs"]:
        raise ValueError("Repeat count changed")
    result = {}
    for phase in ("steady", "changing"):
        if phase in current["summary"]:
            for clock in ("cpu_ms", "gpu_ms"):
                before = baseline["summary"][phase][clock]["frame"]
                after = current["summary"][phase][clock]["frame"]
                result[clock] = {key: after[key] - before[key] for key in ("p50", "p95", "p99")}
    if current["images"].keys() != baseline["images"].keys():
        raise ValueError("Linear comparison endpoints changed")
    result["linear"] = {}
    for key, image in current["images"].items():
        old = baseline["images"][key]
        path = previous / old["file"]
        if sha256(path) != old["sha256"]:
            raise ValueError("Baseline linear image changed")
        candidate = root / image["file"]
        if sha256(candidate) != image["sha256"]:
            raise ValueError("Current linear image changed")
        result["linear"][key] = compare_linear(path, candidate, current["size"])
    return result


def relief_page_route(rows, config):
    traced = [row for row in rows if "relief_page_rows" in row]
    if [row["pose"] for row in traced] != list(range(PERIOD)):
        raise ValueError("Resident relief is missing per-pose page identities")
    area = config["width"] * config["height"]
    result = {}
    for row in traced:
        page_rows = row["relief_page_rows"]
        if sum(page["winning_pixels"] for page in page_rows) != area or any(page["entity"] != 1 for page in page_rows):
            raise ValueError("Resident relief page trace lost coverage or selected the wrong surface")
        if config["geometry_policy"] == "gpu" and len({page["page"] for page in page_rows if page["backing"] == 2}) < 2:
            raise ValueError("Resident relief did not retain two distinct detail pages")
        signature = sorted(tuple(page[k] for k in ("entity", "page", "lod", "backing", "geometry")) for page in page_rows)
        if result and result[0]["signature"] != signature:
            raise ValueError("Resident relief page identity changed between poses")
        result[row["pose"]] = {"signature": signature, "winning_pixels": [page["winning_pixels"] for page in page_rows]}
    return result


def relief_timings(runs):
    result = {}
    for parity, label in enumerate(("transition", "hold")):
        selected = [[row for row in run if row["phase"] == "changing" and row["pose"] % 2 == parity] for run in runs]
        timing = summarize(selected)["changing"]
        result[label] = {
            "frames": timing["frames"],
            "gpu_ms": {key: timing["gpu_ms"][key] for key in ("frame", "covered", "direct_list_gap", "direct_list_overlap")},
            "cpu_ms": {key: timing["cpu_ms"][key] for key in ("frame", "prepare", "record", "detail_select", "detail_assemble", "detail_publish")},
            "replacements": sum(bool(row["counters"]["detail_page_staging_bytes"]) for run in selected for row in run),
        }
    return result


def compare_relief_pair(candidate, source, output):
    name = candidate["identity"]["request"]["fixture"]
    projection = candidate["relief_projection"]
    if projection != source["relief_projection"] or candidate["images"].keys() != source["images"].keys():
        raise ValueError(f"{name}: unmatched relief captures")
    width, height = candidate["size"]
    size = f"{width}x{height}"
    near, far, limit = (projection[key] for key in ("near_m", "far_m", "depth_limit_m"))
    result = {}
    for pose, value in candidate["images"].items():
        a = read_pfm(output / value["file"], size)
        b = read_pfm(output / "source" / source["images"][pose]["file"], size)
        if name.endswith("-z"):
            if any(not (0 <= x < 1 and 0 <= y < 1) for x, y in zip(a[::3], b[::3], strict=True)):
                raise ValueError(f"{name} {pose}: relief depth lost coverage")
            depth_scale = 1 - near / far
            worst = max(abs(near / (1 - x * depth_scale) - near / (1 - y * depth_scale)) for x, y in zip(a[::3], b[::3], strict=True))
            if worst > limit and name.removesuffix("-z") == RESIDENT_RELIEF:
                raise ValueError(f"{name} {pose}: paired relief depth error {worst:.6g} m exceeds {limit:.6g} m")
            # A pressure fallback is a valid timing sample even when it misses
            # the resident quality target. Retain the miss in the report.
            result[pose] = {"axial_max_abs_error_m": worst, "limit_m": limit,
                            "meets_resident_depth_target": worst <= limit}
        else:
            if a[::3] != b[::3] or a[2::3] != b[2::3]:
                raise ValueError(f"{name} {pose}: paired relief entity or front-facing coverage differs")
            result[pose] = {"matching_entity_and_facing_pixels": width * height}
    return result


def measurement_steps(args, output, config, assets):
    name = config["fixture"]
    size = [config["width"], config["height"]]
    result = {"size": size, "control": CONTROLS[name], "runs": args.runs, "raw": [], "images": {}, "replay": [], "evidence": []}
    if name.startswith("geo-"):
        result["channels"] = ["depth"] * 3 if name.endswith("-z") else ["entity", "page_primitive", "front_face"]
    runs, setup = [], []
    expected = expected_build = None
    for i in range(args.runs + int(name != "clear")):
        diagnostic = i == args.runs
        label = "diagnostic" if diagnostic else f"run-{i + 1}"
        directory = output / name / label
        data, path = launch(args.exe, directory, config, diagnostic)
        native_build = native_source_build(data, args.source_commit)
        key = identity(data)
        if expected is not None and (key != expected or native_build != expected_build):
            raise ValueError(f"{name}: build, hardware, route or settings changed between replays")
        expected, expected_build = key, native_build
        files = [directory / "benchmark-input.json", directory / "native.log", path, *sorted(path.parent.glob("*.pfm"))]
        result["evidence"].append({"run": label, "files": [evidence_file(output, file) for file in files]})
        relative = str(path.relative_to(output))
        if diagnostic:
            result["diagnostic"] = relative
            result["diagnostic_counters"] = summarize([data["frames"]])["changing" if name in CHANGING else "steady"]["counters"]
            if name in DIRECT_CASES:
                result["direct_control"] = validate_direct_control(name, data.get("direct_control"))
            if name.removesuffix("-z") in PAIRED_RELIEF:
                result["relief_projection"] = data["relief_projection"]
                if name == RESIDENT_RELIEF:
                    result["relief_page_route"] = relief_page_route(data["frames"], config)
        else:
            result["raw"].append(relative)
            runs.append(data["frames"])
            setup.append(data["setup_ms"])
        if name != "clear":
            image = path.with_name("final.pfm")
            if i:
                comparison = compare_linear(output / result["images"]["final"]["file"], image, size)
                result["replay"].append({"run": label, **comparison})
                if not comparison["exact"]:
                    raise ValueError(f"{name}: scene-linear replay diverged on {label}: {comparison}")
            if not i or diagnostic:
                for capture in path.parent.glob("*.pfm"):
                    result["images"].setdefault(capture.stem, evidence_file(output, capture))
            if diagnostic and name in CHANGING:
                expected_poses = {"final"} | {f"pose-{pose}" for pose in range(PERIOD - 1)}
                if result["images"].keys() != expected_poses:
                    raise ValueError(f"{name}: incomplete linear route")
            if diagnostic and name.startswith("geo-occlusion-route"):
                hashes = {key: value["sha256"] for key, value in result["images"].items()}
                for group in ((0, 5, 6, 11), (1, 4), (2, 3), (7, 10), (8, 9)):
                    if len({hashes["final" if i == 11 else f"pose-{i}"] for i in group}) != 1:
                        raise ValueError(f"{name}: history changed the result at repeated poses {group}")
                if hashes["pose-0"] == hashes["pose-2"] or hashes["pose-0"] == hashes["pose-8"]:
                    raise ValueError(f"{name}: camera failed to reveal the rear layers")
            if diagnostic and name in ANIMATED:
                hashes = [result["images"]["final" if p == PERIOD - 1 else f"pose-{p}"]["sha256"] for p in range(PERIOD)]
                if any(hashes[a] != hashes[b] for a, b in ((0, 6), (1, 5), (2, 4), (7, 11), (8, 10))):
                    raise ValueError(f"{name}: repeated animation pose changed")
                if len({hashes[0], hashes[3], hashes[9]}) != 3:
                    raise ValueError(f"{name}: expected two opposite displacements and a return to bind pose")
            if diagnostic and name.startswith("geo-relief-route"):
                for pose in range(0, PERIOD, 2):
                    first = image.with_name(f"pose-{pose}.pfm")
                    second = image if pose + 1 == PERIOD - 1 else image.with_name(f"pose-{pose + 1}.pfm")
                    if sha256(first) != sha256(second):
                        raise ValueError(f"{name}: coverage or geometry changed while holding pose {pose}")
        yield None
    result["identity"] = dict(expected, request=config, asset_sha256=digest(assets))
    result["native_build"] = expected_build
    result["setup_ms"] = {key: distribution([sample[key] for sample in setup]) for key in setup[0]}
    result["summary"] = summarize(runs)
    result["repetitions"] = []
    for run in runs:
        measured = [row for row in run if row["phase"] in ("changing", "steady")]
        times = [row["gpu_ms"]["frame"] for row in measured]
        result["repetitions"].append({"gpu_ms": distribution(times), "misses": spikes(times),
                                      "poses": digest([(r["pose"], r.get("camera")) for r in measured]),
                                      "worst_frame": times.index(max(times)), "phases": summarize([run])})
    if name in CHANGING:
        result["poses"] = {
            pose: summarize([[r for r in run if r["phase"] == "changing" and r["pose"] == pose] for run in runs])["changing"]["gpu_ms"]["frame"]
            for pose in range(PERIOD)
        }
    if name.startswith("geo-relief-route"):
        result["relief_timing"] = relief_timings(runs)
    yield result


def measure(args, output, config, assets):
    candidate = measurement_steps(args, output, config, assets)
    if not args.pair_source:
        return next(result for result in candidate if result is not None)
    control = measurement_steps(args, output / "source", dict(config, geometry_policy="source"), assets)
    for index in range(args.runs + 1):
        for steps in ((candidate, control) if index % 2 else (control, candidate)):
            next(steps)
    result, source = next(candidate), next(control)
    if result["identity"]["hardware"] != source["identity"]["hardware"]:
        raise ValueError("Adapter changed between geometry controls")
    pairs = []
    for a, b in zip(source["repetitions"], result["repetitions"], strict=True):
        if a["poses"] != b["poses"]:
            raise ValueError("Camera route changed between geometry controls")
        pairs.append({"control": a, "candidate": b})
    result["paired_gpu"] = pair_statistics(pairs, metrics=("gpu_ms",))
    result["source_directory"] = "source"
    result["source_control"] = source
    result["pair_order"] = ["gpu-first" if i % 2 else "source-first" for i in range(args.runs)]
    result["same_image"] = {key: value["sha256"] == source["images"][key]["sha256"]
                            for key, value in result["images"].items()}
    if config["fixture"].removesuffix("-z") in PAIRED_RELIEF:
        result["relief_comparison"] = compare_relief_pair(result, source, output)
    return result


def write_summary(output, cases):
    with (output / "summary.csv").open("w", newline="", encoding="utf-8") as file:
        writer = csv.writer(file)
        writer.writerow(["fixture", "phase", "frames", "width", "height", "gpu_elapsed_median_ms",
                         "gpu_elapsed_p95_ms", "gpu_elapsed_p99_ms", "gpu_run_medians_sd_ms",
                         "gpu_covered_median_ms", "gpu_scene_median_ms", "cpu_frame_median_ms",
                         "cpu_prepare_median_ms", "cpu_record_median_ms", "cpu_submit_median_ms",
                         "cpu_sync_median_ms", "cpu_present_median_ms", "allocated_median_bytes", "lifetime_peak_bytes"])
        for name, result in cases.items():
            for phase, stats in result["summary"].items():
                if phase == "warmup":
                    continue
                gpu, cpu, memory = (stats[key] for key in ("gpu_ms", "cpu_ms", "memory_bytes"))
                writer.writerow([name, phase, stats["frames"], *result["size"],
                                 *(gpu["frame"][key] for key in ("p50", "p95", "p99", "run_median_stddev")),
                                 gpu["covered"]["p50"], gpu.get("scene", {}).get("p50"),
                                 *(cpu.get(key, {}).get("p50") for key in
                                   ("frame", "prepare", "record", "submit", "synchronize", "present")),
                                 memory["allocated"]["p50"], memory["peak_allocated"]["max"]])


def without_triangle_edges(path, size):
    # PFM starts at the triangle base. Exclude one pixel on each side of
    # the two sloping edges and keep both the interior and the background.
    width, height = size
    pixels = read_pfm(path, f"{width}x{height}")
    for y in range(height):
        x = int(width * (y + .5) / (2 * height))
        for column in (x, width - x - 1):
            begin = 3 * (y * width + max(0, column - 1))
            end = 3 * (y * width + min(width, column + 2))
            pixels[begin:end] = array("f", [0]) * (end - begin)
    return pixels


def check_equivalence(output, cases):
    # ID numbers are categorical. Compare the hit mask against the depth
    # control at every captured pose, independent of page-local numbering.
    for name in GEOMETRY:
        if name not in cases or name + "-z" not in cases:
            continue
        ids, depth = cases[name], cases[name + "-z"]
        if ids["size"] != depth["size"] or ids["images"].keys() != depth["images"].keys():
            raise ValueError(f"{name}: unmatched depth and ID endpoints")
        size = "%dx%d" % tuple(ids["size"])
        for pose in ids["images"]:
            entities = read_pfm(output / ids["images"][pose]["file"], size)
            distances = read_pfm(output / depth["images"][pose]["file"], size)
            if any((entities[i] != 0) != (distances[i] < 1) for i in range(0, len(entities), 3)):
                raise ValueError(f"{name} {pose}: depth and ID coverage disagree")
        ids["depth_coverage_matches"] = len(ids["images"])
    for suffix in ("", "-z"):
        reference = None
        for variant in ("", "-shared", "-distinct"):
            name = "geo-relief-route" + variant + suffix
            if name not in cases:
                continue
            hashes = {pose: image["sha256"] for pose, image in cases[name]["images"].items()}
            if reference is not None and hashes != reference:
                raise ValueError(f"{name}: offscreen placements changed route images")
            reference = hashes
    for name in ("geometry", "geometry-depth", "geometry-split-depth", "geometry-degenerate-depth",
                 "point-cluster", "directional-depth", "directional-cpu",
                 "directional-software", "point-software", "many-spread-raster", "many-overlap-raster"):
        if name not in cases or CONTROLS[name] not in cases:
            continue
        result, control = cases[name], cases[CONTROLS[name]]
        baseline = output / control["images"]["final"]["file"]
        candidate = output / result["images"]["final"]["file"]
        error = compare_linear(baseline, candidate, result["size"])
        result["control_error"] = error
        if name.endswith("-software") and not error["exact"]:
            # Ray edge ties can differ from rasterization. Keep the full error
            # and compare everything outside the silhouette tolerance.
            error = rgb_error(without_triangle_edges(baseline, result["size"]),
                              without_triangle_edges(candidate, result["size"]))
            result["interior_error"] = error
        # Identical surfaces can reconstruct slightly different interpolants.
        # Allow numerical differences but reject visible changes in energy.
        if error["linear_rgb_relative_rmse"] is None or error["linear_rgb_relative_rmse"] > 1e-4:
            raise ValueError(f"{name}: control radiance changed: {error}")


def validate_direct_control(name, control):
    expected_mode = "split" if name == "direct-split" else "fused"
    if not isinstance(control, dict) or control.get("material_resolve") != expected_mode or control.get("extent") != [321, 181]:
        raise ValueError(f"{name}: missing or mismatched independent direct-light control")
    expected_cases = {"directional_diffuse", "directional_specular", "directional_combined", "spot_combined"}
    samples = control["normal_incidence"]
    if samples.keys() != expected_cases:
        raise ValueError(f"{name}: incomplete independent direct-light samples")
    for label, sample in samples.items():
        actual, expected = sample["actual"], sample["expected"]
        if len(actual) != 3 or len(expected) != 3 or any(
                type(a) not in (int, float) or type(e) not in (int, float) or not math.isfinite(a) or not math.isfinite(e)
                or a < 0 or e <= 0 or abs(a - e) > .002 * e + 1e-6 for a, e in zip(actual, expected)):
            raise ValueError(f"{name}: independent direct-light radiance failed for {label}")
    shadow = control["hard_shadow"]
    occluded, exposed = shadow["occluded"], shadow["exposed"]
    if (shadow["maximum_ratio"] != .25 or any(type(v) not in (int, float) or not math.isfinite(v) for v in (occluded, exposed))
            or not 0 <= occluded < .25 * exposed):
        raise ValueError(f"{name}: independent hard-shadow control failed")
    return control


def direct_frame_tails(samples, *, recovery=False):
    result = {}
    for clock in ("gpu_ms", "cpu_ms"):
        values = [frame[clock]["frame"] for frame in samples]
        observations = (spikes(values)[str(DIRECT_FRAME_BUDGET_MS)] if recovery
                        else {"frames": sum(value > DIRECT_FRAME_BUDGET_MS for value in values)})
        result[clock] = dict(distribution(values), limit_ms=DIRECT_FRAME_BUDGET_MS, **observations)
    return result


def map_refresh_samples(frames):
    result = {}
    for stage in ("shadow", "local_shadows"):
        phases = {}
        for phase in ("cold", "warm", "warmup", "steady"):
            active = [f for f in frames if f["phase"] == phase and stage in f["gpu_ms"]]
            if active:
                phases[phase] = {"map_stage_ms": distribution([f["gpu_ms"][stage] for f in active]),
                                 "direct_elapsed_ms": distribution([f["gpu_ms"]["frame"] for f in active])}
        result[stage] = phases
    return result


def qualify_direct(root, cases):
    """Gate serialized stationary p95 costs and untimed direct-light controls."""
    checks = {}
    issues = []
    for name in DIRECT_CASES:
        case = cases[name]
        control = validate_direct_control(name, case.get("direct_control"))
        split = name == "direct-split"
        expected = dict(primary_visibility="raster",
                        material_resolve="split" if split else "fused",
                        lighting_transport="composable", direct_diffuse=True, direct_specular=True,
                        surface_emission=True, shadows_enabled=True, shadow_method="shadow_maps", shadow_filter="hard",
                        frame_generation=False, reconstruction_enabled=False, ao_enabled=False,
                        transmission=False, participating_media=False, visible_background=False,
                        environment_lighting=False, diffuse_indirect_enabled=False, specular_indirect_enabled=False)
        # Disjoint timestamps on the direct list. Filter sampling belongs to
        # the lighting shader. Measure the complete queue interval separately.
        groups = {"primary": (4, ("culling", "depth_prepass", "depth_pyramid", "occlusion_culling", "surfaces")),
                  "shadow_maps": (4, ("shadow_culling", "shadow", "local_shadows", "visibility", "local_shadow_mask")),
                   "frame": (DIRECT_FRAME_BUDGET_MS, ("frame",))}
        if split:
            groups["material"] = (3, ("material_resolve",))
        groups["direct" if split else "material_and_direct"] = (3 if split else 6, ("receiver_lights", "lighting"))
        samples = []
        headroom = []
        repeats = []
        for raw in case["raw"]:
            data = json.loads((root / raw).read_text(encoding="utf-8"))
            for decision in data["settings"]:
                effective = decision["effective_settings"]
                changed = {k: effective.get(k) for k, v in expected.items() if effective.get(k) != v}
                if changed or decision["fallback_reasons"] or decision["denied_resources"]:
                    raise ValueError(f"{name}: incompatible quality {changed}, {decision['fallback_reasons']}, "
                                     f"{decision['denied_resources']}")
            if not all(any(stage in f["gpu_ms"] for f in data["frames"]) for stage in ("shadow", "local_shadows")):
                raise ValueError(f"{name}: missing directional or local map generation")
            steady = []
            for frame in data["frames"]:
                mem = frame["memory_bytes"]
                budget = mem["dxgi_local_budget"]
                headroom.append(budget - max(mem["peak_allocated"], mem["dxgi_local_peak_sampled"]))
                if frame["phase"] == "steady":
                    if not {"depth_prepass", "lighting", "visibility"} <= frame["gpu_ms"].keys() or (
                            split and "material_resolve" not in frame["gpu_ms"]):
                        raise ValueError(f"{name}: incomplete direct stages")
                    steady.append(frame)
            samples.extend(steady)
            repeats.append({"raw": raw, "frame_tails": direct_frame_tails(steady, recovery=True),
                            "map_refresh_by_phase": map_refresh_samples(data["frames"])})
        table = checks[name] = {"minimum_headroom_bytes": min(headroom), "independent_control": control,
                                "frame_tails": direct_frame_tails(samples), "repeats": repeats}
        if min(headroom) < 0:
            issues.append(f"{name} memory budget")
        for group, (limit, keys) in groups.items():
            stats = distribution([sum(row["gpu_ms"].get(k, 0) for k in keys) for row in samples])
            table[group] = dict(limit_ms=limit, stages=keys, **stats)
            if stats["p95"] > limit:
                issues.append(f"{name} {group}")
        table["serialized_cpu_frame"] = distribution([row["cpu_ms"]["frame"] for row in samples])
        if table["serialized_cpu_frame"]["p95"] > DIRECT_FRAME_BUDGET_MS:
            issues.append(f"{name} serialized CPU frame")
    images = [root / cases[n]["images"]["final"]["file"] for n in checks]
    comparison = compare_linear(*images, (1920, 1080))
    if min(comparison["reference_rgb_mean"], comparison["candidate_rgb_mean"]) <= 1e-4:
        issues.append("insufficient direct workload radiance")
    if comparison["linear_rgb_relative_rmse"] is None or comparison["linear_rgb_relative_rmse"] > .002:
        issues.append("split linear error")
    return dict(passed=not issues, failures=issues, budgets=checks, split_comparison=comparison,
                scope={"budget": "serialized stationary source-frame p95 at native 1920x1080",
                       "controls": "independent untimed raster radiance and directional hard-shadow checks",
                       "tails": "observed source-frame overruns and recovery by repeat; no pacing gate",
                       "map_refresh": "observed map generation by phase; no dirty refresh budget"})


def shader_profile(root, cases):
    """Only compare ordinary timings. Diagnostic replays supply counts, never elapsed costs."""
    note = ("Differences of steady-state medians in ms. Each trial changes a complete workload. "
            "Deltas include scheduling, memory traffic and shader specialization and are not additive. "
            "Only split material resolve has an independent material timer. "
            "Cornell path counters come from a separate 128x128 replay, not software primary visibility.")
    rows = []
    for label, (control, variant) in SHADER_TRIALS.items():
        a, b = cases[control], cases[variant]
        if a["size"] != b["size"] or a["identity"]["hardware"] != b["identity"]["hardware"]:
            raise ValueError(f"{label}: different resolution or device")
        x, y = (case["summary"]["steady"]["gpu_ms"] for case in (a, b))
        for stage in ("frame", "lighting", "material_resolve", "surface", "depth_prepass"):
            if stage not in x and stage not in y:
                continue
            left, right = x.get(stage, {}), y.get(stage, {})
            rows.append(dict(trial=label, control=control, variant=variant, stage=stage,
                             control_ms=left.get("p50"), variant_ms=right.get("p50"),
                             delta_ms=right["p50"] - left["p50"] if left and right else None,
                             control_run_sd_ms=left.get("run_median_stddev"),
                             variant_run_sd_ms=right.get("run_median_stddev")))
    if "material_resolve" not in cases["direct-split"]["summary"]["steady"]["gpu_ms"] or (
            "material_resolve" in cases["direct-1080"]["summary"]["steady"]["gpu_ms"]):
        raise ValueError("Expected distinct split and fused material paths")

    def image(name):
        return root / cases[name]["images"]["final"]["file"]

    split = compare_linear(image("direct-1080"), image("direct-split"), cases["direct-split"]["size"])
    size = "x".join(map(str, cases["directional"]["size"]))
    full, diffuse, specular = (read_pfm(image(name), size) for name in
                              ("directional", "directional-diffuse", "directional-specular"))
    combined = rgb_error(full, (d + s for d, s in zip(diffuse, specular, strict=True)))
    for check in (split, combined):
        if check["linear_rgb_relative_rmse"] is None or check["linear_rgb_relative_rmse"] > .002:
            raise ValueError(f"Shader profile radiance mismatch: {check}")
    counts = {k: v["p50"] for k, v in cases["cornell"]["diagnostic_counters"].items()
              if k.startswith(("Path.", "Ray."))}
    with (root / "shader-trials.csv").open("w", newline="", encoding="utf-8") as file:
        writer = csv.DictWriter(file, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    print(note)
    for row in rows:
        if row["stage"] == "frame":
            print(f'  {row["trial"]}: {row["delta_ms"]:+.4f} ms')
    return dict(note=note, trials=rows, split_comparison=split, diffuse_plus_specular=combined,
                cornell_diagnostic_p50=counts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True, help=argparse.SUPPRESS)
    parser.add_argument("--preset", required=True, help=argparse.SUPPRESS)
    parser.add_argument("--fixture", action="append", choices=CONTROLS, help="Repeat to select cases. Default: full suite.")
    parser.add_argument("--pair-source", action="store_true",
                        help="Alternate each GPU repetition with an exact source run. Report image equality per pose.")
    parser.add_argument("--geometry-policy", choices=("fixture", "source", "gpu"), default="fixture",
                        help="Use authored source or TajsGeometry with matched raster visibility-buffer shading.")
    parser.add_argument("--list", action="store_true", help="List fixture IDs, dimensions and controls.")
    parser.add_argument("--geometry-culling", choices=("fixture", "off", "frustum", "history", "ordered"), default="fixture",
                        help="Override culling on geometry ID fixtures. Off also supports depth fixtures.")
    parser.add_argument("--geometry-instances", type=int, default=0, help="Override placement count on grid, overlap and occlusion fixtures.")
    parser.add_argument("--out", type=Path, default=ROOT / ".codex/temp/benchmarks")
    parser.add_argument("--compare", type=Path, help="Compare against a compatible render.json and its PFMs.")
    parser.add_argument("--size", type=image_size, default=None, help="16:9 raster and presentation dimensions.")
    parser.add_argument("--present", action="store_true", help="Present scene frames alongside the clear baseline.")
    parser.add_argument("--warmup", type=int, default=36, help="Discarded frames following cold and warm samples.")
    parser.add_argument("--frames", type=int, default=120, help="Measured frames per repeat, in multiples of 12.")
    parser.add_argument("--runs", type=int, default=3, help="Fresh process repeats, minimum two.")
    parser.add_argument("--qualify-direct", action="store_true", help="Gate native 1080p presented direct lighting at p95.")
    parser.add_argument("--profile-shaders", action="store_true",
                        help="Measure controlled workload deltas, split material timings and Cornell path counts.")
    args = parser.parse_args()
    if args.geometry_instances and (not 1 <= args.geometry_instances <= 131072 or not args.fixture
                                    or not set(args.fixture) <= {"geo-grid", "geo-overlap", "geo-occluded", "geo-partial", "geo-occlusion-route"}):
        parser.error("Use 1–131072 instances with explicit grid, overlap or occlusion fixtures.")
    if args.geometry_instances == 1 and "geo-occlusion-route" in args.fixture:
        parser.error("The occlusion route requires at least two instances.")
    culling_cases = set(GEOMETRY)
    if args.geometry_culling == "off":
        culling_cases.update(name + "-z" for name in GEOMETRY)
    if args.geometry_culling != "fixture" and (not args.fixture or not set(args.fixture) <= culling_cases):
        parser.error("Culling trials require explicit geometry ID fixtures.")
    if args.geometry_culling == "off" and args.geometry_policy == "gpu":
        parser.error("GPU detail selection requires culling.")
    if args.pair_source and (args.geometry_policy != "gpu" or args.compare):
        parser.error("--pair-source requires --geometry-policy gpu and no --compare")
    if args.geometry_policy != "fixture":
        eligible = {"unlit", "pbr", "directional", "geometry", "geometry-depth", "geometry-split-depth",
                    "geometry-degenerate-depth", "coverage", "textured", "layered", "shadow-static", "shadow-moving",
                    "indoor", "outdoor", "dynamic", "streaming", "direct-1080", "direct-split"}
        eligible.update(name for name in CONTROLS if name.startswith("geo-"))
        if not args.fixture or not set(args.fixture) <= eligible or args.profile_shaders or args.qualify_direct:
            parser.error("Geometry trials require explicit raster fixtures without qualification or profiling overrides.")
    if args.geometry_policy == "fixture" and not args.list and any(
            name.removesuffix("-z") == RESIDENT_RELIEF for name in args.fixture or ()):
        parser.error("Use an explicit source or GPU policy for the resident relief control.")
    if args.profile_shaders:
        if args.fixture or args.qualify_direct:
            parser.error("Shader profiling uses its own fixed fixture set.")
        args.fixture = [name for pair in SHADER_TRIALS.values() for name in pair] + ["cornell"]
    if args.qualify_direct:
        if args.fixture or args.size not in (None, "1920x1080") or args.frames < 120 or args.warmup < 36 or args.runs < 3:
            parser.error("Direct qualification fixes fixtures and 1080p and requires at least 3 runs, 36 warmup and 120 frames.")
        args.size, args.present = "1920x1080", True
        args.fixture = ["clear", "empty", "unlit", "pbr", "directional", "direct-1080", "direct-split"]
    args.size = tuple(map(int, (args.size or "640x360").split("x")))
    width, height = args.size
    if width * 9 != height * 16 or not 256 <= width <= 8192:
        parser.error("Use a 16:9 raster resolution with a width of 256 through 8192.")
    if not 2 <= args.runs <= 100 or any(n % PERIOD or not PERIOD <= n <= 10000 for n in (args.warmup, args.frames)):
        parser.error("Use 2–100 runs and positive multiples of 12 through 10000 for warmup and frames.")
    names = args.fixture or [name for name in CONTROLS if args.list or name.removesuffix("-z") != RESIDENT_RELIEF]
    configs = [request(args, name) for name in dict.fromkeys(names)]
    if args.list:
        for config in configs:
            print(config["fixture"], f'{config["width"]}x{config["height"]}', "control", CONTROLS[config["fixture"]] or "-")
        return 0
    args.exe = args.exe.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="render-", dir=args.out.resolve()))
    import winreg
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"Hardware\Description\System\CentralProcessor\0") as processor:
        model = winreg.QueryValueEx(processor, "ProcessorNameString")[0].strip()
    report = {"schema": VERSION, "utc": datetime.now(timezone.utc).isoformat(), "preset": args.preset,
              "cpu": model, "cpu_id": platform.processor(), "logical_processors": os.cpu_count(), "os": platform.platform(),
              "status": "incomplete", "cases": {}, "warmup": args.warmup, "frames": args.frames, "runs": args.runs,
              "short_run": args.frames < 120 or args.runs < 3 or args.warmup < 36}
    destination = output / "render.json"
    print(f"Report: {destination}", flush=True)
    try:
        baseline = None
        if args.compare:
            baseline = json.loads(args.compare.read_text(encoding="utf-8"))
            if (baseline["status"] != "passed" or any(baseline[k] != report[k] for k in
                    ("schema", "cpu", "os", "logical_processors", "preset"))):
                raise ValueError("Incompatible baseline host, preset, schema or status")
            report["baseline"] = str(args.compare.resolve())
        build = build_fingerprint(args.exe, args.exe.parent / "assets")
        if not build["shader_sha256"]:
            raise ValueError("No staged shader identities")
        report.update(build=build, source=sources(args.exe))
        args.source_commit = report["source"]["commit"]
        for config in configs:
            name = config["fixture"]
            print(f"Running {name}", flush=True)
            assets = report["source"]["assets"]
            if name in ("studio", "courtyard"):
                assets = dict(assets, pack=report["source"]["fixture_pack"])
            result = measure(args, output, config, assets)
            report["cases"][name] = result
            if baseline:
                result["change"] = compare_case(result, baseline["cases"][name], output, args.compare.parent)
            stats = result["summary"]["changing" if name in CHANGING else "steady"]["gpu_ms"]["frame"]
            print(f"  GPU ms  median {stats['p50']:.4f}  p95 {stats['p95']:.4f}  p99 {stats['p99']:.4f}  "
                  f"run median SD {stats['run_median_stddev']:.4f}", flush=True)
            destination.write_text(json.dumps(report, allow_nan=False), encoding="utf-8")
        check_equivalence(output, report["cases"])
        write_summary(output, report["cases"])
        if args.profile_shaders:
            report["shader_profile"] = shader_profile(output, report["cases"])
        if build != build_fingerprint(args.exe, args.exe.parent / "assets") or sources(args.exe) != report["source"]:
            raise ValueError("Source, executable or shaders changed during the benchmark")
        if args.qualify_direct:
            report["qualification"] = qualify_direct(output, report["cases"])
            if not report["qualification"]["passed"]:
                raise ValueError(f"Missed budgets: {report['qualification']['failures']}")
        report["status"] = "passed"
    except (OSError, ValueError, TypeError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        report.update(status="failed", error=str(error))
        print(f"Renderer benchmark failed: {error}", file=sys.stderr)
    destination.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    return int(report["status"] != "passed")


if __name__ == "__main__":
    sys.exit(main())
