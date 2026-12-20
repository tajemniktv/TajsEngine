"""Verify benchmark frame selection and linear image comparison on the CPU."""

import math
import json
from unittest.mock import patch
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "benchmarks"))
from render_metrics import compare_linear, summarize
from render import SHADER_TRIALS, qualify_direct, shader_profile


def frame(index, elapsed, phase="steady"):
    return {
        "phase": phase, "submission_id": index, "generated": False,
        "cpu_ms": {"record": 1, "sync": elapsed + 1},
        "gpu_ms": {"frame": elapsed, "lighting": elapsed * .8},
        "memory_bytes": {"allocated": 100, "peak_allocated": 150},
        "counters": {"draws": 2},
    }


class BenchmarkMetricsTests(unittest.TestCase):
    def test_isolate_phases_and_preserve_overlap_and_cache_hits(self):
        runs = []
        for offset in (0, 4):
            run = [frame(1, 200, "cold"), frame(2, 20, "warm"), frame(3, 10, "warmup"),
                   frame(4, 2 + offset), frame(5, 4 + offset)]
            runs.append(run)
        runs[0][3]["gpu_ms"]["shadow"] = 1.5
        runs[1][4]["memory_bytes"]["peak_allocated"] = 400
        result = summarize(runs)
        self.assertEqual(result["cold"]["gpu_ms"]["frame"]["p50"], 200)
        self.assertEqual(result["warm"]["gpu_ms"]["frame"]["p50"], 20)
        self.assertEqual(result["warmup"]["gpu_ms"]["frame"]["p50"], 10)
        measured = result["steady"]
        self.assertEqual(measured["frames"], 4)
        self.assertEqual(measured["cpu_ms"]["sync"]["p50"], 6)
        self.assertEqual(measured["memory_bytes"]["allocated"]["p50"], 100)
        self.assertEqual(measured["memory_bytes"]["peak_allocated"]["max"], 400)
        self.assertEqual(measured["counters"]["draws"]["p99"], 2)
        gpu = measured["gpu_ms"]
        # First frame lasts 2 ms even though overlapping stages add up to 3.1 ms.
        self.assertEqual(gpu["frame"]["min"], 2)
        self.assertEqual(gpu["frame"]["p50"], 5)
        self.assertAlmostEqual(gpu["frame"]["stddev"], math.sqrt(20 / 3))
        self.assertEqual(gpu["frame"]["run_medians"], [3, 7])
        self.assertAlmostEqual(gpu["frame"]["run_median_stddev"], math.sqrt(8))
        self.assertEqual(gpu["shadow"]["count"], 1)
        self.assertEqual(gpu["shadow"]["run_medians"], [1.5, None])
        self.assertIsNone(gpu["shadow"]["run_median_stddev"])

    def test_nearest_rank_tails(self):
        run = [frame(i, 101 - i, "changing") for i in range(1, 101)]
        elapsed = summarize([run])["changing"]["gpu_ms"]["frame"]
        self.assertEqual((elapsed["p50"], elapsed["p95"], elapsed["p99"]), (50.5, 95, 99))

    def test_rejects_unmatched_generated_or_invalid_frames(self):
        first = frame(1, 2)
        for second in (frame(1, 3), frame(2, 3) | {"generated": True}, frame(2, 3, "unknown"),
                       frame(2, 3) | {"gpu_ms": {"lighting": 2}}, frame(2, 0), frame(2, float("nan")),
                       frame(2, 3) | {"cpu_ms": {"sync": -1}}, frame(2, 3) | {"memory_bytes": {"allocated": None}}):
            with self.subTest(second=second), self.assertRaises(ValueError):
                summarize([[first, second]])
        for runs in ([], [[]], [[first], [first, frame(2, 2)]], [[first], [frame(1, 2, "changing")]]):
            with self.subTest(runs=runs), self.assertRaises(ValueError):
                summarize(runs)


class LinearMetricsTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.reference = Path(directory.name) / "reference.pfm"
        self.candidate = Path(directory.name) / "candidate.pfm"

    @staticmethod
    def write(path, *pixels):
        path.write_bytes(b"PF\n1 1\n-1.0\n" + struct.pack(f"<{len(pixels)}f", *pixels))

    def test_hdr_radiance_and_signed_energy_drift(self):
        self.write(self.reference, 0, 2, 4)
        self.write(self.candidate, 1, 2, 0)
        metrics = compare_linear(self.reference, self.candidate, (1, 1))
        self.assertFalse(metrics["exact"])
        self.assertEqual(metrics["linear_rgb_max_abs_error"], 4)
        self.assertAlmostEqual(metrics["linear_rgb_mae"], 5 / 3)
        self.assertAlmostEqual(metrics["linear_rgb_rmse"], math.sqrt(17 / 3))
        self.assertAlmostEqual(metrics["linear_rgb_relative_rmse"], math.sqrt(17 / 20))
        self.assertEqual(metrics["relative_energy_change"], -.5)

    def test_black_replay_has_no_relative_scale(self):
        self.write(self.reference, 0, 0, 0)
        metrics = compare_linear(self.reference, self.reference, (1, 1))
        self.assertTrue(metrics["exact"])
        self.assertIsNone(metrics["linear_rgb_relative_rmse"])
        self.assertIsNone(metrics["relative_energy_change"])

    def test_shader_contrasts_and_linear_recombination(self):
        root = self.reference.parent
        cases = {"cornell": {"diagnostic_counters": {"Path.Steps": {"p50": 17}}}}
        for name in {name for pair in SHADER_TRIALS.values() for name in pair}:
            path = root / f"{name}.pfm"
            self.write(path, *([1 if name in ("directional-diffuse", "directional-specular") else 2] * 3))
            sample = frame(1, 3 if name == "directional" else 2)
            if name == "direct-split":
                sample["gpu_ms"]["material_resolve"] = .1
            cases[name] = dict(size=[1, 1], identity={"hardware": "test"}, summary=summarize([[sample]]),
                               images={"final": {"file": path.name}})
        result = shader_profile(root, cases)
        self.assertEqual(result["cornell_diagnostic_p50"], {"Path.Steps": 17})
        self.assertEqual(result["diffuse_plus_specular"]["linear_rgb_max_abs_error"], 0)
        rows = {(row["trial"], row["stage"]): row for row in result["trials"]}
        self.assertEqual(rows["Add direct specular", "frame"]["delta_ms"], 1)
        self.assertIsNone(rows["Split material resolve", "material_resolve"]["delta_ms"])
        self.write(root / "directional-diffuse.pfm", 1, 2, 1)
        with self.assertRaisesRegex(ValueError, "radiance mismatch"):
            shader_profile(root, cases)
        cases["directional"]["size"] = [2, 1]
        with self.assertRaisesRegex(ValueError, "different resolution"):
            shader_profile(root, cases)

    def test_reject_corrupt_or_mismatched_images(self):
        self.write(self.reference, 0, 1, 2)
        for bad in ((0, 1), (0, 1, 2, 3), (0, -1, 2), (0, 1, float("inf")), (float("nan"), 1, 2)):
            self.write(self.candidate, *bad)
            with self.subTest(pixels=bad), self.assertRaises(RuntimeError):
                compare_linear(self.reference, self.candidate, (1, 1))
        with self.assertRaises(RuntimeError):
            compare_linear(self.reference, self.reference, (2, 1))


class DirectQualificationTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.cases = {}
        for name in ("direct-1080", "direct-split"):
            split = name == "direct-split"
            settings = dict(primary_visibility="raster",
                            material_resolve="split" if split else "fused",
                            lighting_transport="composable", direct_diffuse=True, direct_specular=True,
                            surface_emission=True, shadows_enabled=True, shadow_method="shadow_maps", shadow_filter="hard",
                            frame_generation=False, reconstruction_enabled=False, ao_enabled=False,
                            transmission=False, participating_media=False, visible_background=False,
                            environment_lighting=False, diffuse_indirect_enabled=False, specular_indirect_enabled=False)
            frame = dict(phase="steady", gpu_ms=dict(frame=7, shadow=.5, local_shadows=.5, visibility=.2,
                                                    depth_prepass=1, lighting=2, material_resolve=2 if split else 0),
                         cpu_ms=dict(frame=8), memory_bytes=dict(dxgi_local_budget=10, dxgi_local_peak_sampled=7, peak_allocated=8))
            sample = dict(settings=[dict(effective_settings=settings, denied_resources=[], fallback_reasons=[])], frames=[frame])
            controls = dict(material_resolve="split" if split else "fused", extent=[321, 181], normal_incidence={
                lobe: dict(actual=[1, 2, 3], expected=[1, 2, 3]) for lobe in (
                    "directional_diffuse", "directional_specular", "directional_combined", "spot_combined")},
                hard_shadow=dict(occluded=.05, exposed=1, maximum_ratio=.25))
            self.cases[name] = dict(raw=[name], images=dict(final=dict(file="endpoint.pfm")), direct_control=controls)
            (self.root / name).write_text(json.dumps(sample))

    def change(self, update):
        path = self.root / "direct-split"
        sample = json.loads(path.read_text())
        update(sample)
        path.write_text(json.dumps(sample))

    @patch("render.compare_linear", return_value={"linear_rgb_relative_rmse": 0., "reference_rgb_mean": .1, "candidate_rgb_mean": .1})
    def test_budget_and_peak_transient_failure(self, compare):
        result = qualify_direct(self.root, self.cases)
        self.assertTrue(result["passed"])
        self.assertEqual(result["budgets"]["direct-split"]["minimum_headroom_bytes"], 2)
        self.change(lambda d: d["frames"][0]["memory_bytes"].update(peak_allocated=11))
        self.change(lambda d: d["frames"][0]["gpu_ms"].update(material_resolve=4))
        result = qualify_direct(self.root, self.cases)
        self.assertFalse(result["passed"])
        self.assertCountEqual(result["failures"], ["direct-split memory budget", "direct-split material"])

    def test_quality_fallback_cannot_qualify(self):
        self.change(lambda d: d["settings"][0]["effective_settings"].update(shadows_enabled=False))
        with self.assertRaisesRegex(ValueError, "shadows_enabled"):
            qualify_direct(self.root, self.cases)

    @patch("render.compare_linear", return_value={"linear_rgb_relative_rmse": 0.})
    def test_matched_endpoints_cannot_hide_missing_radiance_or_shadow(self, compare):
        for case in self.cases.values():
            case["direct_control"]["normal_incidence"]["directional_specular"]["actual"] = [0, 0, 0]
        with self.assertRaisesRegex(ValueError, "directional_specular"):
            qualify_direct(self.root, self.cases)
        for case in self.cases.values():
            case["direct_control"]["normal_incidence"]["directional_specular"]["actual"] = [1, 2, 3]
            case["direct_control"]["hard_shadow"]["occluded"] = 1
        with self.assertRaisesRegex(ValueError, "hard-shadow control failed"):
            qualify_direct(self.root, self.cases)
        compare.assert_not_called()

    @patch("render.compare_linear", return_value={"linear_rgb_relative_rmse": 0., "reference_rgb_mean": .1, "candidate_rgb_mean": .1})
    def test_stationary_budget_keeps_tail_and_cold_map_generation_visible(self, compare):
        def replay(data):
            frame = data["frames"][0]
            steady = dict(frame, gpu_ms={key: value for key, value in frame["gpu_ms"].items()
                                        if key not in ("shadow", "local_shadows")})
            stall = dict(steady, gpu_ms=dict(steady["gpu_ms"], frame=100), cpu_ms=dict(frame=100))
            data["frames"] = [dict(frame, phase="cold")] + [steady] * 114 + [stall] * 6

        self.change(replay)
        result = qualify_direct(self.root, self.cases)
        self.assertTrue(result["passed"])
        split = result["budgets"]["direct-split"]
        self.assertEqual(split["frame"]["p95"], 7)
        self.assertEqual(split["frame_tails"]["gpu_ms"]["p99"], 100)
        repeat = split["repeats"][0]
        self.assertEqual(repeat["frame_tails"]["cpu_ms"]["unrecovered_tail"], 6)
        self.assertEqual(repeat["map_refresh_by_phase"]["shadow"].keys(), {"cold"})

    def test_one_white_pixel_in_matching_1080p_endpoints_cannot_qualify(self):
        width, height = 1920, 1080
        with (self.root / "endpoint.pfm").open("wb") as image:
            image.write(f"PF\n{width} {height}\n-1.0\n".encode())
            image.write(struct.pack("<fff", 1, 1, 1))
            image.write(bytes((width * height - 1) * 12))
        result = qualify_direct(self.root, self.cases)
        self.assertFalse(result["passed"])
        self.assertEqual(result["failures"], ["insufficient direct workload radiance"])

    def test_shadow_filter_change_cannot_qualify(self):
        for value in ("filtered", "contact_hardening", None):
            with self.subTest(shadow_filter=value):
                self.change(lambda d: d["settings"][0]["effective_settings"].update(shadow_filter=value))
                with self.assertRaisesRegex(ValueError, "shadow_filter"):
                    qualify_direct(self.root, self.cases)


if __name__ == "__main__":
    unittest.main()
