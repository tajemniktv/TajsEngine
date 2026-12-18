"""Verify moving-camera timing selection without requiring a graphics device."""

import copy
import hashlib
import sqlite3
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "benchmarks"))
from lab import capture, scale_benchmark, validate_product, validate_stage_timings
from lab_direct import check_device_failure, measure, survey_settings, validate_stationary_route
from motion import asset_digest, measure_route, verify_route_products
from lab import snapshot
from motion import page_quality_metrics, transport_rates, linear_grid, verify_extent, atlas_metrics, check_limits, configuration_trace, cooking_metrics, distribution, endpoint_error, geometry_pose, geometry_settings, pair_statistics, pose, spikes, summarize


class QualificationTests(unittest.TestCase):
    def test_paired_snapshot_links_only_verified_private_packs(self):
        with tempfile.TemporaryDirectory() as root:
            base = Path(root)
            project = base / "test.tproject"
            db = sqlite3.connect(project)
            try:
                db.execute("CREATE TABLE assets(path, manifest)")
                db.execute("INSERT INTO assets VALUES ('a.tscene', 'fixture')")
                db.commit()
            finally:
                db.close()
            name = hashlib.sha256(b"example").hexdigest() + ".pack"
            source, cache = base / "Packs", base / "cache"
            for folder in (source, cache):
                folder.mkdir()
                (folder / name).write_bytes(b"example")
            with self.assertRaisesRegex(ValueError, "private pack"):
                snapshot(project, base / "bad", include_sources=False, pack_cache=source)
            private, _ = snapshot(project, base / "copy", include_sources=False, pack_cache=cache)
            self.assertFalse(private.samefile(project))
            self.assertTrue((private.parent / "Packs" / name).samefile(cache / name))
            hashes = {}
            self.assertEqual(asset_digest(private.parent, hashes), asset_digest(base))
            (cache / name).write_bytes(b"changed payload")
            with self.assertRaisesRegex(ValueError, "Pack content"):
                asset_digest(private.parent, hashes)
            self.assertEqual((source / name).read_bytes(), b"example")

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
        self.assertEqual(atlas_metrics([sample(1, 2)], 0)["repacks"], 2)
        for invalid in [sample(0, 1), sample(1, 3), sample(2, -1)]:
            with self.assertRaises(ValueError):
                atlas_metrics([invalid], 0)

    def test_rejects_unaccounted_page_requests(self):
        pages = dict(partial_pages=1, degraded=2, over_budget=0, fully_resident=False, requested=8, resident=5)
        with self.assertRaises(ValueError):
            page_quality_metrics([{"route_sample": {"detail_pages": pages}}], 0)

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
        for invalid in [draw(1, 0, 10), draw(1, -1, 10), draw(1, 5, -1), draw(1, 5, True)]:
            with self.assertRaises(ValueError):
                transport_rates([invalid], "rays")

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


class LabAdmissionTests(unittest.TestCase):
    def setUp(self):
        self.target = [2, 1]
        self.stage = dict(required=True, executed=True, cached=False, milliseconds=.1)
        self.frame = dict(camera={"position_m": [0, 0, -2], "yaw_rad": 0, "pitch_rad": 0, "near_m": .01},
                          route_sample=dict(adapter_luid=[0, 1], frame_id=1, gpu_ms=1, detailed_gpu=False,
                                            geometry_intervals=[], geometry_submissions={}, ray_instrumented=False),
                          stages={"lighting": self.stage}, upscaling=dict(render_size=self.target, display_size=self.target,
                                                                         provider=""),
                          frame_generation_inputs={"effective": False}, capabilities={"ray_counters": False},
                          transport=dict(effective="composable", reference_override=False),
                          effective_settings=dict(primary_visibility="raster", gpu_geometry=False),
                          artifacts={"linear": "endpoint.pfm", "display": "display.png"}, linear_product="composited_scene_radiance",
                          fallback_reasons=[], denied_resources=[], shadow_work={})

    def test_benchmark_sun_must_match_native_route(self):
        with tempfile.TemporaryDirectory() as directory, patch("lab.subprocess.run") as run:
            root = Path(directory)
            run.return_value = SimpleNamespace(returncode=0, stdout=b"")
            with patch("lab.Path.read_text", return_value='{"status":"success","schema_version":1,"benchmark_sun":false}'):
                with self.assertRaisesRegex(RuntimeError, "sun override"):
                    capture(root / "test.exe", root / "level.tscene", root / "capture", "2x1", [],
                            ["--benchmark-sun"], 1, route=root / "route.json")

    def test_linear_product_is_not_inferred_from_the_output_label(self):
        validate_product(self.frame, self.target)
        for key, value in (("linear_product", "raw_path_radiance"), ("upscaling", dict(render_size=[1, 1])),
                           ("frame_generation_inputs", {"effective": True})):
            with self.subTest(field=key), self.assertRaises(ValueError):
                validate_product(dict(self.frame, **{key: value}), self.target)
        reference = dict(self.frame, transport=dict(effective="path", reference_override=True),
                         effective_settings=dict(reconstruction_enabled=False, primary_visibility="software_ray"),
                         linear_product="raw_path_radiance", path_sequence="pixel_sample_hash_v1", path_denoising=False,
                         stages={"reference": self.stage}, fallback_reasons=["reference_sampling"])
        validate_product(reference, self.target, reference=True)
        for key, value in (("path_denoising", True), ("path_sequence", None), ("fallback_reasons", ["unavailable"])):
            with self.subTest(field=key), self.assertRaises(ValueError):
                validate_product(dict(reference, **{key: value}), self.target, reference=True)

    def test_matched_lighting_is_insufficient_for_culling_qualification(self):
        args = SimpleNamespace(scale_size="2x1", warmups=0, trials=1, timeout=1, validate=False)
        with tempfile.TemporaryDirectory() as directory, patch("lab.raster_capture") as capture_pair, patch("builtins.print"):
            root = Path(directory)
            image = root / "pixels.pfm"
            image.write_bytes(b"PF\n2 1\n-1.0\n" + struct.pack("<6f", 1, 0, 0, 0, 0, 0))
            def record(enabled):
                return dict(camera={"position_m": [0, 0, 0]}, fallback_reasons=[], denied_resources=[],
                            stages={"culling": {"executed": enabled}}, gpu_stage_total_ms=1, gpu_stage_ms={"lighting": 1},
                            effective_settings=dict(gpu_frustum_culling=enabled, primary_visibility="raster"),
                            process_seconds=1, pfm=str(image), pfm_sha256="same")
            def qualified(off):
                capture_pair.side_effect = [record(True), off]
                return scale_benchmark(args, None, image, root, [])["qualified"]
            self.assertTrue(qualified(record(False)))
            self.assertFalse(qualified(dict(record(False), denied_resources=["shadow"])))
            drift = record(False)
            drift["effective_settings"]["primary_visibility"] = "software_ray"
            self.assertFalse(qualified(drift))
            args.validate = True
            self.assertFalse(qualified(record(False)))

    def test_stage_requirements_account_for_cached_work(self):
        cached = dict(self.stage, executed=False, cached=True, milliseconds=None)
        validate_stage_timings({"cached": cached, "lighting": self.stage})
        for invalid in (dict(self.stage, milliseconds=None), dict(self.stage, milliseconds=float("inf")),
                        dict(self.stage, required=False), dict(cached, executed=True), dict(cached, milliseconds=.2)):
            with self.assertRaises(ValueError):
                validate_stage_timings({"invalid": invalid})

    def test_stationary_checks_include_warmup_and_projection(self):
        first = copy.deepcopy(self.frame)
        first["artifacts"] = {"linear": None, "display": None}
        first["linear_product"] = None
        self.frame["route_sample"]["frame_id"] = 2
        validate_stationary_route([first, self.frame], 2)
        with self.assertRaises(ValueError):
            validate_stationary_route([], 2)
        for group, key, bad in (("route_sample", "gpu_ms", 0), ("camera", "near_m", .2),
                                ("artifacts", "linear", "unexpected.pfm")):
            altered = copy.deepcopy(first)
            altered[group][key] = bad
            with self.subTest(field=key), self.assertRaises(ValueError):
                validate_stationary_route([altered, self.frame], 2)

    def test_direct_inventory_rejects_malformed_pixels_and_flags_diagnostics(self):
        args = SimpleNamespace(warmup=0, frames=1, technique="hard")
        report = dict(captures=[self.frame], local_memory=dict(budget_bytes=20, sampled_peak_usage_bytes=8),
                      gpu_committed_resources=dict(total=dict(peak_allocated_bytes=5),
                                                   optional_growth=dict(reductions=0, denials=0)), resident_meshes=1)
        with tempfile.TemporaryDirectory() as directory, patch("lab_direct.SIZE", self.target), patch(
                "lab_direct.summarize", side_effect=lambda *args: {}):
            image = Path(directory) / "endpoint.pfm"
            self.frame["artifacts"]["linear"] = str(image)
            def write(red, shape="2 1"):
                image.write_bytes(f"PF\n{shape}\n-1.0\n".encode() + struct.pack("<6f", red, 0, 0, 0, 0, 0))
            for red, shape in ((1, "1 2"), (float("nan"), "2 1"), (-1, "2 1")):
                write(red, shape)
                with self.assertRaises(RuntimeError):
                    measure(report, args, {})
            write(-0.)
            self.assertEqual(measure(report, args, {})["quality_issues"], ["black direct-only image"])
            write(1)
            self.frame["route_sample"]["detailed_gpu"] = True
            self.frame["denied_resources"] = ["texture"]
            self.assertEqual(measure(report, args, {})["quality_issues"], ["denied resources", "instrumented"])


class MotionBenchmarkTests(unittest.TestCase):
    def setUp(self):
        self.poses = [pose("hillside", t) for t in (0, 0.5, 1)]
        self.captures = []
        for i, (camera, ms) in enumerate(zip(self.poses, (80, 2, 4), strict=True)):
            self.captures.append({
                "camera": {"position_m": camera[:3], "yaw_rad": camera[3], "pitch_rad": camera[4]},
                "output": "lighting", "technique": "hard",
                "route_sample": {"frame_id": 11 + i, "submission_id": i + 1, "gpu_ms": ms, "cpu_record_ms": 1, "draw_wait_ms": ms + 1,
                                 "geometry_sections": {"paged": i, "small": 2}, "page_patch": i == 2,
                                 "geometry_cpu_ms": {"select": 0.1, "assemble": 0, "publish": 0},
                                 "visibility_upload": {"meshes": 0, "header_bytes": 0, "payload_bytes": 0, "patched": False, "resident_views": 0},
                                 "adapter_luid": [0, 1], "terrain_chunks": 4, "terrain_triangles": 100},
                "stages": {"lighting": {"required": True, "cached": False, "executed": True, "milliseconds": 1},
                           "shadow": {"required": True, "cached": i == 1, "executed": i != 1, "milliseconds": 0.5 if i != 1 else None}},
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
        for technique in ("hard", "filtered"):
            settings = survey_settings(technique, "gpu")
            self.assertEqual(settings["shadow_method"], "shadow_maps")
            self.assertEqual(settings["shadow_filter"], technique)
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
        for name in ("chess-dolly", "rock-ring", "box-close", "intel-sponza"):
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
        self.captures[0]["stages"]["reference"].update(executed=False, cached=True, milliseconds=None)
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
        self.assertEqual(spikes([51, 52, 50, 60])["50"], {"frames": 3, "longest_run": 2, "recovery_indices": [2], "unrecovered_tail": 1})

    def test_rejects_missing_timing_and_reused_submission(self):
        for key, invalid in (("gpu_ms", None), ("gpu_ms", float("nan")), ("gpu_ms", 0), ("gpu_ms", True),
                             ("draw_wait_ms", 0), ("submission_id", 2), ("frame_id", 12), ("adapter_luid", [1, 0])):
            with self.subTest(key=key, invalid=invalid):
                last = self.captures[-1]["route_sample"]
                old, last[key] = last[key], invalid
                with self.assertRaises(ValueError):
                    summarize(self.captures, self.poses, 1, "hard")
                last[key] = old

    def test_rejects_missing_stages_and_cached_timings(self):
        shadow = self.captures[1]["stages"].pop("shadow")
        with self.assertRaises(ValueError):
            summarize(self.captures, self.poses, 1, "hard")
        self.captures[1]["stages"]["shadow"] = dict(shadow, milliseconds=0)
        with self.assertRaises(ValueError):
            summarize(self.captures, self.poses, 1, "hard")

    def test_only_final_pose_reads_back_the_selected_radiance(self):
        for frame in self.captures:
            frame.update(artifacts={"linear": None, "display": None}, linear_product=None,
                         frame_generation_inputs={"effective": False},
                         transport={"reference_override": False, "effective": "composable"})
            frame["camera"]["vertical_fov_degrees"] = 50
        last = self.captures[-1]
        last.update(artifacts={"linear": "frame.pfm", "display": "display.png"}, linear_product="composited_scene_radiance")
        verify_route_products(self.captures)
        last["transport"]["effective"] = "path"
        with self.assertRaises(ValueError):
            verify_route_products(self.captures)
        last["linear_product"] = "raw_path_radiance"
        verify_route_products(self.captures)
        for group, key, value in (("frame_generation_inputs", "effective", True), ("transport", "reference_override", True),
                                  ("camera", "vertical_fov_degrees", 30), ("artifacts", "linear", "warmup.pfm")):
            source = self.captures[0][group]
            old, source[key] = source[key], value
            with self.assertRaises(ValueError):
                verify_route_products(self.captures)
            source[key] = old

    def test_rejects_wrong_or_incomplete_route(self):
        for poses in (self.poses[:-1], list(reversed(self.poses))):
            with self.assertRaises(ValueError):
                summarize(self.captures, poses, 1, "hard")
        for warmups in (-1, 3):
            with self.assertRaises(ValueError):
                summarize(self.captures, self.poses, warmups, "hard")
        with self.assertRaises(ValueError):
            pose("missing-fixture", 0)

    def test_rejects_scene_or_route_changes_during_capture(self):
        args = SimpleNamespace(warmups=1, frames=2, technique="hard", interactive_publication=False,
                               benchmark_sun=False, exe="unused", size="128x72", timeout=1)
        for filename in ("route.json", "scene.tscene"):
            with self.subTest(filename=filename), tempfile.TemporaryDirectory() as root:
                directory = Path(root)
                project = directory / "test.tproject"
                project.write_bytes(b"test")
                (directory / "scene.tscene").write_bytes(b"scene")

                def mutate(*args, **kwargs):
                    (directory / filename).write_bytes(b"changed")
                    return {}, {}, {}

                with patch("motion.capture", side_effect=mutate), self.assertRaisesRegex(ValueError, "inputs changed"):
                    measure_route(args, directory, "cornell", project, "scene.tscene")


if __name__ == "__main__":
    unittest.main()
