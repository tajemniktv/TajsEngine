"""Admission and identity checks for the native renderer benchmark reports."""

import copy
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "benchmarks"))
from render import HARDWARE_KEYS, compare_case, identity, validate


class RendererBenchmarkTests(unittest.TestCase):
    def setUp(self):
        self.config = dict(schema=1, fixture="streaming", width=320, height=180, warmup=12, frames=12, present=False)
        hardware = dict.fromkeys(HARDWARE_KEYS, False)
        hardware.update(driver="v1", adapter="fixture", ray_counters=False, submission_counters=False, detailed_gpu=False)
        frames = []
        for i, phase in enumerate(["cold", "warm"] + ["warmup"] * 12 + ["changing"] * 12):
            frames.append({
                "phase": phase, "pose": max(0, i - 2) % 12, "generated": False,
                "render_size": [320, 180], "output_size": [320, 180],
                "settings_index": 0, "submission_id": 100 + i, "camera": [0, 0, -4, 0, 0],
                "gpu_ms": {"direct_list": 2, "covered": 3, "frame": 4},
                "memory_bytes": {"allocated": 20, "peak_allocated": 30},
                "cpu_ms": dict(frame=6, prepare=1, acquire=1, record=1, submit=1, synchronize=2),
            })
        self.data = dict(schema=1, fixture="streaming", hardware=hardware, present=False,
                         configuration="RelWithDebInfo", compiler="Clang", diagnostic=False, frames=frames,
                         settings=[dict(denied_resources=[], fallback_reasons=[], effective_settings={"shadow": "hard"},
                                        requested_settings={"shadow": "hard"}, providers={})])

    def test_incomplete_or_unmatched_sample_rejected(self):
        validate(self.data, self.config, False)
        for key, value in (("pose", 4), ("generated", True), ("submission_id", 100), ("phase", "steady"),
                           ("render_size", [160, 90]), ("output_size", [640, 360]),
                           ("gpu_ms", {"direct_list": 2, "covered": 5, "frame": 4}),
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
