"""Verify moving-camera timing selection without requiring a graphics device."""

import copy
import hashlib
import json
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
from motion import asset_digest, chart_metrics, geometry_exposure, geometry_observations, main, measure_route, mip_gaps, paired_geometry, verify_route_products
from lab import snapshot
from motion import page_quality_metrics, transport_rates, linear_grid, verify_extent, atlas_metrics, check_limits, configuration_trace, cooking_metrics, distribution, endpoint_error, geometry_pose, geometry_settings, pair_statistics, pose, spikes, summarize


class QualificationTests(unittest.TestCase):
    def test_snapshot_links_only_verified_private_packs(self):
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
            (cache / name).write_bytes(b"changed")
            for prior in (None, {}):
                with self.assertRaisesRegex(ValueError, "Pack content"):
                    asset_digest(private.parent, prior)
            (cache / name).write_bytes(b"changed payload")
            with self.assertRaisesRegex(ValueError, "Pack content"):
                asset_digest(private.parent, hashes)
            self.assertEqual((source / name).read_bytes(), b"example")

    def test_single_imported_route_can_replay_private_packs_without_geometry_pair_overrides(self):
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root)
            exe = folder / "test.exe"
            exe.touch()
            (folder / "assets").mkdir()
            cache = folder / "cache"
            command = ["motion", "--route", "moon", "--exe", str(exe), "--out", root, "--pack-cache", str(cache),
                       "--instrumentation", "timing", "--setting", "gpu_frustum_culling", "false"]
            result = dict(gpu_ms=dict(p50=1, p95=1, p99=1), provider_changes=[])
            with (patch.object(sys, "argv", command), patch("motion.LAB", exe),
                  patch("motion.build_fingerprint", return_value={}), patch("motion.run_route", return_value=result) as run,
                  patch("builtins.print")):
                self.assertEqual(main(), 0)
                options = run.call_args.args[0]
                self.assertEqual(options.pack_cache, cache)
                self.assertFalse(options.geometry_pairs)
                self.assertEqual(dict(options.setting)["gpu_frustum_culling"], "false")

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
            return {"transport": {"effective": "path"}, "stages": {"reference": {"executed": True}}, "route_sample": {
                "pixel_samples": count, "gpu_ms": ms, "ray_instrumented": queries is not None, "ray_queries": queries,
                "ray_counter_stage": "reference" if queries is not None else None,
                "ray_any_hit_queries": queries, "ray_blockers": 0 if queries is not None else None}}
        frames = [draw(1, 1500, 1000), draw(3, 500, 3000)]
        result = transport_rates(frames, "rays")
        self.assertEqual(result["msamples_per_second"], .5)
        self.assertEqual(result["rays_per_second"], 1000000)
        self.assertEqual(result["ray_counter_stage"], "reference")
        self.assertEqual(result["ray_any_hit_queries"], 4000)
        with self.assertRaises(ValueError):
            transport_rates(frames, "timing")
        frames[1]["route_sample"]["ray_queries"] = None
        with self.assertRaises(ValueError):
            transport_rates(frames, "rays")
        self.assertIsNone(transport_rates([draw(1, 123, None)], "timing")["rays_per_second"])
        for invalid in [draw(1, 0, 10), draw(1, -1, 10), draw(1, 5, -1), draw(1, 5, True)]:
            with self.assertRaises(ValueError):
                transport_rates([invalid], "rays")

    def test_ray_counts_require_one_executed_owner_and_consistent_any_hits(self):
        def draw(stage, queries=4, any_hit=3, blockers=2):
            return dict(transport=dict(effective="composable"),
                        stages={"visibility": dict(executed=True), "ao": dict(executed=True), "reflections": dict(executed=False)},
                        route_sample=dict(pixel_samples=0, gpu_ms=1, ray_instrumented=True, ray_counter_stage=stage,
                                          ray_queries=queries, ray_any_hit_queries=any_hit, ray_blockers=blockers))
        for invalid in [draw(None), draw("unknown"), draw("reflections"), draw("visibility", None, None, None),
                        draw("visibility", 2), draw("visibility", blockers=4), draw("visibility", any_hit=True)]:
            with self.assertRaises(ValueError):
                transport_rates([invalid], "rays")
        mixed = [draw("visibility"), draw("ao")]
        with self.assertRaisesRegex(ValueError, "mixed-stage"):
            transport_rates(mixed, "rays")
        self.assertIsNone(transport_rates(mixed, "project")["ray_queries"])
        zero = transport_rates([draw("visibility", 0, 0, 0)], "rays")
        self.assertEqual(zero["ray_any_hit_queries"], 0)
        self.assertEqual(zero["ray_blockers"], 0)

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

    def test_page_exposure_distinguishes_dense_recovery_and_missing_observations(self):
        for frame in self.captures:
            frame.update(material_mips=dict(effective_kib=0, pinned=2, streamed=0, requested_mip=0, resident_mip=0, pending=0,
                                            gpu_budget_blocked=0, gpu_admission_blocked=0, resident_bytes=100, pending_bytes=0),
                         effective_settings=dict(primary_material_sampling="raster_gradients"), fallback_reasons=[], denied_resources=[])
            frame["route_sample"]["geometry_sections"].update(paged=0, dense=2, recovered=0)
            frame["route_sample"]["detail_pages"] = dict(pending_sources=0)
        self.captures[0]["route_sample"]["geometry_sections"]["paged"] = 99

        def exposure():
            return geometry_exposure(list(geometry_observations(self.captures, 1)), cooking_metrics(self.captures, 1, 0))

        dense = exposure()
        self.assertEqual(dense["page_routing"], "none")
        self.assertEqual((dense["dense_frames"], dense["pinned_frames"], dense["streamed_frames"]), (2, 2, 0))
        self.assertIsNone(dense["finest_resident_mip_range"])
        self.assertIsNone(dense["finest_admitted_mip_range"])
        self.assertIsNone(dense["coarser_mip_frames"])
        self.captures[1]["material_mips"]["coarser_than_requested"] = 1
        with self.assertRaisesRegex(ValueError, "Too many coarse products at pose 1"):
            exposure()
        del self.captures[1]["material_mips"]["coarser_than_requested"]
        self.assertEqual(dense["missing"]["geometry_provider"], 1)
        self.assertEqual(dense["missing"]["page_levels"], 1)
        self.assertEqual(dense["missing"]["mip_policy"], 1)
        self.assertEqual(dense["missing"]["material_mips.pin_counts"], 1)
        for invalid in ([], {"coverage": 1}, {"coverage": 3, "view_policy": -1}, {"coverage": True, "base_sampler": 1}):
            self.captures[1]["material_mips"]["pin_counts"] = invalid
            with self.assertRaisesRegex(ValueError, "pin counts at pose 1"):
                exposure()
        del self.captures[1]["material_mips"]["pin_counts"]
        sample = self.captures[2]["route_sample"]["geometry_sections"]
        sample["recovered"] = 3
        self.assertEqual(exposure()["page_routing"], "recovery_only")
        sample["paged"] = 1
        mixed = exposure()
        self.assertEqual((mixed["page_routing"], mixed["paged_frames"], mixed["recovered_frames"]), ("intermittent", 1, 1))
        del sample["paged"]
        self.assertEqual(exposure()["page_routing"], "unknown")
        self.assertIsNone(exposure()["paged_frames"])
        self.assertIsNone(summarize(self.captures, self.poses, 1, "hard")["geometry_sections"]["paged"])
        sample["paged"] = True
        with self.assertRaisesRegex(ValueError, "paged at pose 2"):
            exposure()
        sample["paged"] = 0
        self.captures[2]["route_sample"]["detail_pages"]["feedback_overflow"] = 0
        with self.assertRaisesRegex(ValueError, "feedback_overflow at pose 2"):
            exposure()

    def test_transfer_work_excludes_initial_publication_and_rejects_counter_resets(self):
        for frame, uploaded in zip(self.captures, (900, 920, 920), strict=True):
            frame.update(material_mips=dict(uploaded_bytes=uploaded, copied_bytes=10, reused_bytes=0, stale=0),
                         effective_settings={}, fallback_reasons=[], denied_resources=[])
        rows = list(geometry_observations(self.captures, 0))
        self.assertEqual([row["material_transfers"]["uploaded_bytes"] for row in rows], [None, 20, 0])
        self.assertEqual(rows[1]["material_transfers"]["copied_bytes"], 0)
        self.captures[2]["material_mips"]["uploaded_bytes"] = 10
        with self.assertRaisesRegex(ValueError, "uploaded_bytes at pose 2"):
            list(geometry_observations(self.captures, 1))

    def test_mip_gaps_distinguish_a_warmup_backlog_from_a_new_turn_and_a_changed_reader(self):
        def draw(behind, yaw=0.5):
            return dict(camera=dict(position_m=[0, 0, 1], yaw_rad=yaw, pitch_rad=0.1),
                        material_mips=dict(mip_policy="projected", streamed=8, coarser_than_requested=behind,
                                           gpu_budget_blocked=0, gpu_admission_blocked=0, gpu_over_budget_bytes=0,
                                           memory_pressure=False))

        # A final snapshot with four missing products hides an earlier
        # zero. The first interval began before the measured draws.
        frames = [draw(8), draw(3), draw(5), draw(0), draw(4, 0)]
        frames[1]["material_mips"].update(gpu_budget_blocked=2, memory_pressure=True)
        first, turn = mip_gaps(frames, 1, [{"pose": 0}])
        self.assertEqual((first["first_pose"], first["last_pose"], first["zero_gap_pose"]), (1, 2, 3))
        self.assertEqual((first["previous_products"], first["peak_products"], first["peak_pose"]), (8, 5, 2))
        self.assertEqual(first["pressure_or_denial_frames"], 1)
        self.assertEqual((turn["first_pose"], turn["previous_products"], turn["last_products"]), (4, 0, 4))
        self.assertEqual(turn["entry_motion"], dict(translation_m=0, yaw_rad=-0.5, pitch_rad=0))
        self.assertIsNone(turn["zero_gap_pose"])
        self.assertEqual(turn["end"], "route_end")
        # Switching to a pinned reader cannot clear an existing request.
        frames[3]["material_mips"].update(mip_policy="ray_shading", streamed=0)
        switched, resumed = mip_gaps(frames, 0, [{"pose": 0}])
        self.assertEqual(switched["end"], "configuration_change")
        self.assertIsNone(switched["previous_products"])
        self.assertIsNone(switched["zero_gap_pose"])
        self.assertIsNone(resumed["previous_products"])
        # Even with identical totals, a provider change splits the run.
        before, after = mip_gaps(frames[:3], 1, [{"pose": 0}, {"pose": 2}])
        self.assertEqual(before["end"], "configuration_change")
        self.assertEqual(after["first_pose"], 2)
        self.assertIsNone(after["previous_products"])
        self.assertEqual(mip_gaps([draw(0)], 0, []), [])
        frames[2]["material_mips"]["coarser_than_requested"] = True
        with self.assertRaisesRegex(ValueError, "coarser_than_requested at pose 2"):
            mip_gaps(frames, 1, [])
        del frames[2]["material_mips"]["coarser_than_requested"]
        self.assertIsNone(mip_gaps(frames, 1, []))

    def test_chart_work_separates_initial_partitions_republication_and_ordinary_draws(self):
        for i, frame in enumerate(self.captures):
            frame["route_sample"]["geometry_updates"] = dict(publications=int(i == 0))
            frame["material_mips"] = dict(chart_builds=2-i, chart_vertices=300*(2-i),
                                          chart_cache_hits=2+i, chart_build_ms=5*(2-i))
        work = chart_metrics(self.captures, 1)
        self.assertEqual(work["warmup"]["build_ms"]["max"], 10)
        self.assertEqual(work["other"]["cache_hits"], 7)
        self.captures[1]["route_sample"]["geometry_updates"]["publications"] = 1
        work = chart_metrics(self.captures, 1)
        self.assertEqual(work["publication"]["meshes_built"], 1)
        self.assertEqual(work["publication"]["vertices"], 300)
        self.assertEqual(work["publication"]["peak_build_pose"], 1)
        self.assertEqual(work["other"]["cache_hits"], 4)
        self.assertIsNone(work["other"]["peak_build_pose"])
        self.captures[2]["material_mips"]["chart_build_ms"] = 1
        with self.assertRaisesRegex(ValueError, "chart work at pose 2"):
            chart_metrics(self.captures, 1)
        del self.captures[2]["material_mips"]["chart_build_ms"]
        self.assertIsNone(chart_metrics(self.captures, 1))

    def simulate_pairs(self, change, count=1, instrumentation="timing", technique="hard"):
        args = SimpleNamespace(warmups=1, frames=2, technique=technique, interactive_publication=True, instrumentation=instrumentation,
                               shadow_receiver=(0, 0, 0) if instrumentation == "receiver" else None,
                               exe="unused", size="1x1", timeout=1, geometry_pairs=count, geometry_control="paged", compare=None)
        with tempfile.TemporaryDirectory() as root:
            directory = Path(root)
            project = directory / "test.tproject"
            project.write_bytes(b"test")
            (directory / "scene.tscene").write_bytes(b"scene")
            image = directory / "end.pfm"
            image.write_bytes(b"PF\n1 1\n-1.0\n" + struct.pack("<fff", 1, 2, 3))
            settings = {}

            def set_method(command, **kwargs):
                settings["gpu_geometry"] = command[-1] == "true"

            def draw_route(*params, route):
                if args.shadow_receiver:
                    self.assertEqual(params[5][-2:], ["--shadow-receiver", "0,0,0"])
                enabled = settings["gpu_geometry"]
                frames = copy.deepcopy(self.captures)
                for i, (frame, pose_values) in enumerate(zip(frames, json.loads(route.read_text()), strict=True)):
                    frame["camera"].update(vertical_fov_degrees=52, projection="perspective", position_m=pose_values[:3],
                                           yaw_rad=pose_values[3], pitch_rad=pose_values[4])
                    sample = frame["route_sample"]
                    sample["geometry_sections"].update(dense=0, recovered=int(i == 0), admission=0)
                    sample.update(geometry_demand=dict(provider="virtualized" if enabled else "fixed_pages",
                                  camera="projected_error", shadows="exact_source", rays="inactive"),
                                  mesh_lod=dict(rendered_triangles=112, coarsened_sections=0),
                                  geometry_updates=dict(publications=0, repacks=0, upload_bytes=0, gpu_copy_bytes=0, peak_overlap_bytes=0),
                                  detail_pages=dict(pending_sources=0, partial_pages=0, degraded=0, pages=1, requested=1,
                                                    admitted=1, resident=1, over_budget=0, unmet_pages=0, fully_resident=True,
                                                    feedback_overflow=False, backing_denied=0, row_denied=0, device_denied=0,
                                                    recovery_growth_bytes=0),
                                  detailed_gpu=False, geometry_submissions={}, geometry_intervals=[],
                                  pixel_samples=1, ray_instrumented=False, ray_counter_stage=None,
                                  ray_queries=None, ray_any_hit_queries=None, ray_blockers=None)
                    frame.update(technique=technique, transport=dict(effective="composable", reference_override=False),
                                 mesh_residency=dict(levels=[1, 0, 0]), shadow_work=dict(draw_regions=0, requests=[]),
                                 frame_generation_inputs=dict(effective=False), artifacts={}, linear_product=None,
                                 effective_settings=dict(gpu_geometry=enabled, primary_material_sampling="raster_gradients"),
                                 material_mips=dict(mip_policy="projected", full_chain_reader=None, pin_counts={"coverage": 2},
                                                    streamed=1, pinned=2, resident_bytes=100, pending_bytes=0, effective_kib=64,
                                                    requested_bytes=100, requests=1, deferred=0, pressure_reduced=0,
                                                    requested_mip=0, merged_mip=0, admitted_mip=0, resident_mip=2-i,
                                                    coarser_than_requested=int(i < 2), pending=0, gpu_budget_blocked=0,
                                                    gpu_admission_blocked=0, uploaded_bytes=100*i + 10*enabled, copied_bytes=0,
                                                    reused_bytes=0, stale=0, memory_pressure=False, gpu_over_budget_bytes=0),
                                 upscaling=dict(render_size=[1, 1], display_size=[1, 1], provider=""),
                                 authored_settings={}, view_overrides={}, requested_settings={}, inactive_settings=[],
                                 capabilities=dict(has_shadow_casting_sun=True, has_local_shadow_lights=False),
                                 denied_resources=["secondary"], fallback_reasons=["unsupported_media"])
                    frame["stages"]["visibility"] = dict(frame["stages"]["lighting"])
                    frame["providers"]["visibility"].update(requested="hard_shadows", fallback=None)
                    frame["providers"]["primary"] = dict(requested="raster", effective="raster", fallback=None)
                    frame["stages"]["lighting"]["milliseconds"] += int(enabled)
                change(frames, int(route.parent.name.split("-")[0]), enabled)
                frames[-1].update(artifacts=dict(linear=str(image), display=str(image)), linear_product="composited_scene_radiance")
                return (dict(build=dict(commit="test", configuration="dev"), artifacts=frames[-1]["artifacts"]),
                        dict(captures=frames, interactive_publication=True, publication_ms=1, local_memory={}, upload_staging={},
                             pending_at_publication=0, gpu_committed_resources={"total": {}}), frames[-1])

            with (patch("motion.subprocess.run", side_effect=set_method), patch("motion.capture", side_effect=draw_route),
                  patch("motion.subprocess.check_output", side_effect=lambda _: json.dumps(dict(render_settings=settings))),
                  patch("builtins.print")):
                return paired_geometry(args, directory, "box-close", project, "scene.tscene")

    def test_geometry_pairs_scope_measured_policy_changes_even_with_identical_endpoint(self):
        def change(frames, pair, enabled):
            # Different warmup counters and stage timings do not change the measured controls.
            if enabled:
                frames[0]["fallback_reasons"] = ["warmup"]
                if pair == 2:
                    transient = frames[1]
                    transient["route_sample"]["geometry_demand"]["rays"] = "exact_source"
                    transient["route_sample"]["detail_pages"]["pending_sources"] = 1
                    transient["material_mips"].update(mip_policy="ray_shading", full_chain_reader="probes",
                                                      streamed=0, effective_kib=0, coarser_than_requested=0)
                    transient["material_mips"]["uploaded_bytes"] += 5
                    transient["providers"]["visibility"]["effective"] = "ray_traced_shadows"
                if pair == 4:
                    frames[0]["route_sample"]["detail_pages"]["pending_sources"] = 2
                    frames[1]["stages"]["shadow"].update(cached=False, executed=True, milliseconds=1)
                    # The same page counts can hide another nominal cut,
                    # a new draw and a shadow update.
                    frames[1]["route_sample"]["mesh_lod"] = dict(rendered_triangles=84, coarsened_sections=1)
                    frames[1]["route_sample"]["geometry_submissions"] = dict(shadow=dict(direct=3, gpu_commands=None))
                    frames[1]["route_sample"]["geometry_updates"]["publications"] = 1
                    frames[1].update(ray_atlas_update=dict(action="reuse"), ray_pose_atlas_update=dict(action="none"))
                    frames[1]["shadow_work"] = dict(draw_regions=2, requests=[])
                if pair == 6:
                    frames[1]["route_sample"]["geometry_sections"]["admission"] = 1
                    frames[1]["route_sample"]["detail_pages"].update(device_denied=1, feedback_overflow=True,
                                                                      fully_resident=False, recovery_growth_bytes=64)
                    frames[1]["material_mips"]["requests"] += 3
                    frames[2]["stages"]["shadow"].update(required=False, executed=False, milliseconds=None)
            if pair == 3:
                del frames[2]["route_sample"]["geometry_demand"]
            if pair == 5:
                frames[1]["providers"]["primary"].update(requested="software_primary", fallback="ray_build_pending")
                frames[1]["fallback_reasons"].append("ray_build_pending")

        result = self.simulate_pairs(change, 6)
        self.assertIn("gpu_ms.p99", result["statistics"])
        matched, mixed, missing, transition, fallback, denied = result["pairs"]
        self.assertEqual(matched["comparison"]["scope"], "matched_reported_controls")
        self.assertEqual(matched["candidate"]["exposure"]["recovered_frames"], 0)
        self.assertEqual(matched["candidate"]["mip_gaps"][0]["zero_gap_pose"], 2)
        self.assertEqual(mixed["candidate"]["mip_gaps"], [])
        self.assertEqual(matched["candidate"]["exposure"]["finest_resident_mip_range"], [0, 1])
        self.assertEqual(matched["candidate"]["exposure"]["finest_admitted_mip_range"], [0, 0])
        self.assertEqual(matched["candidate"]["exposure"]["coarser_mip_frames"], 1)
        self.assertEqual(matched["candidate"]["exposure"]["denied_resources"], {"secondary": 2})
        self.assertEqual(matched["candidate"]["exposure"]["fallback_reasons"], {"unsupported_media": 2})
        self.assertEqual(matched["candidate"]["configuration_trace"][0]["configuration"]["fallback_reasons"], ["warmup"])
        self.assertEqual(mixed["endpoint_difference"]["changed_pixels"], 0)
        self.assertEqual(mixed["comparison"]["scope"], "configuration")
        changes = mixed["comparison"]["first_differences"]
        self.assertEqual(set(changes), {"rays", "detail_pages", "material_mips", "material_sampling_policy",
                                        "material_transfers", "providers"})
        self.assertEqual(changes["material_transfers"]["candidate"]["uploaded_bytes"], 105)
        self.assertIn("candidate had pending geometry cooks", mixed["comparison"]["reasons"])
        self.assertEqual(changes["rays"], {"pose": 1, "control": "inactive", "candidate": "exact_source"})
        self.assertEqual(mixed["candidate"]["exposure"]["mip_policy"], ["ray_shading", "projected"])
        self.assertEqual(mixed["candidate"]["exposure"]["full_chain_readers"], ["probes"])
        self.assertEqual(missing["comparison"]["scope"], "configuration")
        self.assertEqual(missing["control"]["exposure"]["missing"]["geometry_provider"], 2)
        self.assertEqual(transition["candidate"]["geometry_cooking"]["measured_pending_frames"], 0)
        self.assertEqual(transition["candidate"]["exposure"]["cooking_frames"], 1)
        self.assertIn("candidate had pending geometry cooks", transition["comparison"]["reasons"])
        self.assertEqual(transition["comparison"]["first_differences"]["stages"],
                         {"pose": 1, "control": {"shadow": "cached"}, "candidate": {"shadow": "executed"}})
        work = transition["comparison"]["first_differences"]
        self.assertEqual(work["mesh_lod"]["candidate"]["rendered_triangles"], 84)
        self.assertEqual(work["geometry_submissions"]["candidate"]["shadow"]["direct"], 3)
        self.assertEqual(work["geometry_updates"]["candidate"], {"publications": 1})
        self.assertEqual(work["shadow_work"]["candidate"], {"draw_regions": 2})
        self.assertEqual(fallback["comparison"]["first_differences"], {})
        self.assertEqual(fallback["comparison"]["scope"], "configuration")
        self.assertEqual(fallback["candidate"]["exposure"]["provider_fallbacks"],
                         [dict(provider="primary", requested="software_primary", effective="raster",
                               fallback="ray_build_pending", frames=1, first_pose=1)])
        self.assertEqual(denied["candidate"]["exposure"]["page_denial_frames"], 1)
        self.assertEqual(denied["candidate"]["exposure"]["feedback_overflow_frames"], 1)
        changes = denied["comparison"]["first_differences"]
        self.assertEqual(set(changes), {"geometry_sections", "detail_pages", "material_footprint_requests", "stages"})
        self.assertEqual(changes["stages"], {"pose": 2, "control": {"shadow": "executed"}, "candidate": {"shadow": "inactive"}})

    def test_matching_pin_totals_can_hide_a_different_usage_at_one_pose(self):
        def change(frames, pair, enabled):
            if enabled:
                frames[1]["material_mips"]["pin_counts"] = {"coverage": 1, "linear_base_color": 1}

        trial = self.simulate_pairs(change, 1)["pairs"][0]
        self.assertEqual(trial["endpoint_difference"]["changed_pixels"], 0)
        self.assertEqual(trial["comparison"]["scope"], "configuration")
        self.assertEqual(trial["comparison"]["first_differences"], {
            "material_mips": {"pose": 1, "control": {"pin_counts": {"coverage": 2}},
                              "candidate": {"pin_counts": {"coverage": 1, "linear_base_color": 1}}}
        })

    def test_paired_counter_replays_use_the_timed_culling_controls(self):
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root)
            exe = folder / "test.exe"
            exe.touch()
            (folder / "assets").mkdir()
            command = ["motion", "--route", "hidden-alley", "--geometry-pairs", "1",
                       "--exe", str(exe), "--out", root, "--instrumentation"]
            options = []
            for mode in ("timing", "geometry", "rays", "receiver"):
                result = dict(timing_scope="fixture")
                if mode == "timing":
                    result["statistics"] = dict.fromkeys(("gpu_ms.p99", "draw_wait_ms.p99"), dict(median_delta=1, improved_pairs=1))
                args = [*command[:-1], "--shadow-receiver", "5,2,0"] if mode == "receiver" else [*command, mode]
                with (patch.object(sys, "argv", args), patch("motion.LAB", exe),
                      patch("motion.build_fingerprint", return_value={}), patch("motion.run_route", return_value=result) as run,
                      patch("builtins.print")):
                    self.assertEqual(main(), 0)
                    self.assertEqual(run.call_args.args[0].instrumentation, mode)
                    options.append(dict(run.call_args.args[0].setting))
            self.assertEqual(options, [options[0]] * 4)
            for key in ("mesh_cluster_culling", "gpu_frustum_culling"):
                self.assertEqual(options[0][key], "true")

    def test_receiver_replay_requires_the_final_frame_and_preserves_partial_results(self):
        def explain(frames, pair, enabled):
            final = frames[-1]
            for frame in frames:
                frame["stages"]["view_layers"] = dict(frame["stages"]["lighting"])
            final["shadow_receiver"] = dict(frame=final["route_sample"]["frame_id"], pixel=[0, 0], light_slot=0,
                                            scope="opaque_or_masked", receiver=dict(entity=3), source="ray",
                                            composited_entity=6,
                                            ray_result="incomplete" if enabled else "blocked",
                                            caster=None if enabled else dict(entity=5))

        diagnostic = self.simulate_pairs(explain, instrumentation="receiver", technique="ray")
        self.assertTrue(diagnostic["diagnostic_only"])
        self.assertNotIn("statistics", diagnostic)
        pair = diagnostic["pairs"][0]
        self.assertEqual(pair["control"]["shadow_receiver"]["caster"]["entity"], 5)
        self.assertEqual(pair["candidate"]["shadow_receiver"]["ray_result"], "incomplete")
        self.assertEqual(pair["comparison"]["first_differences"]["shadow_receiver"]["pose"], 2)
        with self.assertRaisesRegex(ValueError, "Unexpected shadow receiver"):
            self.simulate_pairs(explain)
        for fault in ("early", "missing", "stale", "pixel", "slot", "scope", "layer"):
            def faulty(frames, pair, enabled):
                if fault == "missing":
                    return
                explain(frames, pair, enabled)
                probe = frames[-1]["shadow_receiver"]
                if fault == "early":
                    frames[0]["shadow_receiver"] = probe
                else:
                    probe.update({"stale": {"frame": 1}, "pixel": {"pixel": [1, 0]}, "layer": {"composited_entity": None},
                                  "slot": {"light_slot": 4}, "scope": {"scope": "composite"}}[fault])
            with self.subTest(fault=fault), self.assertRaisesRegex(ValueError, "shadow receiver"):
                self.simulate_pairs(faulty, instrumentation="receiver", technique="ray")

    def test_pairs_reject_different_fixed_lenses_even_with_matching_routes(self):
        def change(frames, pair, enabled):
            for frame in frames:
                frame["camera"]["vertical_fov_degrees"] += int(enabled)
        with self.assertRaisesRegex(ValueError, "fixed_camera"):
            self.simulate_pairs(change)

    def test_pairs_keep_local_requests_and_inactive_visibility(self):
        def change(frames, pair, enabled):
            for frame in frames:
                frame["capabilities"].update(has_shadow_casting_sun=False, has_local_shadow_lights=pair == 1)
                for stage in ("visibility", "shadow"):
                    frame["stages"][stage].update(required=False, cached=False, executed=False, milliseconds=None)
            if pair == 1:
                frames[1]["shadow_work"]["requests"] = [dict(light=12, face=int(enabled), source="missing")]
        local, unlit = self.simulate_pairs(change, 2)["pairs"]
        first = local["comparison"]["first_differences"]["shadow_work"]
        self.assertEqual(first["pose"], 1)
        self.assertEqual(first["candidate"]["requests"][0]["face"], 1)
        self.assertEqual(local["candidate"]["exposure"]["local_shadow_light_frames"], 2)
        self.assertEqual(unlit["comparison"]["scope"], "matched_reported_controls")
        self.assertEqual(unlit["control"]["exposure"]["sun_frames"], 0)
        self.assertEqual(unlit["control"]["exposure"]["shadow_stages"]["visibility"], {"inactive": 2})

    def test_geometry_diagnostic_pairs_distinguish_missing_and_empty_depth(self):
        def change(frames, pair, enabled):
            for index, frame in enumerate(frames):
                frame["stages"]["depth_prepass"] = dict(frame["stages"]["lighting"])
                intervals = frame["route_sample"]["geometry_intervals"]
                depth = dict(label="Camera depth", stage="depth_prepass", primitives=3, vertex_invocations=9,
                             clip_input=3, clip_output=2, pixel_invocations=12, passing_samples=0 if pair == 2 else 4)
                if not (pair == 1 and index == 2 and enabled):
                    intervals.append(depth)
                if frame["stages"]["shadow"]["executed"]:
                    intervals.extend(dict(depth, stage="shadow", label=f"Cascade {i}", passing_samples=5) for i in range(2))
        diagnostic = self.simulate_pairs(change, 2, "geometry")
        self.assertTrue(diagnostic["diagnostic_only"])
        self.assertNotIn("statistics", diagnostic)
        missing, empty = diagnostic["pairs"]
        self.assertEqual(missing["candidate"]["exposure"]["missing"]["geometry_intervals.depth_prepass"], 2)
        self.assertEqual(missing["comparison"]["scope"], "configuration")
        totals = missing["control"]["exposure"]["geometry_counters"]
        self.assertEqual(totals["shadow"], dict(intervals=2, frames=1, primitives=6, passing_samples=10))
        self.assertEqual(totals["depth_prepass"], dict(intervals=2, frames=2, primitives=6, passing_samples=8))
        self.assertIn("candidate had no passing camera depth samples", empty["comparison"]["reasons"])

    def test_ray_diagnostic_pairs_compare_per_pose_and_require_same_owner(self):
        def change(frames, pair, enabled):
            for index, frame in enumerate(frames):
                frame["providers"]["visibility"].update(requested="ray_traced_shadows", effective="ray_traced_shadows")
                frame["stages"]["ao"] = dict(frame["stages"]["lighting"])
                frame["route_sample"].update(ray_instrumented=True, ray_counter_stage="visibility", ray_queries=8,
                                             ray_any_hit_queries=8, ray_blockers=2 + ((index + enabled) % 2))
        diagnostic = self.simulate_pairs(change, instrumentation="rays", technique="ray")
        self.assertTrue(diagnostic["diagnostic_only"])
        self.assertNotIn("statistics", diagnostic)
        pair, = diagnostic["pairs"]
        for role in ("control", "candidate"):
            rates = pair[role]["throughput"]
            self.assertEqual((rates["ray_counter_stage"], rates["ray_any_hit_queries"], rates["ray_blockers"]),
                             ("visibility", 16, 5))
        self.assertEqual(pair["comparison"]["first_differences"]["ray_blockers"], {"pose": 1, "control": 3, "candidate": 2})

        def wrong_owner(frames, pair, enabled):
            change(frames, pair, enabled)
            if enabled:
                for frame in frames:
                    frame["route_sample"]["ray_counter_stage"] = "ao"
        with self.assertRaisesRegex(ValueError, "ray_counter_stage"):
            self.simulate_pairs(wrong_owner, instrumentation="rays", technique="ray")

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
        self.captures[0]["stages"]["reference"].update(executed=False, cached=True, milliseconds=None)
        self.assertIn("adapter_luid", summarize(self.captures, self.poses, 1, "hard"))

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
        self.assertEqual(spikes([51, 52, 50, 60])["50"], {"frames": 3, "longest_run": 2, "recovery_indices": [2],
                                                          "unrecovered_tail": 1, "excess_ms": 13})
        self.assertAlmostEqual(spikes([16.67, 16, 20, 33.33])["16.67"]["excess_ms"], 19.99)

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
        args = SimpleNamespace(warmups=1, frames=2, technique="hard", interactive_publication=False, shadow_receiver=None,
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
