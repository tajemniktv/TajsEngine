"""Regression tests for build ownership, evidence retention and safe cleanup."""
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from . import artifact_store, build_lifecycle, coverage


class BuildLifecycleTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        presets = [{"name": name, "binaryDir": "$" + "{sourceDir}/cmake-build-" + name}
                   for name in build_lifecycle.PRESETS]
        (self.root / "CMakePresets.json").write_text(json.dumps({"configurePresets": presets}), encoding="utf-8")

    def build(self, preset, *, home=None):
        path = self.root / ("cmake-build-" + preset)
        path.mkdir(exist_ok=True)
        (path / "CMakeCache.txt").write_text(
            f"CMAKE_HOME_DIRECTORY:INTERNAL={(home or self.root).as_posix()}\n", encoding="utf-8")
        (path / "object.obj").write_bytes(b"compiled")
        return path

    def coverage_run(self, store, name, status="passed", size=16, keep=False, complete=True):
        run = store / name
        run.mkdir(parents=True)
        (run / "profiles").mkdir()
        (run / "profiles" / "test.profraw").write_bytes(b"x" * size)
        if complete:
            (run / "result.json").write_text(json.dumps({
                "status": status, "source_state_verified": True, "keep_raw_profiles": keep
            }), encoding="utf-8")
        if status == "passed":
            for name in ("coverage.profdata", "raw.lcov", "coverage.lcov", "tests.xml", "test.log"):
                (run / name).write_bytes(b"evidence")
        return run

    def test_temporary_success_discards_only_owned_tree(self):
        def operation():
            self.build("asan")
            return 0
        self.assertEqual(build_lifecycle.run_managed(self.root, "asan", operation, temporary=True), 0)
        self.assertFalse((self.root / "cmake-build-asan").exists())

    def test_failure_retains_owned_tree_and_successful_retry_discards_it(self):
        def fail():
            self.build("asan")
            return 1
        self.assertEqual(build_lifecycle.run_managed(self.root, "asan", fail, temporary=True), 1)
        build = self.root / "cmake-build-asan"
        self.assertTrue((build / "object.obj").is_file())
        self.assertTrue(build_lifecycle.owned_tree(self.root, "asan", build))
        self.assertEqual(build_lifecycle.run_managed(self.root, "asan", lambda: 0, temporary=True), 0)
        self.assertFalse(build.exists())

    def test_existing_tree_and_explicit_keep_are_preserved(self):
        existing = self.build("coverage")
        build_lifecycle.run_managed(self.root, "coverage", lambda: 0, temporary=True)
        self.assertTrue(existing.is_dir())
        def fail():
            self.build("asan")
            return 1
        build_lifecycle.run_managed(self.root, "asan", fail, temporary=True)
        build_lifecycle.run_managed(self.root, "asan", lambda: 0, temporary=True, keep=True)
        build = self.root / "cmake-build-asan"
        self.assertTrue(build.is_dir())
        self.assertFalse((build / build_lifecycle.MARKER).exists())
        build_lifecycle.run_managed(self.root, "asan", lambda: 0, temporary=True)
        self.assertTrue(build.is_dir())

    def test_cleanup_protects_development_and_other_source_tree(self):
        development = self.build("development")
        foreign = self.build("asan", home=self.root / "another-source")
        with self.assertRaisesRegex(ValueError, "Development"):
            build_lifecycle.clean(self.root, "temporary", ["development"], apply=True)
        with self.assertRaisesRegex(ValueError, "another source"):
            build_lifecycle.clean(self.root, "temporary", ["asan"], apply=True)
        self.assertTrue(development.is_dir())
        self.assertTrue(foreign.is_dir())

    def test_lock_blocks_cleanup_and_releases_after_error(self):
        self.build("asan")
        with build_lifecycle.preset_lock(self.root, "asan"):
            with self.assertRaisesRegex(ValueError, "in use"):
                build_lifecycle.clean(self.root, "temporary", ["asan"], apply=True)
        with self.assertRaisesRegex(RuntimeError, "failure"):
            with build_lifecycle.preset_lock(self.root, "asan"):
                raise RuntimeError("failure")
        with build_lifecycle.preset_lock(self.root, "asan"):
            pass

    def test_preview_then_remove_archives_legacy_evidence(self):
        build = self.build("coverage")
        binary = build / "TajsEngine.exe"
        binary.write_bytes(b"instrumented binary")
        identity = artifact_store.digest(binary)
        legacy = build / "coverage"
        run = self.coverage_run(legacy, "run-legacy")
        (legacy / "latest.json").write_text(json.dumps({"binary": {"sha256": identity}}), encoding="utf-8")
        preview = build_lifecycle.clean(self.root, "temporary", ["coverage"])
        self.assertGreater(preview["candidate_bytes"], 0)
        self.assertTrue(run.is_dir())
        result = build_lifecycle.clean(self.root, "temporary", ["coverage"], apply=True)
        archived = Path(result["builds"][0]["archived_coverage"])
        self.assertFalse(build.exists())
        self.assertTrue((archived / "run-legacy" / "coverage.profdata").is_file())
        self.assertTrue((archived / "run-legacy" / "profiles" / "test.profraw").is_file())
        self.assertEqual(artifact_store.digest(archived.parent / "binaries" / f"{identity}.exe"), identity)

    def test_stale_cleanup_leaves_active_objects_and_nonidentical_dlls(self):
        build = self.build("development")
        objects = build / "tests" / "CMakeFiles" / "old.dir"
        objects.mkdir(parents=True)
        active = objects / "active.obj"
        obsolete = objects / "dead.obj"
        dep = objects / "dead.obj.d"
        for path in (active, obsolete, dep):
            path.write_bytes(b"objects")
        test_root = build / "tests"
        original = build / "amd_fidelityfx_upscaler_dx12.dll"
        copy = test_root / original.name
        original.write_bytes(b"runtime")
        copy.write_bytes(b"runtime")
        different = test_root / "amd_fidelityfx_loader_dx12.dll"
        different.write_bytes(b"local")
        (build / different.name).write_bytes(b"other")
        arbitrary = test_root / "custom.dll"
        arbitrary.write_bytes(b"same")
        (build / arbitrary.name).write_bytes(b"same")
        outputs = {build_lifecycle.normalized(active)}
        with patch.object(build_lifecycle, "ninja_outputs", return_value=outputs):
            preview = build_lifecycle.clean(self.root, "stale", ["development"])
            self.assertEqual(preview["builds"][0]["files"], 3)
            self.assertTrue(obsolete.is_file())
            build_lifecycle.clean(self.root, "stale", ["development"], apply=True)
        for path in (obsolete, dep, copy):
            self.assertFalse(path.exists())
        for path in (active, different, original, arbitrary):
            self.assertTrue(path.is_file())

    def test_old_standalone_test_target_protects_duplicate_runtime(self):
        build = self.build("development")
        tests = build / "tests"
        tests.mkdir()
        original = build / "amd_fidelityfx_upscaler_dx12.dll"
        copy = tests / original.name
        original.write_bytes(b"runtime")
        copy.write_bytes(b"runtime")
        with patch.object(build_lifecycle, "ninja_outputs",
                          return_value={build_lifecycle.normalized(tests / "old_test.exe")}):
            self.assertNotIn(copy, build_lifecycle.stale_files(self.root, "development", build))

    def test_raw_retention_preserves_indexed_evidence_and_bounds_failures(self):
        store = artifact_store.ensure_artifact_root(self.root) / "coverage"
        success = self.coverage_run(store, "run-success")
        pinned = self.coverage_run(store, "run-pinned", keep=True)
        incomplete = self.coverage_run(store, "run-incomplete", complete=False)
        old = self.coverage_run(store, "run-old-fail", status="failed", size=10)
        new = self.coverage_run(store, "run-new-fail", status="failed", size=10)
        os.utime(old / "result.json", (1000, 1000))
        os.utime(new / "result.json", (2000, 2000))
        plan = artifact_store.raw_retention_plan([store], failed_budget=12)
        self.assertEqual({item["run"] for item in plan}, {success, old})
        self.assertEqual(artifact_store.apply_raw_plan(plan), 26)
        for run in (pinned, incomplete, new):
            self.assertTrue((run / "profiles" / "test.profraw").exists())
        for name in ("coverage.profdata", "coverage.lcov", "tests.xml", "test.log", "result.json"):
            self.assertTrue((success / name).is_file())

    def test_successful_collector_retains_exact_binary_and_prunes_raw(self):
        store = artifact_store.ensure_artifact_root(self.root) / "coverage"
        store.mkdir()
        build = self.build("coverage")
        binary = build / "TajsEngine.exe"
        binary.write_bytes(b"instrumented binary")
        state = {"revision": "a", "dirty": False, "fingerprint": "b"}
        def fake_run(report, jobs, args, build_path, run_dir, final_lcov):
            (run_dir / "profiles").mkdir()
            (run_dir / "profiles" / "test.profraw").write_bytes(b"raw")
            for name in ("coverage.profdata", "raw.lcov"):
                (run_dir / name).write_bytes(b"indexed")
            final_lcov.write_bytes(b"filtered")
            report.update(binary={"path": str(binary), "sha256": artifact_store.digest(binary)},
                          metrics={"lines_hit": 1, "lines_found": 1}, profile_count=1,
                          lcov=str(final_lcov), requested_tests=["test"], passed_tests=["test"])
        with (
            patch.object(coverage, "capture_source_state", return_value=state),
            patch.object(coverage, "run_coverage_steps", side_effect=fake_run),
        ):
            rc = coverage.collect_locked(coverage.SCOPE, 1, [], "coverage", build, store)
        self.assertEqual(rc, 0)
        result = json.loads((store / "latest.json").read_text(encoding="utf-8"))
        self.assertEqual(result["status"], "passed")
        self.assertEqual(result["raw_retention"]["removed_bytes"], 3)
        self.assertEqual(Path(result["binary"]["retained_path"]).read_bytes(), binary.read_bytes())
        self.assertEqual(Path(result["run_lcov"]).read_bytes(), b"filtered")
        self.assertEqual(list(Path(result["run_directory"]).rglob("*.profraw")), [])
