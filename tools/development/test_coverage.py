"""Tests for coverage aggregation and evidence validation."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from . import coverage
from .coverage import ROOT, merge_line_coverage, verify_test_result
from .source_state import capture_source_state


class CoverageTests(unittest.TestCase):
    def test_merge_line_union(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            one, two, output = (tmp / name for name in ("one.lcov", "two.lcov", "merged.lcov"))
            source = ROOT / "engine/ecs/world.h"
            ignored = ROOT / "tests/ecs_core.cpp"
            one.write_text(f"SF:{source}\nDA:10,1\nDA:11,0\nend_of_record\n"
                           f"SF:{ignored}\nDA:10,50\nend_of_record\n", encoding="utf-8")
            two.write_text(f"SF:{source}\nDA:10,2\nDA:11,3\nDA:12,0\nend_of_record\n", encoding="utf-8")
            metrics = merge_line_coverage([one, two], output, True)
            self.assertEqual(metrics, {"files": 1, "lines_found": 3, "lines_hit": 2})
            self.assertEqual(output.read_text(encoding="utf-8"),
                             "TN:\nSF:engine/ecs/world.h\nDA:10,3\nDA:11,3\nDA:12,0\nLF:3\nLH:2\nend_of_record\n")

    def test_empty_coverage_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            report = tmp / "empty.lcov"
            report.write_text("", encoding="utf-8")
            with self.assertRaises(ValueError):
                merge_line_coverage([report], tmp / "output.lcov", True)

    def test_skipped_test_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            junit = Path(directory) / "tests.xml"
            junit.write_text('<testsuite><testcase name="ecs.core" status="notrun"><skipped/></testcase></testsuite>',
                             encoding="utf-8")
            with self.assertRaises(ValueError):
                verify_test_result(junit, "ecs.core")
            junit.write_text('<testsuite><testcase name="ecs.core" status="run"/></testsuite>', encoding="utf-8")
            verify_test_result(junit, "ecs.core")

    def test_junit_rejects_dtd_and_oversized_input(self):
        with tempfile.TemporaryDirectory() as directory:
            junit = Path(directory) / "tests.xml"
            junit.write_text(
                '<!DOCTYPE testsuite [<!ENTITY example "test">]>'
                '<testsuite><testcase name="ecs.core" status="run">&example;</testcase></testsuite>',
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "DTD/entity"):
                verify_test_result(junit, "ecs.core")
            with patch.object(coverage, "MAX_JUNIT_BYTES", 10):
                with self.assertRaisesRegex(ValueError, "exceeds"):
                    verify_test_result(junit, "ecs.core")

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
                rc = coverage.collect_locked("ecs-portable", 1, [], "fixture", coverage.PORTABLE_TESTS, root, root)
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

            def fake_run(report, jobs, args, build, run_dir, tests, final_lcov):
                final_lcov.write_text("stale coverage", encoding="utf-8")
                report.update(metrics={"lines_hit": 1, "lines_found": 1}, lcov=str(final_lcov))

            with (
                patch.object(coverage, "capture_source_state", side_effect=[before, after]),
                patch.object(coverage, "run_coverage_steps", side_effect=fake_run),
            ):
                rc = coverage.collect_locked("ecs-portable", 1, [], "fixture", coverage.PORTABLE_TESTS, root, root)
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
                rc = coverage.collect_locked("ecs-portable", 1, [], "fixture", coverage.PORTABLE_TESTS, root, root)
            report = json.loads((root / "latest.json").read_text(encoding="utf-8"))
            self.assertEqual(rc, 1)
            self.assertEqual(report["failed_stage"], "source_identity_start")
            self.assertFalse(report["source_state_verified"])
            self.assertIsNone(report["revision"])
