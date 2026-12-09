"""CPU-only validation of external observation attribution and artifact identities."""
import importlib.util
import json
from pathlib import Path
import tempfile
import sys
import unittest
import threading

SPEC = importlib.util.spec_from_file_location("diagnostics_tools", Path(__file__).resolve().parents[1] / "tools/profiling/diagnostics_tools.py")
TOOLS = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(TOOLS)
sys.modules["diagnostics_tools"] = TOOLS
RUNNER_SPEC = importlib.util.spec_from_file_location("diagnostics_regression", Path(__file__).resolve().parents[1] / "tools/profiling/regression.py")
RUNNER = importlib.util.module_from_spec(RUNNER_SPEC)
RUNNER_SPEC.loader.exec_module(RUNNER)


class DiagnosticsToolsTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)

    def tearDown(self):
        self.temporary.cleanup()

    def csv(self, body):
        path = self.root / "present.csv"
        path.write_text(body, encoding="utf-8")
        return path

    def test_exact_qpc_and_scoped_host(self):
        start = 2 ** 54 + 1
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC,DisplayedTime,FrameType\n"
                        f"42,0xABC,{start},16.6,Application\n43,0xABC,{start},NA,Unknown\n")
        anchor = {"process_id": 42, "swapchain_address": "abc", "host_id": 9,
                  "swapchain_generation": 3, "begin_qpc": start, "end_qpc": start + 10}
        result = TOOLS.import_presentmon(path, anchors=[anchor])
        self.assertEqual(result["records"][0]["cpu_start_qpc"], start)
        self.assertEqual(result["records"][0]["host_id"], 9)
        self.assertIsNone(result["records"][0]["scene_frame_id"])
        self.assertIsNone(result["records"][1]["host_id"])
        self.assertEqual(result["records"][1]["display_status"], "not_displayed")

    def test_ambiguous_swapchain_lifetime_is_not_guessed(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC\n42,0xa,100\n")
        anchor = {"process_id": 42, "swapchain_address": "0xa", "host_id": 9,
                  "swapchain_generation": 1, "begin_qpc": 0, "end_qpc": 200}
        result = TOOLS.import_presentmon(path, anchors=[anchor, {**anchor, "host_id": 10}])
        self.assertEqual(result["ambiguous_hosts"], 1)
        self.assertIsNone(result["records"][0]["host_id"])
        self.assertEqual(result["records"][0]["display_status"], "unavailable")

    def test_relative_time_rejected(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartTime\n42,0xa,1\n")
        with self.assertRaisesRegex(ValueError, "qpc_time"):
            TOOLS.import_presentmon(path)

    def test_nonfinite_metric_rejected(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC,DisplayedTime\n42,0xa,100,NaN\n")
        with self.assertRaises(ValueError):
            TOOLS.import_presentmon(path)

    def test_duplicate_columns_and_incomplete_rows_rejected(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC,CPUStartQPC\n42,0xa,100,100\n")
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            TOOLS.import_presentmon(path)
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC\n42,0xa\n")
        with self.assertRaisesRegex(ValueError, "Malformed"):
            TOOLS.import_presentmon(path)

    def test_capture_is_bounded(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC\n42,0xa,100\n42,0xa,101\n")
        with self.assertRaisesRegex(ValueError, "row limit"):
            TOOLS.import_presentmon(path, max_rows=1)

    def test_native_bulk_changes_identity(self):
        exe = self.root / "engine.exe"
        exe.write_bytes(b"not executed")
        project = self.root / "project"
        bulk = project / "Bulk"
        bulk.mkdir(parents=True)
        (project / "scene.tlevel").write_text("{}")
        payload = bulk / ("a" * 64 + ".bin")
        payload.write_bytes(b"first")
        before = TOOLS.bundle_identity(exe, project=project)
        payload.write_bytes(b"second")
        after = TOOLS.bundle_identity(exe, project=project)
        self.assertNotEqual(before["project"], after["project"])
        self.assertFalse(before["gpu_measurements_performed"])

    def test_no_overwrite_and_future_preference_schema(self):
        path = self.root / "config.json"
        TOOLS.write_new(path, {"schema_version": 99, "tools": {}})
        with self.assertRaises(FileExistsError):
            TOOLS.write_new(path, {})
        with self.assertRaisesRegex(ValueError, "schema"):
            TOOLS.load_config(path)

    def test_json_read_is_bounded_and_duplicate_keys_are_rejected(self):
        path = self.root / "bounded.json"
        path.write_text('{"x":1,"x":2}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Duplicate JSON"):
            TOOLS.read_json(path)
        with self.assertRaisesRegex(ValueError, "exceeds"):
            TOOLS.read_json(path, limit=4)

    def test_external_output_is_drained_but_log_is_capped(self):
        log = self.root / "child.log"
        result = TOOLS.run_external([sys.executable, "-c", "import sys; sys.stdout.buffer.write(b'x' * (5 * 1024 * 1024))"], log, 10)
        self.assertEqual(result["exit_code"], 0)
        self.assertEqual(log.stat().st_size, 4 * 1024 * 1024)
        self.assertTrue(result["log_truncated"])
        self.assertFalse(result["log_incomplete"])

    def test_external_timeout_retires_its_output_thread(self):
        before = {thread.ident for thread in threading.enumerate()}
        result = TOOLS.run_external([sys.executable, "-c", "import time; time.sleep(10)"], self.root / "timeout.log", .1)
        self.assertTrue(result["timed_out"])
        self.assertNotEqual(result["exit_code"], 0)
        self.assertEqual({thread.ident for thread in threading.enumerate()}, before)

    def test_inherited_output_pipe_does_not_leave_a_writer_alive(self):
        before = {thread.ident for thread in threading.enumerate()}
        code = "import subprocess,sys; subprocess.Popen([sys.executable,'-c','import time; time.sleep(6)']); print('parent ended')"
        log = self.root / "inherited.log"
        result = TOOLS.run_external([sys.executable, "-c", code], log, 10)
        self.assertEqual(result["exit_code"], 0)
        self.assertTrue(result["log_incomplete"])
        self.assertEqual({thread.ident for thread in threading.enumerate()}, before)
        log.rename(self.root / "closed.log")

    def test_planning_is_interleaved_and_does_not_execute(self):
        config = {"schema_version": 1, "workloads": [{"name": "cornell", "arguments": ["--open", "{repo}/Cornell.tlevel"]}]}
        result = RUNNER.workload_plan(config, {"before": self.root / "absent-before.exe", "after": self.root / "absent-after.exe"},
                                      self.root, self.root / "uncreated", 2)
        self.assertEqual([run["variant"] for run in result], ["before", "after", "after", "before"])
        self.assertFalse((self.root / "uncreated").exists())
        self.assertIn("--diagnostics-session", result[0]["command"])

    def test_workload_output_override_rejected(self):
        config = {"schema_version": 1, "workloads": [{"name": "cornell", "arguments": ["--capture-dir", "shared"]}]}
        with self.assertRaisesRegex(ValueError, "owns capture"):
            RUNNER.workload_plan(config, {"before": self.root / "absent.exe"}, self.root, self.root / "out", 1)

    def test_workload_context_and_external_lab(self):
        config = {"schema_version": 1, "workloads": [{"name": "cornell", "arguments": ["--open", "{lab}/Cornell.tlevel"],
                  "cache_state": "retained", "phase": "startup"}]}
        result = RUNNER.workload_plan(config, {"before": self.root / "absent.exe"}, self.root, self.root / "out", 1,
                                      background="none declared", lab=self.root / "external-lab")
        command = result[0]["command"]
        self.assertIn(str(self.root / "external-lab") + "/Cornell.tlevel", command)
        self.assertIn("background=none declared", command)
        self.assertIn("cache_state=retained", command)
        self.assertIn("phase=startup", command)
        with self.assertRaises(ValueError):
            RUNNER.workload_plan({"schema_version": 1, "workloads": []}, {}, self.root, self.root / "out", 1)

    def session_fixture(self, values):
        path = self.root / "session.json"
        frames = [{"kind": 1, "status": 0, "gpu_status": 0, "reused_image": False, "generated": False,
                   "sequence": i + 1, "id": i + 1, "gpu_elapsed_ms": value} for i, value in enumerate(values)]
        frames.append({**frames[0], "kind": 0, "gpu_elapsed_ms": 900})
        frames.append({**frames[0], "gpu_status": 3, "gpu_elapsed_ms": 0})
        frames.append({**frames[0], "status": 7, "gpu_status": 0, "gpu_elapsed_ms": 800})
        TOOLS.write_new(path, {"format": "tajs.diagnostics.session", "version": 1, "frames": frames,
                              "complete": True, "truncated": False, "dropped_events": 0, "dropped_frames": 0, "manifest": {}})
        return path

    def test_scene_series_excludes_host_and_unavailable_values(self):
        result = RUNNER.summarize_session(self.session_fixture([0, 2, 8]), warmup=1)
        self.assertEqual(result["scene_gpu_ms"], [2, 8])
        self.assertEqual(result["scene_frame_ids"], [2, 3])
        self.assertEqual(result["median_scene_gpu_ms"], 2)
        self.assertFalse(result["tail_statistics_reported"])

    def test_invalid_scene_duration_is_not_a_measurement(self):
        with self.assertRaisesRegex(ValueError, "Invalid scene GPU"):
            RUNNER.summarize_session(self.session_fixture([True]), warmup=0)
        (self.root / "session.json").unlink()
        path = self.session_fixture([1])
        path.write_text(path.read_text().replace('"gpu_elapsed_ms": 1', '"gpu_elapsed_ms": 1e999'))
        with self.assertRaisesRegex(ValueError, "Invalid scene GPU"):
            RUNNER.summarize_session(path, warmup=0)


if __name__ == "__main__":
    unittest.main()
