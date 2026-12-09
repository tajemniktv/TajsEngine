"""CPU-only validation of external observation attribution and artifact identities."""
import importlib.util
import json
from pathlib import Path
import tempfile
import sys
import unittest
import threading
from unittest import mock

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

    def test_current_presentmon_display_schema_preserves_units_and_unknown_lineage(self):
        start = 2 ** 54 + 1
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC,MsUntilDisplayed,MsBetweenDisplayChange,FrameType\n"
                        f"42,0xABC,{start},49.8548,NA,Application\n"
                        f"42,0xABC,{start + 1},NA,NA,Application\n"
                        f"42,0xABC,{start + 2},0.0000,16.6667,Application\n"
                        f"42,0xABC,{start + 3},,NA,Application\n"
                        f"42,0xABC,{start + 4},N/A,NA,Application\n")
        result = TOOLS.import_presentmon(path, process_id=42)
        records = result["records"]
        self.assertEqual([row["display_status"] for row in records],
                         ["observed", "not_displayed", "observed", "unavailable", "unavailable"])
        self.assertEqual([row["cpu_start_qpc"] for row in records], list(range(start, start + 5)))
        self.assertEqual(records[0]["MsUntilDisplayed_ms"], 49.8548)
        self.assertIsNone(records[0]["MsBetweenDisplayChange_ms"])
        self.assertEqual(records[2]["MsUntilDisplayed_ms"], 0.0)
        self.assertEqual(records[2]["MsBetweenDisplayChange_ms"], 16.6667)
        self.assertNotIn("DisplayedTime_ms", records[2])
        for row in records:
            self.assertEqual(row["display_status_source"], "MsUntilDisplayed")
            self.assertEqual(row["frame_type_observed"], "Application")
            self.assertIsNone(row["host_id"])
            self.assertIsNone(row["swapchain_generation"])
            self.assertIsNone(row["scene_frame_id"])
        self.assertEqual(result["unmatched_hosts"], 5)

    def test_previous_display_interval_does_not_infer_current_display(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC,MsBetweenDisplayChange\n42,0xa,100,16.6\n")
        row = TOOLS.import_presentmon(path)["records"][0]
        self.assertEqual(row["MsBetweenDisplayChange_ms"], 16.6)
        self.assertEqual(row["display_status"], "unavailable")
        self.assertIsNone(row["display_status_source"])

    def test_v2_display_schema_distinguishes_numeric_zero_na_and_missing(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC,DisplayedTime\n"
                        "42,0xa,100,0.0000\n42,0xa,101,NA\n42,0xa,102,\n")
        rows = TOOLS.import_presentmon(path)["records"]
        self.assertEqual([row["display_status"] for row in rows], ["observed", "not_displayed", "unavailable"])
        self.assertTrue(all(row["display_status_source"] == "DisplayedTime" for row in rows))
        self.assertEqual(rows[0]["DisplayedTime_ms"], 0.0)

    def test_ambiguous_swapchain_lifetime_is_not_guessed(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC\n42,0xa,100\n")
        anchor = {"process_id": 42, "swapchain_address": "0xa", "host_id": 9,
                  "swapchain_generation": 1, "begin_qpc": 0, "end_qpc": 200}
        result = TOOLS.import_presentmon(path, anchors=[anchor, {**anchor, "host_id": 10}])
        self.assertEqual(result["ambiguous_hosts"], 1)
        self.assertIsNone(result["records"][0]["host_id"])
        self.assertEqual(result["records"][0]["display_status"], "unavailable")

    def test_explicit_main_host_zero_is_distinct_from_unknown(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC\n42,0xa,100\n42,0xa,200\n")
        anchor = {"process_id": 42, "swapchain_address": "a", "host_id": 0,
                  "swapchain_generation": 1, "begin_qpc": 100, "end_qpc": 200}
        result = TOOLS.import_presentmon(path, anchors=[anchor])
        self.assertEqual(result["records"][0]["host_id"], 0)
        self.assertIsNone(result["records"][1]["host_id"])
        self.assertEqual(result["unmatched_hosts"], 1)
        self.assertIsNone(result["records"][0]["scene_frame_id"])
        with self.assertRaisesRegex(ValueError, "Invalid host"):
            TOOLS.import_presentmon(path, anchors=[{**anchor, "host_id": -1}])

    def test_relative_time_rejected(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartTime\n42,0xa,1\n")
        with self.assertRaisesRegex(ValueError, "qpc_time"):
            TOOLS.import_presentmon(path)

    def test_invalid_display_metric_rejected(self):
        for field in ("DisplayedTime", "MsUntilDisplayed", "MsBetweenDisplayChange"):
            for value in ("NaN", "inf", "-1"):
                with self.subTest(field=field, value=value):
                    path = self.csv(f"ProcessID,SwapChainAddress,CPUStartQPC,{field}\n42,0xa,100,{value}\n")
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

    def test_malformed_tool_preferences_are_input_errors(self):
        path = self.root / "preferences.json"
        for value in ([], None, {"schema_version": 1, "tools": {"pix": []}},
                      {"schema_version": 1, "tools": {"pix": ""}}):
            path.write_text(json.dumps(value), encoding="utf-8")
            with self.assertRaises(ValueError):
                TOOLS.load_config(path)

    def test_malformed_presentmon_anchors_and_pid_are_input_errors(self):
        path = self.csv("ProcessID,SwapChainAddress,CPUStartQPC\n42,0xa,100\n")
        for anchors in ({}, [None], [{}], [{"process_id": 42}]):
            with self.assertRaises(ValueError):
                TOOLS.import_presentmon(path, anchors=anchors)
        for pid in (0, -1):
            with self.assertRaisesRegex(ValueError, "PID"):
                TOOLS.import_presentmon(path, process_id=pid)

    def test_presentmon_artifacts_never_alias_output(self):
        config = self.root / "tools.json"
        TOOLS.write_new(config, {"schema_version": 1, "tools": {"presentmon": sys.executable}})
        for name in ("capture.log", "capture.capture.json"):
            output = self.root / name
            def captured(command, log, timeout, captured_output=output):
                self.assertNotEqual(log, captured_output)
                captured_output.write_text("CSV capture", encoding="utf-8")
                Path(log).write_text("collector log", encoding="utf-8")
                return {"exit_code": 0}
            with mock.patch.object(TOOLS, "run_external", side_effect=captured):
                TOOLS.main(["--config", str(config), "presentmon", "--pid", "42", "--output", str(output)])
            self.assertEqual(output.read_text(), "CSV capture")
            self.assertTrue(Path(str(output) + ".capture.json").exists())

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
        # A detached inheritor models a tool whose child keeps stdout open. The
        # owned PID is always reaped/awaited, including after assertion failures.
        import os
        import signal
        import time
        pid_file = self.root / "descendant.pid"
        code = ("import subprocess,sys,pathlib; child=subprocess.Popen([sys.executable,'-c','import time; time.sleep(30)']); "
                f"pathlib.Path({str(pid_file)!r}).write_text(str(child.pid)); print('parent ended')")
        log = self.root / "inherited.log"
        try:
            result = TOOLS.run_external([sys.executable, "-c", code], log, 10)
            self.assertEqual(result["exit_code"], 0)
            self.assertTrue(result["log_incomplete"])
            self.assertEqual({thread.ident for thread in threading.enumerate()}, before)
            log.rename(self.root / "closed.log")
        finally:
            if pid_file.exists():
                pid = int(pid_file.read_text())
                if os.name == "nt":
                    import ctypes
                    from ctypes import wintypes
                    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
                    kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
                    kernel.OpenProcess.restype = wintypes.HANDLE
                    kernel.TerminateProcess.argtypes = (wintypes.HANDLE, wintypes.UINT)
                    kernel.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
                    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
                    handle = kernel.OpenProcess(0x00100001, False, pid)
                    if handle:
                        try:
                            kernel.TerminateProcess(handle, 1)
                            self.assertEqual(kernel.WaitForSingleObject(handle, 5000), 0)
                        finally:
                            kernel.CloseHandle(handle)
                else:
                    try:
                        os.kill(pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
                    # The descendant is reparented to the system reaper; await
                    # exit (a zombie has exited even if its parent has not reaped).
                    for _ in range(100):
                        status = Path(f"/proc/{pid}/stat")
                        if not status.exists() or status.read_text().split(") ", 1)[1].startswith("Z"):
                            break
                        time.sleep(.01)
                    else:
                        self.fail("Owned detached descendant did not terminate")

    def test_planning_is_interleaved_and_does_not_execute(self):
        config = {"schema_version": 1, "workloads": [{"name": "cornell", "arguments": ["--open", "{repo}/Cornell.tlevel"]}]}
        result = RUNNER.workload_plan(config, {"before": self.root / "absent-before.exe", "after": self.root / "absent-after.exe"},
                                      self.root, self.root / "uncreated", 2)
        self.assertEqual([run["variant"] for run in result], ["before", "after", "after", "before"])
        self.assertFalse((self.root / "uncreated").exists())
        self.assertIn("--diagnostics-session", result[0]["command"])

    def test_malformed_workload_json_is_an_input_error(self):
        workload = {"name": "cornell", "arguments": ["--open", "{lab}/Cornell.tlevel"]}
        configs = [None, [], "invalid", 7, {}, {"schema_version": True, "workloads": [workload]}]
        entries = [None, [], "invalid", 7, {}, {"name": "cornell"}]
        for field, value in (("warmup_scene_frames", {}), ("warmup_scene_frames", 1.5),
                             ("timeout_seconds", []), ("timeout_seconds", True),
                             ("require_linear_output", "false"), ("quality_policy", None)):
            entries.append({**workload, field: value})
        configs.extend({"schema_version": 1, "workloads": [entry]} for entry in entries)
        for config in configs:
            with self.subTest(config=config), self.assertRaises(ValueError):
                RUNNER.workload_plan(config, {"before": self.root / "absent.exe"}, self.root, self.root / "out", 1)
        self.assertFalse((self.root / "out").exists())

    def test_malformed_workload_cli_does_not_print_a_traceback(self):
        config = self.root / "workloads.json"
        TOOLS.write_new(config, {"schema_version": 1, "workloads": [None]})
        log = self.root / "cli.log"
        result = TOOLS.run_external([sys.executable, str(RUNNER_SPEC.origin), "plan", "--workloads", str(config),
                                     "--before", str(self.root / "absent.exe"), "--output", str(self.root / "out")], log, 10)
        self.assertEqual(result["exit_code"], 1)
        self.assertIn("Regression runner: Each workload must be an object", log.read_text())
        self.assertNotIn("Traceback", log.read_text())
        self.assertFalse((self.root / "out").exists())

    def test_workload_output_override_rejected(self):
        config = {"schema_version": 1, "workloads": [{"name": "cornell", "arguments": ["--capture-dir", "shared"]}]}
        with self.assertRaisesRegex(ValueError, "owns capture"):
            RUNNER.workload_plan(config, {"before": self.root / "absent.exe"}, self.root, self.root / "out", 1)

    def test_workload_context_override_rejected_during_planning(self):
        config = {"schema_version": 1, "workloads": [{"name": "cornell", "arguments": ["--diagnostics-context", "phase=other"]}]}
        with self.assertRaisesRegex(ValueError, "diagnostics context"):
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
        counters = {"contention_drops": 0, "event_queue_overflows": 0, "frame_queue_overflows": 0}
        TOOLS.write_new(path, {"format": "tajs.diagnostics.session", "version": 1, "frames": frames,
                              "complete": True, "truncated": False, "dropped_events": 0, "dropped_frames": 0,
                              "statistics_begin": counters, "statistics_end": counters,
                              "manifest": {"metadata": {"pending_event_reservations": "0", "pending_frame_reservations": "0"}}})
        return path

    def test_scene_series_excludes_host_and_unavailable_values(self):
        result = RUNNER.summarize_session(self.session_fixture([0, 2, 8]), warmup=1)
        self.assertEqual(result["scene_gpu_ms"], [2, 8])
        self.assertEqual(result["scene_frame_ids"], [2, 3])
        self.assertEqual(result["median_scene_gpu_ms"], 2)
        self.assertFalse(result["tail_statistics_reported"])

    def test_scene_summary_rejects_mixed_render_identity_coverage(self):
        path = self.session_fixture([1, 2])
        session = TOOLS.read_json(path)
        session["frames"][0]["render_settings_identity"] = 70
        path.write_text(json.dumps(session), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "legacy and explicit"):
            RUNNER.summarize_session(path, warmup=0)
        session["frames"][1]["render_settings_identity"] = 70
        path.write_text(json.dumps(session), encoding="utf-8")
        self.assertEqual(RUNNER.summarize_session(path, warmup=0)["render_settings_identity_mode"], "explicit")

    def test_invalid_scene_duration_is_not_a_measurement(self):
        with self.assertRaisesRegex(ValueError, "Invalid scene GPU"):
            RUNNER.summarize_session(self.session_fixture([True]), warmup=0)
        (self.root / "session.json").unlink()
        path = self.session_fixture([1])
        path.write_text(path.read_text().replace('"gpu_elapsed_ms": 1', '"gpu_elapsed_ms": 1e999'))
        with self.assertRaisesRegex(ValueError, "Invalid scene GPU"):
            RUNNER.summarize_session(path, warmup=0)

    def test_lossy_or_failed_native_sessions_are_not_completed_runs(self):
        path = self.session_fixture([1, 2])
        valid = TOOLS.read_json(path)
        for field, value in (("complete", False), ("truncated", True), ("dropped_events", 1), ("dropped_frames", 1)):
            changed = {**valid, field: value}
            path.write_text(json.dumps(changed), encoding="utf-8")
            with self.assertRaises(ValueError):
                RUNNER.summarize_session(path, warmup=0)
        changed = json.loads(json.dumps(valid))
        changed["statistics_end"]["event_queue_overflows"] = 1
        path.write_text(json.dumps(changed), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "lost records"):
            RUNNER.summarize_session(path, warmup=0)
        changed = json.loads(json.dumps(valid))
        changed["frames"][0]["gpu_status"] = 7
        path.write_text(json.dumps(changed), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "failed"):
            RUNNER.summarize_session(path, warmup=0)
        path.write_text(json.dumps(valid), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "no valid GPU"):
            RUNNER.summarize_session(path, warmup=2)


if __name__ == "__main__":
    unittest.main()
