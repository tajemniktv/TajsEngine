"""Tests for coverage aggregation and evidence validation."""
from pathlib import Path
import tempfile
import unittest

from .coverage import ROOT, merge_line_coverage, verify_test_result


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


if __name__ == "__main__":
    unittest.main()
