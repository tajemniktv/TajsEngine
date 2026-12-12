"""Verify moving-camera timing selection without requiring a graphics device."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "benchmarks"))
from motion import distribution, pose, summarize


class MotionBenchmarkTests(unittest.TestCase):
    def setUp(self):
        self.poses = [pose("hillside", t) for t in (0, 0.5, 1)]
        self.captures = []
        for i, (camera, ms) in enumerate(zip(self.poses, (80, 2, 4), strict=True)):
            self.captures.append({
                "camera": {"position_m": camera[:3], "yaw_rad": camera[3], "pitch_rad": camera[4]},
                "output": "lighting", "technique": "hard",
                "route_sample": {"submission_id": i + 1, "gpu_ms": ms, "cpu_record_ms": 1, "draw_wait_ms": ms + 1,
                                 "adapter_luid": [0, 1], "terrain_chunks": 4, "terrain_triangles": 100},
                "stages": {"lighting": {"executed": True, "milliseconds": 1},
                           "shadow": {"executed": i != 1, "milliseconds": 0.5 if i != 1 else None}},
                "providers": {"visibility": {"effective": "hard_shadows"}},
            })

    def test_excludes_warmup_and_cached_passes(self):
        summary = summarize(self.captures, self.poses, 1, "hard")
        self.assertEqual(summary["gpu_ms"]["p50"], 3)
        self.assertEqual(summary["gpu_ms"]["p95"], 4)
        self.assertEqual(summary["draw_wait_ms"]["p50"], 4)
        self.assertEqual(summary["gpu_stage_ms"]["shadow"]["count"], 1)
        self.assertEqual(distribution(range(1, 101))["p95"], 95)

    def test_rejects_missing_timing_and_reused_submission(self):
        for key, invalid in (("gpu_ms", None), ("gpu_ms", float("nan")), ("submission_id", 2)):
            with self.subTest(key=key, invalid=invalid):
                last = self.captures[-1]["route_sample"]
                old, last[key] = last[key], invalid
                with self.assertRaises(ValueError):
                    summarize(self.captures, self.poses, 1, "hard")
                last[key] = old

    def test_rejects_wrong_or_incomplete_route(self):
        for poses in (self.poses[:-1], list(reversed(self.poses))):
            with self.assertRaises(ValueError):
                summarize(self.captures, poses, 1, "hard")


if __name__ == "__main__":
    unittest.main()
