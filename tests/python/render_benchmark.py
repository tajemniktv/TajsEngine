"""Admission and identity checks for the native renderer benchmark reports."""

import copy
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "benchmarks"))
from render import measure, CONTROLS, HARDWARE_KEYS, PRIMITIVES, RESIDENT_RELIEF, check_equivalence, compare_case, identity, native_source_build
from render import compare_relief_pair, relief_page_route, validate, validate_primary, validate_relief_route


class RendererBenchmarkTests(unittest.TestCase):
    def test_pressure_depth_miss_is_recorded_and_resident_miss_rejected(self):
        case = {"identity": {"request": {"fixture": "geo-relief-route-z"}},
                "relief_projection": {"near_m": 1, "far_m": 2, "depth_limit_m": .003},
                "images": {"final": {"file": "final.pfm"}}, "size": (1, 1)}
        with patch("render.read_pfm", side_effect=[[.5]*3, [0.]*3]*2):
            point = compare_relief_pair(case, case, Path("."))["final"]
            self.assertAlmostEqual(point["axial_max_abs_error_m"], 1/3)
            self.assertFalse(point["meets_resident_depth_target"])
            case["identity"]["request"]["fixture"] = RESIDENT_RELIEF + "-z"
            with self.assertRaisesRegex(ValueError, "paired relief depth error"):
                compare_relief_pair(case, case, Path("."))

    def test_native_build_revision_cannot_be_substituted_by_checkout(self):
        data = {"source_build": {"commit": "recorded", "dirty": True}}
        self.assertEqual(native_source_build(data, "recorded"), data["source_build"])
        with self.assertRaisesRegex(ValueError, "does not match runner checkout"):
            native_source_build(data, "current")
        data["source_build"]["dirty"] = "false"
        with self.assertRaisesRegex(ValueError, "does not match runner checkout"):
            native_source_build(data, "recorded")

    def test_paired_runs_alternate_before_separate_diagnostics(self):
        order = []

        def trial(args, output, config, assets):
            for i in range(args.runs + 1):
                order.append((config["geometry_policy"], i))
                yield None
            times = dict.fromkeys(("p50", "p95", "p99", "max"), 2 if config["geometry_policy"] == "gpu" else 3)
            yield {"identity": {"hardware": "same"}, "images": {"final": {"sha256": config["geometry_policy"]}},
                   "repetitions": [{"poses": "same", "gpu_ms": times}] * args.runs}

        with patch("render.measurement_steps", trial):
            result = measure(SimpleNamespace(pair_source=True, runs=2), Path("."),
                             {"fixture": "streaming", "geometry_policy": "gpu"}, {})
        self.assertEqual(order, [("source", 0), ("gpu", 0), ("gpu", 1), ("source", 1), ("source", 2), ("gpu", 2)])
        self.assertEqual(result["same_image"], {"final": False})
        self.assertEqual(result["paired_gpu"]["gpu_ms.p99"]["improved_pairs"], 2)

    def test_settled_relief_rejects_replacement_and_requires_distinct_pages(self):
        rows = []
        for i, x in enumerate((-6, -6, -3, -3, 0, 0, 6, 6, 3, 3, 0, 0)):
            counters = dict(authored_sections=1, detail_page_staging_bytes=0, detail_page_patch=0,
                            detail_recovered_sections=0, detail_unmet_pages=0, detail_recovery_growth_bytes=0,
                            detail_spare_bytes=0, detail_recycled_buffers=0, detail_pages_resident=2,
                            detail_fully_resident=1, detail_pending_sources=0, detail_page_loads=0, mesh_page_uploads=0)
            pages = [dict(entity=1, page=p, lod=0, backing=2, geometry=101 + p, winning_pixels=2) for p in (1, 2)]
            rows.append(dict(phase="changing", pose=i, camera=[x], counters=counters, detail_upload_ranges=[],
                             cpu_ms={"detail_assemble": 0}, relief_page_rows=pages))
        validate_relief_route(rows, RESIDENT_RELIEF, "gpu")
        for field in ("detail_recovered_sections", "detail_recovery_growth_bytes", "detail_unmet_pages"):
            rows[3]["counters"][field] = 1
            with self.assertRaisesRegex(ValueError, "exact recovery|missed current demand"):
                validate_relief_route(rows, RESIDENT_RELIEF, "gpu")
            rows[3]["counters"][field] = 0
        with self.assertRaisesRegex(ValueError, "unexpected transition or stationary upload"):
            validate_relief_route(rows, "geo-relief-route", "gpu")
        rows[0]["counters"]["detail_page_staging_bytes"] = 32768
        with self.assertRaisesRegex(ValueError, "unexpected transition or stationary upload"):
            validate_relief_route(rows, RESIDENT_RELIEF, "gpu")
        rows[0]["counters"]["detail_page_staging_bytes"] = 0
        rows[0]["detail_upload_ranges"] = [[0, 1, 0, 128]]
        with self.assertRaisesRegex(ValueError, "resident detail changed"):
            validate_relief_route(rows, RESIDENT_RELIEF, "gpu")
        config = {"width": 2, "height": 2, "geometry_policy": "gpu"}
        self.assertEqual(len(relief_page_route(rows, config)), 12)
        rows[7]["relief_page_rows"][1]["geometry"] = 222
        with self.assertRaisesRegex(ValueError, "page identity changed"):
            relief_page_route(rows, config)
        rows[7]["relief_page_rows"][1]["page"] = 1
        with self.assertRaisesRegex(ValueError, "two distinct detail pages"):
            relief_page_route(rows, config)

    def setUp(self):
        self.config = dict(schema=1, fixture="streaming", width=320, height=180, warmup=12, frames=12, present=False)
        options = dict(geometry_policy="fixture", geometry_culling="fixture", geometry_instances=0)
        self.config.update(options)
        hardware = dict.fromkeys(HARDWARE_KEYS, False)
        hardware.update(driver="v1", adapter="fixture", ray_counters=False, submission_counters=False, detailed_gpu=False)
        frames = []
        for i, phase in enumerate(["cold", "warm"] + ["warmup"] * 12 + ["changing"] * 12):
            frames.append({
                "phase": phase, "pose": max(0, i - 2) % 12, "generated": False,
                "render_size": [320, 180], "output_size": [320, 180],
                "settings_index": 0, "submission_id": 100 + i, "camera": [0, 0, -4, 0, 0],
                "gpu_ms": {"direct_list": 2, "covered": 3, "frame": 4, "direct_list_overlap": 0, "direct_list_gap": 1},
                "memory_bytes": {"allocated": 20, "peak_allocated": 30},
                "cpu_ms": dict(frame=6, prepare=1, acquire=1, record=1, submit=1, synchronize=2),
            })
        self.data = dict(**options, schema=1, fixture="streaming", hardware=hardware, present=False,
                         configuration="RelWithDebInfo", compiler="Clang", diagnostic=False, frames=frames,
                         settings=[dict(denied_resources=[], fallback_reasons=[], effective_settings={"shadow": "hard", "primary_visibility": "raster"},
                                        requested_settings={"shadow": "hard"}, providers={"primary": {"effective": "raster"}})])

    def test_primary_provider_and_ordered_culling_must_execute(self):
        effective = dict(primary_visibility="raster", gpu_frustum_culling=True,
                         gpu_occlusion_culling=True, depth_prediction="ordered_prefix")
        decision = dict(effective_settings=effective, providers=dict(primary=dict(effective="raster")))
        gpu = dict.fromkeys(("culling", "depth_prepass", "depth_pyramid", "occlusion_culling"), .1)
        validate_primary("geometry-depth", decision, gpu)
        for stage in gpu:
            with self.subTest(stage=stage), self.assertRaisesRegex(ValueError, "ordered Hi-Z"):
                validate_primary("geometry-depth", decision, {k: v for k, v in gpu.items() if k != stage})
        with self.assertRaisesRegex(ValueError, "provider"):
            validate_primary("directional-software", decision, gpu)
        effective["primary_visibility"] = "software_ray"
        with self.assertRaisesRegex(ValueError, "provider"):
            validate_primary("directional-software", decision, gpu)
        decision["providers"]["primary"]["effective"] = "software_primary"
        validate_primary("directional-software", decision, gpu)
        validate_primary("cornell", decision, gpu)

    def test_every_engine_primitive_has_an_independent_depth_control(self):
        self.assertEqual(len(set(PRIMITIVES)), 7)
        for primitive in PRIMITIVES:
            self.assertEqual(CONTROLS[primitive], primitive + "-z")
            self.assertIsNone(CONTROLS[primitive + "-z"])

    def test_depth_and_id_coverage_checked_at_every_pose(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            def capture(name, values):
                (root / name).write_bytes(b"PF\n2 1\n-1.0\n" + struct.pack("<6f", *values))
                return {"file": name}
            ids = capture("ids.pfm", (0, 0, 0, 1, 0, 1))
            depth = capture("depth.pfm", (1, 1, 1, .6, .6, .6))
            cases = {"geo-rigid": dict(size=[2, 1], images={"pose-0": ids, "final": ids}),
                     "geo-rigid-z": dict(size=[2, 1], images={"pose-0": depth, "final": depth})}
            check_equivalence(root, cases)
            self.assertEqual(cases["geo-rigid"]["depth_coverage_matches"], 2)
            cases["geo-rigid"]["images"]["pose-0"] = capture("stale.pfm", (1, 0, 0, 0, 0, 0))
            with self.assertRaisesRegex(ValueError, "pose-0"):
                check_equivalence(root, cases)

    def test_bad_first_diagnostic_frame_cannot_hide_behind_valid_final_frame(self):
        self.data["diagnostic"] = True
        self.data["hardware"].update(ray_counters=True, submission_counters=True, detailed_gpu=True)
        self.config["fixture"] = self.data["fixture"] = "unlit"
        for row in self.data["frames"]:
            row["pose"] = 0
            if row["phase"] == "changing":
                row["phase"] = "steady"
            row["counters"] = dict(visible_receivers=1, receiver_pixels=320 * 90)
        validate(self.data, self.config, True)
        self.data["frames"][0]["counters"]["visible_receivers"] = 0
        with self.assertRaisesRegex(ValueError, "receiver coverage"):
            validate(self.data, self.config, True)

    def test_incomplete_or_unmatched_sample_rejected(self):
        validate(self.data, self.config, False)
        for key, value in (("settings_index", -1), ("settings_index", 1), ("pose", 4), ("generated", True), ("submission_id", 100), ("phase", "steady"),
                           ("render_size", [160, 90]), ("output_size", [640, 360]),
                           ("gpu_ms", {"direct_list": 2, "covered": 5, "frame": 4}),
                           ("gpu_ms", {"direct_list": 2, "covered": 3, "frame": 4, "direct_list_overlap": 0, "direct_list_gap": 2}),
                           ("memory_bytes", {"allocated": 50, "peak_allocated": 30})):
            with self.subTest(field=key), self.assertRaises(ValueError):
                data = copy.deepcopy(self.data)
                data["frames"][-1][key] = value
                validate(data, self.config, False)
        self.data["frames"].pop()
        with self.assertRaises(ValueError):
            validate(self.data, self.config, False)

    def test_diagnostics_and_fallback_cannot_enter_ordinary_timings(self):
        for field in ("api_validation", "gpu_validation", "ray_counters", "submission_counters", "detailed_gpu"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                data = copy.deepcopy(self.data)
                data["hardware"][field] = True
                validate(data, self.config, False)
        self.data["settings"][0]["fallback_reasons"] = ["unsupported"]
        with self.assertRaisesRegex(ValueError, "fallback"):
            validate(self.data, self.config, False)

    def test_proxy_is_distinct_from_generation_and_has_present_cost(self):
        self.config["present"] = self.data["present"] = self.data["present_proxy"] = True
        with self.assertRaisesRegex(ValueError, "CPU boundary"):
            validate(self.data, self.config, False)
        for row in self.data["frames"]:
            row["cpu_ms"]["present"] = .1
        validate(self.data, self.config, False)

    def test_compare_matches_actual_view_driver_and_provider(self):
        baseline = identity(self.data)
        self.data["frames"][0]["submission_id"] = 1
        self.assertEqual(identity(self.data), baseline)
        for change in ("camera", "driver", "provider"):
            other = copy.deepcopy(self.data)
            if change == "camera":
                other["frames"][15]["camera"][0] += .2
            elif change == "driver":
                other["hardware"]["driver"] = "v2"
            else:
                other["settings"][0]["effective_settings"]["shadow"] = "off"
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "Incompatible"):
                compare_case({"identity": identity(other)}, {"identity": baseline}, Path(), Path())

    def test_changed_baseline_image_rejected_before_comparison(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "final.pfm").write_bytes(b"replaced")
            case = dict(identity={}, runs=3, summary={}, images={"final": {"file": "final.pfm", "sha256": "old"}})
            with self.assertRaisesRegex(ValueError, "image changed"):
                compare_case(case, case, root, root)


if __name__ == "__main__":
    unittest.main()
