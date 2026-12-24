"""Exercise CLI test selection against a small CTest registry."""

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import tajs as cli


class TestSelectionTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        build = root / "cmake-build-development"
        build.mkdir()
        (root / "CMakePresets.json").write_text(json.dumps({"configurePresets": [
            {"name": "development", "binaryDir": "${sourceDir}/cmake-build-development"}
        ]}), encoding="utf-8")
        executable = Path(sys.executable).as_posix()
        entries = {
            "Core.Smoke": "regression;native;cpu;ecs",
            "Render.Smoke": "regression;native;hardware;renderer",
            "Core.Reference": "qualification;native;hardware;ecs;preregression",
            "Render.Compare": "qualification;native;hardware;renderer",
            "Render.Reference": "qualification;native;hardware;renderer;prolonged",
            "Render.LongReference": "qualification;native;hardware;renderer;long",
            "Render.OffscreenReference": "qualification;native;offscreen;renderer",
            "Render.PythonReference": "qualification;python;hardware;renderer",
            "Render.Benchmark": "benchmark;native;hardware;renderer;long",
        }
        (build / "CTestTestfile.cmake").write_text("\n".join(
            f'add_test({name} [[{executable}]] -c "pass" --test-in-process)\n'
            f'set_tests_properties({name} PROPERTIES LABELS "{labels}")'
            for name, labels in entries.items()
        ), encoding="utf-8")
        self.enterContext(patch.object(cli, "ROOT", root))
        self.enterContext(patch.object(cli, "build_directory", return_value=build))

    def run_cli(self, command, *args):
        output, error = StringIO(), StringIO()
        with (patch.object(sys, "argv", ["tajs.py", command, "--json", *args]),
              redirect_stdout(output), redirect_stderr(error)):
            result = cli.main()
        return result, json.loads(output.getvalue()) if output.getvalue() else None, error.getvalue()

    def listed(self, command, *args):
        code, inventory, error = self.run_cli(command, "--list", *args)
        self.assertEqual(code, 0, error)
        return {case["name"] for case in inventory}

    def test_purpose_selections_partition_the_unfiltered_inventory(self):
        expected = {
            "regression": {"Core.Smoke", "Render.Smoke"},
            "qualification": {"Core.Reference", "Render.Compare", "Render.Reference", "Render.LongReference",
                              "Render.OffscreenReference", "Render.PythonReference"},
            "benchmark": {"Render.Benchmark"},
        }
        for suite, cases in expected.items():
            with self.subTest(suite=suite):
                self.assertEqual(self.listed("test", "--suite", suite), cases)
        all_cases = set.union(*expected.values())
        self.assertEqual(self.listed("test"), all_cases)
        self.assertEqual(self.listed("test", "--suite", "all"), all_cases)

    def test_skip_long_intersects_validate_profile_and_other_selectors(self):
        self.assertEqual(self.listed(
            "validate", "--profile", "hardware", "--subsystem", "renderer", "--type", "native",
            "--suite", "qualification", "--skip-long", "--filter", "Reference$",
        ), {"Render.Reference"})
        code, inventory, _ = self.run_cli("test", "--list", "--suite", "benchmark", "--skip-long")
        self.assertEqual(code, 1)
        self.assertEqual(inventory, [])

    def test_run_excludes_long_and_records_selection(self):
        code, report, error = self.run_cli(
            "test", "--suite", "qualification", "--skip-long", "--label", "native",
        )
        self.assertEqual(code, 0, error)
        self.assertEqual(report["suite"], "qualification")
        self.assertTrue(report["skip_long"])
        expected = {"Core.Reference", "Render.Compare", "Render.Reference", "Render.OffscreenReference"}
        self.assertEqual(set(report["tests"]["requested_tests"]), expected)
        self.assertEqual(set(report["tests"]["cases"]), expected)

    def test_batch_uses_the_same_filtered_native_inventory(self):
        with patch.object(cli, "test_result", return_value={"status": "passed"}) as execute:
            code, _, error = self.run_cli("test", "--suite", "qualification", "--skip-long", "--batch")
        self.assertEqual(code, 0, error)
        self.assertTrue(execute.call_args.kwargs["batch"])
        self.assertEqual({case["name"] for case in execute.call_args.args[1]},
                         {"Core.Reference", "Render.Compare", "Render.Reference", "Render.OffscreenReference"})

    def test_coverage_validation_rejects_narrowing_selectors(self):
        for args in (("--suite", "regression"), ("--skip-long",)):
            with self.subTest(args=args), patch.object(cli, "collect") as collect:
                code, _, error = self.run_cli("validate", "--instrumentation", "coverage", *args)
                self.assertEqual(code, 1)
                self.assertIn("complete Windows-native CPU scope", error)
                collect.assert_not_called()

    def test_all_skipped_selection_exits_nonzero_while_mixed_pass_and_skip_succeeds(self):
        all_skipped = {"status": "skipped", "cases": {"Core.Smoke": {"status": "skipped"}}}
        with patch.object(cli, "test_result", return_value=all_skipped):
            code, report, error = self.run_cli("test", "--filter", "^Core\\.Smoke$")
        self.assertEqual(code, 1, error)
        self.assertEqual(report["status"], "skipped")
        mixed = {"status": "passed", "cases": {"Core.Smoke": {"status": "passed"}, "Render.Smoke": {"status": "skipped"}}}
        with patch.object(cli, "test_result", return_value=mixed):
            code, report, error = self.run_cli("test", "--suite", "regression")
        self.assertEqual(code, 0, error)
        self.assertEqual(report["status"], "passed")
