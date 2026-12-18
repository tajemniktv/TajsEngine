"""Verify moving-camera timing selection without requiring a graphics device."""

from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "benchmarks"))
from lab_direct import check_device_failure, survey_settings
from motion import page_quality_metrics, transport_rates, linear_grid, verify_extent, atlas_metrics, check_limits, configuration_trace, cooking_metrics, distribution, endpoint_error, geometry_pose, geometry_settings, pair_statistics, pose, spikes, summarize


class QualificationTests(unittest.TestCase):
    def test_partial_detail_is_subset_of_degraded_without_stale_counts(self):
        def sample(partial, degraded, unfunded, full=False):
            pages = dict(partial_pages=partial, degraded=degraded, over_budget=unfunded,
                         fully_resident=full, requested=8, resident=8-unfunded)
            return {"route_sample": {"detail_pages": pages}}
        route = [sample(5, 6, 2), sample(1, 2, 1), sample(0, 0, 8), sample(0, 0, 0, True)]
        result = page_quality_metrics(route, 1)
        self.assertEqual((result["partial_frames"], result["degraded_frames"], result["unfunded_frames"]), (1, 1, 2))
        self.assertEqual((result["peak_partial_pages"], result["peak_degraded_pages"]), (1, 2))
        self.assertEqual(result["endpoint"]["partial_pages"], 0)
        for invalid in [sample(2, 1, 0), sample(1, 1, 0, True)]:
            with self.assertRaises(ValueError):
                page_quality_metrics([invalid], 0)

    def test_counts_multiple_updates_without_replaying_previous_stats(self):
        def sample(count, repacks):
            return {"route_sample": {"geometry_updates": {"publications": count, "repacks": repacks,
                    "upload_bytes": count * 10, "gpu_copy_bytes": count * 3, "peak_overlap_bytes": count * 15}},
                    "ray_atlas_update": {"action": "repack"}, "ray_pose_atlas_update": {"action": "range"}}
        result = atlas_metrics([sample(4, 4), sample(0, 0), sample(2, 1), sample(0, 0)], 1)
        self.assertEqual((result["publications"], result["repacks"], result["upload_bytes"],
                          result["peak_replacement_bytes"]), (2, 1, 20, 30))
        self.assertEqual(result["gpu_copy_bytes"], 6)
        self.assertEqual(result["events"][-1]["last_pose_action"], "range")
        self.assertEqual([row["pose"] for row in result["events"]], [0, 2])

    def test_configuration_trace_retains_fallback_and_recovery(self):
        frame = dict.fromkeys(("authored_settings", "view_overrides", "requested_settings",
                               "inactive_settings", "capabilities", "denied_resources", "providers", "fallback_reasons"))
        frame["upscaling"] = {"render_size": [640, 360]}
        frame["effective_settings"] = {"gpu_geometry": True}
        fallback = dict(frame, effective_settings={"gpu_geometry": False}, fallback_reasons=["budget"])
        trace = configuration_trace([frame, frame, fallback, frame])
        self.assertEqual([s["pose"] for s in trace], [0, 2, 3])
        with self.assertRaises(ValueError):
            configuration_trace([dict(frame, effective_settings={})])

    def test_throughput_uses_actual_phase_work_and_valid_queries(self):
        def draw(ms, count, queries):
            return {"transport": {"effective": "path"}, "route_sample": {
                "pixel_samples": count, "gpu_ms": ms, "ray_instrumented": queries is not None, "ray_queries": queries}}
        frames = [draw(1, 1500, 1000), draw(3, 500, 3000)]
        result = transport_rates(frames, "rays")
        self.assertEqual(result["msamples_per_second"], .5)
        self.assertEqual(result["rays_per_second"], 1000000)
        with self.assertRaises(ValueError):
            transport_rates(frames, "timing")
        frames[1]["route_sample"]["ray_queries"] = None
        with self.assertRaises(ValueError):
            transport_rates(frames, "rays")
        self.assertIsNone(transport_rates([draw(1, 123, None)], "timing")["rays_per_second"])

    def test_comparison_resamples_linear_rgb_at_pixel_centers(self):
        image = [0, 1, 4, 4, 2, 0]
        self.assertIs(linear_grid(image, "2x1", "2x1"), image)
        self.assertEqual(list(linear_grid(image, "2x1", "3x2")), [0, 1, 4, 2, 1.5, 2, 4, 2, 0] * 2)

    def test_interactive_extent_must_match_dispatch(self):
        frame = {"transport": {"effective": "path"},
                 "effective_settings": {"path_width": 321, "path_height": 0, "path_scale": .5},
                 "upscaling": {"display_size": [640, 360], "render_size": [161, 180], "provider": ""}}
        verify_extent(frame, [640, 360])
        frame["upscaling"]["render_size"] = [640, 360]
        with self.assertRaises(ValueError):
            verify_extent(frame, [640, 360])

    def test_limits_fail_on_tails_memory_and_repacks(self):
        result = {"atlas": {"repacks": 1, "publications": 2}, "draw_wait_ms": {"p95": 7, "max": 80},
                  "local_memory": {"sampled_peak_usage_bytes": 100},
                  "committed_resources": {"peak_allocated_bytes": 70}}
        limits = dict(publications=2, repacks=1, p95_ms=7, worst_ms=80, peak_bytes=100, peak_committed_bytes=70)
        check_limits(result, limits)
        for key in limits:
            with self.subTest(key=key), self.assertRaises(ValueError):
                check_limits(result, {key: limits[key] - 1})
        for invalid in ({}, {"peak": 50}, {"p95_ms": float("nan")}, {"repacks": False}):
            with self.assertRaises(ValueError):
                check_limits(result, invalid)


class MotionBenchmarkTests(unittest.TestCase):
    def setUp(self):
        self.poses = [pose("hillside", t) for t in (0, 0.5, 1)]
        self.captures = []
        for i, (camera, ms) in enumerate(zip(self.poses, (80, 2, 4), strict=True)):
            self.captures.append({
                "camera": {"position_m": camera[:3], "yaw_rad": camera[3], "pitch_rad": camera[4]},
                "output": "lighting", "technique": "hard",
                "route_sample": {"submission_id": i + 1, "gpu_ms": ms, "cpu_record_ms": 1, "draw_wait_ms": ms + 1,
                                 "geometry_sections": {"paged": i, "small": 2}, "page_patch": i == 2,
                                 "geometry_cpu_ms": {"select": 0.1, "assemble": 0, "publish": 0},
                                 "visibility_upload": {"meshes": 0, "header_bytes": 0, "payload_bytes": 0, "patched": False, "resident_views": 0},
                                 "adapter_luid": [0, 1], "terrain_chunks": 4, "terrain_triangles": 100},
                "stages": {"lighting": {"executed": True, "milliseconds": 1},
                           "shadow": {"executed": i != 1, "milliseconds": 0.5 if i != 1 else None}},
                "providers": {"visibility": {"effective": "hard_shadows"}},
            })

    def test_source_control_restores_all_geometry_switches_in_both_orders(self):
        for role in (False, True, True, False):
            self.assertEqual(geometry_settings("paged", role), {"gpu_geometry": role})
            self.assertEqual(geometry_settings("source", role), {
                "gpu_geometry": role, "mesh_paging_enabled": role,
                "mesh_cluster_culling": role, "static_mesh_lod_enabled": role,
            })

    def test_lab_device_loss_stops_individual_retries(self):
        with tempfile.TemporaryDirectory() as root:
            log = Path(root) / "capture.log"
            log.write_bytes(b"Invalid project")
            check_device_failure(log)
            for message in (b"Create GPU buffer failed (HRESULT 0x887A0005).", b"Graphics device removed."):
                log.write_bytes(message)
                with self.assertRaises(RuntimeError):
                    check_device_failure(log)

    def test_lab_survey_only_changes_detail_policy(self):
        gpu = survey_settings("hard", "gpu")
        source = survey_settings("hard", "source")
        self.assertEqual({key for key in gpu if gpu[key] != source.get(key)}, {
            "gpu_geometry", "mesh_paging_enabled", "mesh_page_budget_kib",
            "static_mesh_lod_enabled", "static_mesh_lod_error_pixels",
        })
        for key in ("mesh_cluster_culling", "gpu_frustum_culling"):
            self.assertTrue(source[key])
        for key in ("gpu_geometry", "static_mesh_lod_enabled", "mesh_paging_enabled"):
            self.assertFalse(source[key])
            self.assertTrue(gpu[key])
        self.assertEqual(gpu["mesh_page_budget_kib"], 32768)
        self.assertEqual(gpu["static_mesh_lod_error_pixels"], 0.5)

    def test_pairs_keep_signed_deltas_and_run_variance(self):
        def run(value):
            return {key: distribution([value]) for key in ("gpu_ms", "draw_wait_ms", "cpu_record_ms")}
        pairs = [{"control": run(a), "candidate": run(b)} for a, b in [(8, 6), (9, 10), (40, 4)]]
        for metric in pair_statistics(pairs).values():
            self.assertEqual(metric["paired_delta"], [-2, 1, -36])
            self.assertEqual(metric["median_delta"], -2)
            self.assertEqual(metric["improved_pairs"], 2)
            self.assertGreater(metric["control_stddev"], metric["candidate_stddev"])

    def test_cook_progress_reports_transition_draw_including_warmup(self):
        for frame, count in zip(self.captures, (5, 1, 0), strict=True):
            frame["route_sample"]["detail_pages"] = {"pending_sources": count}
        summary = cooking_metrics(self.captures, 2, 6)
        self.assertEqual(summary["measured_pending_frames"], 0)
        self.assertEqual(summary["pending_at_endpoint"], 0)
        self.assertEqual(summary["progress"], [
            dict(draw_index=0, pending=5, warmup=True, draw_wait_ms=81),
            dict(draw_index=1, pending=1, warmup=True, draw_wait_ms=3),
            dict(draw_index=2, pending=0, warmup=False, draw_wait_ms=5),
        ])

    def test_sparse_hdr_error_uses_viewport_coordinates_and_pixel_sums(self):
        source = [0.] * (51 * 2 * 3)
        candidate = [1., 0., 0.] * 102
        candidate[3:6] = [3., 4., 0.]
        candidate[-3:] = [0., 0., 4.5]
        result = endpoint_error(source, candidate, "51x2")
        self.assertEqual(result["changed_pixels"], 102)
        self.assertEqual(result["worst_pixel"], dict(x=1, y=1, reference=[0., 0., 0.], candidate=[3., 4., 0.]))
        self.assertAlmostEqual(result["top_100_squared_error_fraction"], 143.25 / 145.25)
        exact = endpoint_error(source, source, "51x2")
        self.assertIsNone(exact["worst_pixel"])
        self.assertIsNone(exact["top_100_squared_error_fraction"])
        self.assertEqual(exact["changed_pixels"], 0)

    def test_excludes_warmup_and_cached_passes(self):
        summary = summarize(self.captures, self.poses, 1, "hard")
        self.assertEqual(summary["worst_draw"]["step"], 2)
        self.assertEqual(summary["spikes_ms"]["gpu_ms"]["50"]["frames"], 0)
        self.assertEqual(summary["gpu_ms"]["p50"], 3)
        self.assertEqual(summary["gpu_ms"]["p95"], 4)
        self.assertEqual(summary["draw_wait_ms"]["p50"], 4)
        self.assertEqual(summary["gpu_stage_ms"]["shadow"]["count"], 1)
        self.assertEqual(distribution(range(1, 101))["p95"], 95)

    def test_projection_statistics_exclude_warmup_and_cached_frames(self):
        for i in (0, 2):
            self.captures[i]["route_sample"]["geometry_intervals"] = [
                {"stage": "shadow", "label": "Cascade 1", "primitives": 100 + i,
                 "vertex_invocations": 50, "clip_input": 100, "clip_output": 0, "pixel_invocations": 36 + i, "passing_samples": 24 + i}]
        interval, = summarize(self.captures, self.poses, 1, "hard")["geometry_intervals"]
        self.assertEqual(interval["primitives"]["count"], 1)
        self.assertEqual(interval["primitives"]["p50"], 102)
        self.assertEqual(interval["clip_output"]["p50"], 0)
        self.assertEqual(interval["passing_samples"]["p50"], 26)
        self.assertEqual(interval["pixel_invocations"]["p50"], 38)

    def test_visibility_traffic_separates_patches_and_reuse(self):
        self.captures[0]["route_sample"]["visibility_upload"].update(meshes=8, header_bytes=192, payload_bytes=4096)
        self.captures[2]["route_sample"]["visibility_upload"].update(meshes=1, header_bytes=192, payload_bytes=512, patched=True)
        summary = summarize(self.captures, self.poses, 1, "hard")
        self.assertEqual(summary["geometry_sections"]["paged"], distribution([1, 2]))
        self.assertEqual(summary["page_patch_frames"], 1)
        self.assertEqual(summary["geometry_cpu_ms"], {"select": distribution([.1] * (len(self.captures) - 1))})
        measured = summary["visibility_uploads"]
        self.assertNotIn("build", measured)
        self.assertEqual(measured["patch"]["payload_bytes"], 512)
        self.assertEqual(measured["patch"]["draw_wait_ms"]["p50"], 5)
        self.assertEqual(measured["reuse"]["frames"], 1)
        self.assertEqual(measured["reuse"]["payload_bytes"], 0)

    def test_stress_routes_move_turn_and_return(self):
        for name in ("chess-dolly", "rock-ring", "box-close"):
            with self.subTest(name=name):
                self.assertEqual(geometry_pose(name, 0), geometry_pose(name, 240))
                self.assertNotEqual(geometry_pose(name, 0)[:3], geometry_pose(name, 120)[:3])
                self.assertNotEqual(geometry_pose(name, 60)[3:], geometry_pose(name, 180)[3:])

    def test_chess_path_route(self):
        self.assertEqual(geometry_pose("lab-chess", 0), geometry_pose("lab-chess", 60))
        self.assertAlmostEqual(geometry_pose("lab-chess", 15)[3], .56)
        for frame in self.captures:
            frame["transport"] = {"effective": "path"}
            frame["stages"]["reference"] = frame["stages"].pop("lighting")
            frame["route_sample"].update(path_phase=1, path_phase_count=4)
        self.captures[0]["stages"]["reference"].update(executed=False, cached=True)
        self.assertEqual(summarize(self.captures, self.poses, 1, "hard")["path_phase_counts"], [4])
        self.captures[-1]["route_sample"]["path_phase"] = 4
        with self.assertRaises(ValueError):
            summarize(self.captures, self.poses, 1, "hard")

    def test_verdant_streaming_loop(self):
        origin = geometry_pose("verdant-trail", 0)
        self.assertEqual(origin, geometry_pose("verdant-trail", 120))
        self.assertAlmostEqual(geometry_pose("verdant-trail", 60)[2] - origin[2], 1.1)
        self.assertAlmostEqual(geometry_pose("verdant-trail", 30)[3] - origin[3], .61)

    def test_geometry_route_turns_translate_and_cut(self):
        self.assertAlmostEqual(geometry_pose("hidden-alley", 30)[3], .12)
        self.assertAlmostEqual(geometry_pose("hidden-alley", 65)[3], .02)
        self.assertAlmostEqual(geometry_pose("hidden-alley", 115)[3], .57)
        self.assertAlmostEqual(geometry_pose("moon", 24)[3], -1.0786 + .096)
        for name in ("moon", "hidden-alley"):
            self.assertNotEqual(geometry_pose(name, 115)[0], geometry_pose(name, 185)[0])
            self.assertEqual(geometry_pose(name, 115), geometry_pose(name, 255))
            self.assertEqual(geometry_pose(name, 0), geometry_pose(name, 256))

    def test_spike_streaks_exclude_equal_threshold(self):
        self.assertEqual(spikes([51, 52, 50, 60])["50"], {"frames": 3, "longest_run": 2})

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
