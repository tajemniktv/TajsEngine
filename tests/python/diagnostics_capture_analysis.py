"""CPU-only contracts for analysis of existing native render captures."""

import copy
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "profiling"))
from analyze_capture import analyze, interval_union


def fixture():
    def event(identity, parent, begin, end, kind, label):
        return {"id": identity, "parent_id": parent, "thread": 1, "begin": begin, "end": end, "kind": kind,
                "status": 0, "category": 6, "label": label, "boundary_truncated": False}
    events = [event(1, 0, 0, 100000, 0, "parent"), event(2, 1, 10000, 40000, 0, "child"),
              event(3, 1, 60000, 80000, 4, "wait")]
    for identity, first, last in ((4, 1000, 1100), (5, 1100, 1300)):
        events.append({**event(identity, 0, 90000, 90000, 6, "GPU pass"), "frame_id": 100, "related_id": 77,
                       "payload": [first, last, 10000000, 22], "value": (last - first) / 10000})
    frame = {"kind": 1, "id": 100, "sequence": 1, "renderer_id": 10, "recording_id": 11, "submission_id": 77,
             "fence_value": 4, "scene_image_id": 100, "host_id": 0, "view_id": 0, "status": 0, "gpu_status": 0,
             "reused_image": False, "generated": False, "gpu_elapsed_ms": .03, "sample_begin": 0, "sample_end": 1,
             "width": 320, "height": 240, "settings_revision": 1, "scene_revision": 1, "camera_revision": 1,
             "project_generation": 1}
    counters = {"contention_drops": 0, "event_queue_overflows": 0, "frame_queue_overflows": 0}
    return {"format": "tajs.diagnostics.session", "version": 1, "clock_name": "fixture", "clock_domain": 1,
            "clock_frequency": 1000000, "begin": 0, "trigger": 0, "end": 100000, "events": events, "frames": [frame],
            "complete": True, "truncated": False, "dropped_events": 0, "dropped_frames": 0,
            "statistics_begin": counters.copy(), "statistics_end": counters.copy(),
            "manifest": {"metadata": {"pending_event_reservations": "0", "pending_frame_reservations": "0"}}}


class CaptureAnalysisTest(unittest.TestCase):
    def test_nested_wall_time_is_not_double_counted(self):
        result = analyze(fixture(), 1, (320, 240), 1, True)
        self.assertTrue(result["passed"], result["errors"])
        parent = next(row for row in result["longest_cpu_scopes"] if row["label"] == "parent")
        self.assertEqual(parent["inclusive_ms"], 100)
        self.assertEqual(parent["recorded_child_exclusive_wall_ms"], 50)
        self.assertEqual(result["thread_wall_coverage"][0]["instrumented_union_ms"], 100)
        self.assertEqual(result["thread_wall_coverage"][0]["explicit_wait_union_ms"], 20)
        self.assertAlmostEqual(result["scene_gpu_elapsed_sum_ms"], .03)

    def test_scene_clock_includes_cached_edges_without_summing_overlap(self):
        source = fixture()
        source["events"][-1].update(payload=[1080, 1300, 10000000, 22], value=.022)
        source["events"].append({**source["events"][-1], "id": 6, "status": 3,
                                 "payload": [1300, 1340, 10000000, 22], "value": 0})
        source["frames"][0]["gpu_elapsed_ms"] = .034
        result = analyze(source)
        self.assertTrue(result["passed"], result["errors"])
        self.assertTrue(result["scene_frame_checks"][0]["scene_interval_verified"])
        source["frames"][0]["gpu_elapsed_ms"] = .032
        self.assertFalse(analyze(source)["passed"])
        source["frames"][0]["gpu_elapsed_ms"] = .034
        source["events"][-1]["payload"][-1] = 23
        self.assertFalse(analyze(source)["passed"])

    def test_correlates_queue_by_submission_and_calibration_by_recording(self):
        source = fixture()
        sample = source["events"][-1]
        for i, (name, start, end, owner) in enumerate((
                ("GPU.Submission.Envelope", 900, 2000, 22),
                ("UI.Composition.Complete", 1300, 1600, 22),
                ("UI.Composition.Complete", 1500, 1800, 22),
                ("UI.Composition.Complete", 1800, 1900, 23))):
            source["events"].append({**sample, "id": 6 + i, "label": name, "frame_id": 0,
                                     "payload": [start, end, 10000000, owner]})
        source["events"].append({**sample, "id": 10, "label": "GPU.Queue.ClockCalibration",
                                 "kind": 12, "related_id": 11, "payload": [700, 0, 10000000, 1000000]})
        row = analyze(source)["scene_frame_checks"][0]["queue_evidence"]
        self.assertEqual(row["submission_envelope_ms"], .11)
        self.assertEqual(row["submission_ui_union_ms"], .05)
        self.assertEqual(row["calibration_to_envelope_start_ms"], .02)
        self.assertEqual(row["longest_stage_ms"], .02)
        self.assertEqual(row["outside_active_stages_ms"], 0)
        source["events"][5]["related_id"] = 78
        isolated = analyze(source)["scene_frame_checks"][0]["queue_evidence"]
        self.assertNotIn("submission_envelope_ms", isolated)
        self.assertNotIn("submission_ui_union_ms", isolated)

    def test_raw_gpu_tick_disagreement_fails(self):
        source = fixture()
        source["events"][-1]["payload"][1] += 100
        result = analyze(source)
        self.assertFalse(result["passed"])
        self.assertTrue(any("raw timestamp" in error for error in result["errors"]))

    def test_wrong_extent_or_sample_budget_fails(self):
        result = analyze(fixture(), 2, (640, 480), 8)
        self.assertFalse(result["passed"])
        self.assertEqual(len(result["errors"]), 3)

    def test_mixed_population_and_loss_are_qualified(self):
        source = fixture()
        other = copy.deepcopy(source["frames"][0])
        other.update(id=101, scene_image_id=101, renderer_id=12, sequence=2)
        source["frames"].append(other)
        source["statistics_end"]["frame_queue_overflows"] = 1
        result = analyze(source, require_static=True)
        self.assertFalse(result["passed"])
        self.assertEqual(result["scene_populations"], 2)
        self.assertTrue(any("lost records" in error for error in result["errors"]))

    def test_render_content_identity_and_legacy_coverage_are_distinct(self):
        source = fixture()
        first = source["frames"][0]
        second = {**first, "id": 101, "scene_image_id": 101, "sequence": 2, "sample_begin": 1, "sample_end": 2}
        source["frames"].append(second)
        self.assertEqual(analyze(source, require_static=True)["render_settings_identity_mode"], "legacy")
        first["render_settings_identity"] = 50
        mixed = analyze(source, require_static=True)
        self.assertFalse(mixed["passed"])
        self.assertTrue(any("legacy and explicit" in error for error in mixed["errors"]))
        second["render_settings_identity"] = 50
        current = analyze(source, require_static=True)
        self.assertTrue(current["passed"], current["errors"])
        self.assertEqual(current["render_settings_identity_mode"], "explicit")
        second["render_settings_identity"] = 51
        changed = analyze(source, require_static=True)
        self.assertFalse(changed["passed"])
        self.assertIn("render_settings_identity", changed["workload_variations"][0]["changed_fields"])

    def test_invalid_explicit_render_identity_is_not_legacy(self):
        for value in (0, True, None, -1, 1 << 64, {}, []):
            with self.subTest(value=value):
                source = fixture()
                source["frames"][0]["render_settings_identity"] = value
                result = analyze(source, require_static=True)
                self.assertFalse(result["passed"])
                self.assertTrue(any("Invalid explicit" in error for error in result["errors"]))

    def test_interval_union_handles_overlap_and_adjacency(self):
        self.assertEqual(interval_union([(0, 10), (5, 12), (12, 14), (20, 25)]), 19)
        with self.assertRaises(ValueError):
            interval_union([(10, 5)])


if __name__ == "__main__":
    unittest.main()
