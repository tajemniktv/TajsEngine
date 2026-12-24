"""Tests for coverage aggregation and evidence validation."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from . import coverage, native_testing
from .coverage import ROOT, filter_line_coverage
from .native_testing import junit_results
from .source_state import capture_source_state


class CoverageTests(unittest.TestCase):
    def test_ctest_labels_select_cpu_or_hardware_explicitly(self):
        for label in ("cpu", "hardware", "offscreen"):
            command = native_testing.ctest_command(Path("build"), ["native", label])
            self.assertIn("^native$", command)
            self.assertIn(f"^{label}$", command)
        self.assertNotIn("-L", native_testing.ctest_command(Path("build"), []))

    def test_discovery_rejects_empty_selection(self):
        with self.assertRaisesRegex(ValueError, "selected zero tests"):
            coverage.validate_discovered_tests([], Path("TajsEngine.exe").resolve())

    def test_discovery_rejects_wrapped_test_command(self):
        binary = Path("TajsEngine.exe").resolve()
        selected = [{"name": "EcsCore.Example", "command": [str(binary), "--test-in-process"]}]
        coverage.validate_discovered_tests(selected, binary)
        selected[0]["command"] = ["cmake.exe", "-DTEST_EXECUTABLE=" + str(binary)]
        with self.assertRaisesRegex(ValueError, r"EcsCore\.Example.*cmake\.exe.*TajsEngine\.exe"):
            coverage.validate_discovered_tests(selected, binary)

    def test_failed_ctest_discovery_keeps_raw_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            evidence = Path(directory)
            result = subprocess.CompletedProcess(["ctest"], 1, '{"tests": []}', "discovery failed")
            with (patch.object(native_testing.subprocess, "run", return_value=result),
                  self.assertRaisesRegex(RuntimeError, "discovery failed")):
                native_testing.discover(["ctest"], evidence_dir=evidence)
            self.assertEqual((evidence / "ctest-discovery.json").read_text(encoding="utf-8"), result.stdout)
            self.assertEqual((evidence / "ctest-discovery.log").read_text(encoding="utf-8"), result.stderr)

    def test_coverage_includes_engine_lines_and_excludes_test_implementations(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            raw, output = (tmp / name for name in ("raw.lcov", "filtered.lcov"))
            source = ROOT / "engine/ecs/world.h"
            ignored = [ROOT / "tests/native/ecs/ecs_core.cpp", ROOT / "application/native_tests.cpp",
                       ROOT / "thirdparty/nlohmann/json.hpp"]
            raw.write_text(f"SF:{source}\nDA:10,1\nDA:11,0\nend_of_record\n"
                           + "".join(f"SF:{path}\nDA:10,50\nend_of_record\n" for path in ignored), encoding="utf-8")
            self.assertEqual(filter_line_coverage(raw, output), {"files": 1, "lines_found": 2, "lines_hit": 1})
            self.assertEqual(output.read_text(encoding="utf-8"),
                             "TN:\nSF:engine/ecs/world.h\nDA:10,1\nDA:11,0\nLF:2\nLH:1\nend_of_record\n")

    def test_empty_coverage_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            report = tmp / "empty.lcov"
            report.write_text("", encoding="utf-8")
            with self.assertRaises(ValueError):
                filter_line_coverage(report, tmp / "output.lcov")

    def test_junit_records_distinct_statuses(self):
        with tempfile.TemporaryDirectory() as directory:
            junit = Path(directory) / "tests.xml"
            junit.write_text(
                '<testsuite><testcase name="Core.Skip" status="notrun"><skipped/></testcase>'
                '<testcase name="Pass" classname="Core" status="run"/>'
                '<testcase name="Core.Fail" status="fail"><failure/></testcase>'
                '<testcase name="Core.Disabled" status="disabled"/></testsuite>', encoding="utf-8")
            names = ["Core.Skip", "Core.Pass", "Core.Fail", "Core.Disabled"]
            cases = junit_results(junit, names)
            self.assertEqual([cases[name]["status"] for name in names], ["skipped", "passed", "failed", "unavailable"])
            with self.assertRaises(ValueError):
                junit_results(junit, names + ["Core.Missing"])

    def test_junit_rejects_dtd_and_oversized_input(self):
        with tempfile.TemporaryDirectory() as directory:
            junit = Path(directory) / "tests.xml"
            junit.write_text(
                '<!DOCTYPE testsuite [<!ENTITY example "test">]><testsuite><testcase name="Core.Case"/></testsuite>',
                encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "DTD/entity"):
                junit_results(junit, ["Core.Case"])
            with patch.object(native_testing, "MAX_JUNIT_BYTES", 10):
                with self.assertRaisesRegex(ValueError, "exceeds"):
                    junit_results(junit, ["Core.Case"])

    def test_source_state_detects_edits_with_same_git_status(self):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)

            def git(*args):
                subprocess.run(["git", "-c", "core.autocrlf=false", "-c", "commit.gpgsign=false",
                                "-c", "user.name=Coverage Test", "-c", "user.email=coverage-test@example.invalid",
                                *args], cwd=repo, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

            git("init")
            tracked = repo / "source.txt"
            tracked.write_text("original", encoding="utf-8")
            git("add", "source.txt")
            git("commit", "-m", "fixture")
            initial = capture_source_state(repo)
            self.assertFalse(initial["dirty"])
            tracked.write_text("edit one", encoding="utf-8")
            first = capture_source_state(repo)
            tracked.write_text("edit two", encoding="utf-8")
            second = capture_source_state(repo)
            self.assertTrue(first["dirty"])
            self.assertEqual(first["revision"], second["revision"])
            self.assertNotEqual(first["fingerprint"], second["fingerprint"])
            untracked = repo / "new.txt"
            untracked.write_text("new one", encoding="utf-8")
            first = capture_source_state(repo)
            untracked.write_text("new two", encoding="utf-8")
            self.assertNotEqual(first, capture_source_state(repo))

    def test_git_failure_preserves_original_failure_report(self):
        before = {"revision": "a", "dirty": False, "fingerprint": "b"}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            def fail_test(report, *args):
                report["stage"] = "test:ecs.core"
                raise RuntimeError("test failed")

            with (
                patch.object(coverage, "capture_source_state", side_effect=[before, OSError("git unavailable")]),
                patch.object(coverage, "run_coverage_steps", side_effect=fail_test),
            ):
                rc = coverage.collect_locked(coverage.SCOPE, 1, [], "fixture", root, root)
            report = json.loads((root / "latest.json").read_text(encoding="utf-8"))
            self.assertEqual(rc, 1)
            self.assertEqual(report["error"], "test failed")
            self.assertEqual(report["failed_stage"], "test:ecs.core")
            self.assertFalse(report["source_state_verified"])
            self.assertEqual(report["additional_errors"][0]["stage"], "source_identity_end")
            self.assertEqual(report, json.loads((Path(report["run_directory"]) / "result.json").read_text(encoding="utf-8")))
            self.assertFalse((root / "coverage.lcov").exists())

    def test_changed_source_rejects_successful_coverage(self):
        before = {"revision": "a", "dirty": False, "fingerprint": "b"}
        after = {**before, "revision": "c"}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)

            def fake_run(report, jobs, args, build, run_dir, final_lcov):
                final_lcov.write_text("stale coverage", encoding="utf-8")
                report.update(metrics={"lines_hit": 1, "lines_found": 1}, lcov=str(final_lcov))

            with (
                patch.object(coverage, "capture_source_state", side_effect=[before, after]),
                patch.object(coverage, "run_coverage_steps", side_effect=fake_run),
            ):
                rc = coverage.collect_locked(coverage.SCOPE, 1, [], "fixture", root, root)
            report = json.loads((root / "latest.json").read_text(encoding="utf-8"))
            self.assertEqual(rc, 1)
            self.assertEqual(report["failed_stage"], "source_identity_end")
            self.assertEqual(report["revision"], "a")
            self.assertEqual(report["source_state_end"]["revision"], "c")
            self.assertNotIn("lcov", report)
            self.assertFalse((root / "coverage.lcov").exists())

    def test_metadata_start_failure_is_reported(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with patch.object(coverage, "capture_source_state", side_effect=OSError("git unavailable")):
                rc = coverage.collect_locked(coverage.SCOPE, 1, [], "fixture", root, root)
            report = json.loads((root / "latest.json").read_text(encoding="utf-8"))
            self.assertEqual(rc, 1)
            self.assertEqual(report["failed_stage"], "source_identity_start")
            self.assertFalse(report["source_state_verified"])
            self.assertIsNone(report["revision"])

    def test_build_prepares_render_fixture_with_isolated_profile_output(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            build, run_dir = tmp / "build", tmp / "run"
            build.mkdir()
            run_dir.mkdir()
            (build / "CMakeCache.txt").write_text("TAJS_COVERAGE:BOOL=ON\nBUILD_TESTING:BOOL=ON\n", encoding="utf-8")
            calls = []

            def record_command(command, log, *, env=None):
                calls.append((command, env))
                if "--build" in command:
                    raise RuntimeError("stop after build")

            report = {"preset": "coverage"}
            with (
                patch.object(coverage, "llvm_tools", return_value=("llvm-profdata", "llvm-cov")),
                patch.object(coverage, "run_command", side_effect=record_command),
                self.assertRaisesRegex(RuntimeError, "stop after build"),
            ):
                coverage.run_coverage_steps(report, 4, [], build, run_dir, tmp / "coverage.lcov")
            build_cmd, build_env = calls[1]
            self.assertEqual(build_cmd[-3:], ["--target", "TajsEngine", "tajs_render_fixture"])
            self.assertEqual(build_env["LLVM_PROFILE_FILE"], str(run_dir / "fixture-%p.profraw"))
            self.assertNotIn("TAJS_COVERAGE_PROFILE_DIR", build_env)
