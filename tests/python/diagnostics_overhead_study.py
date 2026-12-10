"""CPU-only contracts for analysis of existing instrumentation-cost runs."""

import copy
from contextlib import redirect_stderr
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "profiling"))
import cpu_observer_study
from diagnostics_tools import sha256
from overhead_study import CONDITIONS, project_identities, summarize


def fixture(root, repetitions=1):
    executable = root / "engine.exe"
    executable.write_bytes(b"not executable; fixture identity only")
    report = {"schema_version": 1, "exe": str(executable), "exe_sha256": sha256(executable), "runs": []}
    for condition, override in CONDITIONS.items():
        project = root / "projects" / condition
        project.mkdir(parents=True)
        policy = {"enabled": True, "cpu_scopes": True, "sparse_events": True, "observer_cost": True,
                  "gpu_markers": True, "gpu_timestamps": True, "ray_counters": False}
        if override:
            policy[override[0]] = override[1]
        (project / "test.tproject").write_text(json.dumps({"render_settings": {"bounces": 3}, "diagnostics_settings": policy}))
        (project / "scene.tlevel").write_bytes(b"identical scene")
        native_hash, _ = project_identities(project)
        for repetition in range(repetitions):
            destination = root / f"{repetition}-{condition}"
            destination.mkdir()
            pfm = destination / "image.pfm"
            pfm.write_bytes(b"identical exact linear image fixture")
            counters = {"contention_drops": 0, "event_queue_overflows": 0, "frame_queue_overflows": 0}
            frames = [{"kind": 1, "status": 0, "gpu_status": 2 if condition == "timestamps_off" else 0,
                       "sequence": index + 1, "sample_begin": index, "sample_end": index + 1,
                       "generated": False, "reused_image": False, "host_id": 0, "view_id": 0, "renderer_id": 1,
                       "settings_revision": 2, "scene_revision": 3, "camera_revision": 4, "width": 320, "height": 240,
                       "label": "Scene.opaque_vacuum" + (".instrumented" if condition == "ray_counters" else ""),
                       "cpu_elapsed_ms": .01 + .01 * index, "gpu_elapsed_ms": 0 if condition == "timestamps_off" else 10}
                      for index in range(3)]
            manifest = {"metadata": {"pending_event_reservations": "0", "pending_frame_reservations": "0",
                                     "project_directory": str(project), "project_sha256": native_hash,
                                     "executable_sha256": report["exe_sha256"], "shader_sha256": "fixture shader hash",
                                     "device": "fixture device", "driver": "fixture driver"},
                        "instrumentation": {"tracy_connected_at_start": "false", "tracy_connection_changed": "false",
                                            "diagnostics_settings": json.dumps(policy)},
                        "workload": {key: "fixture " + key for key in ("camera", "settings", "effective_settings", "extent", "integrator")}}
            session = {"format": "tajs.diagnostics.session", "version": 1, "clock_frequency": 1000000,
                       "trigger": 100, "end": 100000, "complete": True, "truncated": False,
                       "dropped_events": 0, "dropped_frames": 0, "statistics_begin": counters.copy(), "statistics_end": counters.copy(),
                       "manifest": manifest, "frames": frames, "events": []}
            path = destination / "session.json"
            path.write_text(json.dumps(session))
            report["runs"].append({"case": condition, "repeat": repetition, "directory": str(destination), "session": str(path),
                                   "pfm": str(pfm), "pfm_sha256": sha256(pfm), "engine_exit": 0, "process_wall_seconds": 1.5})
    return report


def update_session(run, change):
    path = Path(run["session"])
    value = json.loads(path.read_text())
    change(value)
    path.write_text(json.dumps(value))


class OverheadStudyTest(unittest.TestCase):
    def test_exact_images_and_absent_gpu_time_are_distinct(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            result = summarize(report, warmup=1, samples=3)
            self.assertTrue(result["passed"])
            self.assertFalse(result["normal_regression_comparable"])
            timestamps = next(run for run in result["runs"] if run["condition"] == "timestamps_off")
            self.assertIsNone(timestamps["gpu_pass_median_ms"])
            self.assertEqual(timestamps["gpu_pass_ms"], [])
            self.assertEqual(timestamps["cpu_record_median_ms"], .02)
            self.assertIsNone(timestamps["pipeline_creation_wall_ms"])
            delta = next(row for row in result["paired_observations"] if row["condition"] == "timestamps_off")
            self.assertIsNone(delta["gpu_pass_median_ms_delta"])

    def test_explicit_content_identity_must_be_stable_within_each_run(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            for run in report["runs"]:
                identity = 71 if run["case"] == "ray_counters" else 70
                def record_identity(session, value=identity):
                    for frame in session["frames"]:
                        frame["render_settings_identity"] = value
                update_session(run, record_identity)
            result = summarize(report, 1, 3)
            self.assertTrue(result["passed"])
            self.assertTrue(all(run["render_settings_identity_mode"] == "explicit" for run in result["runs"]))
            update_session(report["runs"][0], lambda session: session["frames"][-1].update(render_settings_identity=72))
            with self.assertRaisesRegex(ValueError, "static rendering population"):
                summarize(report, 1, 3)

    def test_legacy_and_explicit_identity_cannot_mix_in_a_study(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            def record_identity(session):
                for frame in session["frames"]:
                    frame["render_settings_identity"] = 70
            update_session(report["runs"][0], record_identity)
            with self.assertRaisesRegex(ValueError, "identity_mode"):
                summarize(report, 1, 3)
            update_session(report["runs"][0], lambda session: session["frames"][-1].pop("render_settings_identity"))
            with self.assertRaisesRegex(ValueError, "legacy and explicit"):
                summarize(report, 1, 3)

    def test_changed_image_and_changed_project_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            image = Path(report["runs"][1]["pfm"])
            image.write_bytes(b"different pixels")
            with self.assertRaisesRegex(ValueError, "PFM changed"):
                summarize(report, 1, 3)
            del report["runs"][1]["pfm_sha256"]
            with self.assertRaisesRegex(ValueError, "PFM differs"):
                summarize(report, 1, 3)
            image.write_bytes(b"identical exact linear image fixture")
            (Path(directory) / "projects" / "markers_off" / "scene.tlevel").write_bytes(b"changed material")
            with self.assertRaisesRegex(ValueError, "Project content changed"):
                summarize(report, 1, 3)

    def test_only_declared_policy_difference_is_allowed(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory), repetitions=2)
            def change_policy(session):
                policy = json.loads(session["manifest"]["instrumentation"]["diagnostics_settings"])
                policy["observer_cost"] = False
                session["manifest"]["instrumentation"]["diagnostics_settings"] = json.dumps(policy)
            update_session(report["runs"][2], change_policy)
            with self.assertRaisesRegex(ValueError, "Unexpected diagnostics policy"):
                summarize(report, 1, 3)

    def test_control_policy_cannot_drift_between_repetitions(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory), repetitions=2)
            def change_policy(session):
                policy = json.loads(session["manifest"]["instrumentation"]["diagnostics_settings"])
                policy["process_memory"] = False
                session["manifest"]["instrumentation"]["diagnostics_settings"] = json.dumps(policy)
            for run in report["runs"]:
                if run["repeat"] == 1:
                    update_session(run, change_policy)
            with self.assertRaisesRegex(ValueError, "changed between repetitions"):
                summarize(report, 1, 3)

    def test_failed_or_reconnected_run_is_not_qualified(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            bad = copy.deepcopy(report)
            bad["runs"][0]["engine_exit"] = 1
            with self.assertRaisesRegex(ValueError, "process failed"):
                summarize(bad, 1, 3)
            update_session(report["runs"][0], lambda session: session["manifest"]["instrumentation"].update(tracy_connection_changed="true"))
            with self.assertRaisesRegex(ValueError, "Tracy"):
                summarize(report, 1, 3)

    def test_native_digest_uses_case_sensitive_component_order(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "A").mkdir()
            names = ["A/scene.tlevel", "A.tasset", "a.tbulk", "z.tproject"]
            for name in names:
                (root / name).write_bytes(b"{}")
            expected = hashlib.sha256()
            for name in names:
                encoded = name.encode()
                expected.update(str(len(encoded)).encode() + b":" + encoded + b":" + hashlib.sha256(b"{}").hexdigest().encode() + b"\n")
            before, normalized = project_identities(root)
            self.assertEqual(before, expected.hexdigest())
            (root / "z.tproject").write_text('{"diagnostics_settings":{"gpu_markers":false}}')
            after, same_normalized = project_identities(root)
            self.assertNotEqual(before, after)
            self.assertEqual(normalized, same_normalized)

    def test_strict_identity_rejects_rebuilt_binary(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            Path(report["exe"]).write_bytes(b"new build")
            with self.assertRaisesRegex(ValueError, "executable changed"):
                summarize(report, 1, 3)

    def test_recorded_identity_discloses_rebuilt_and_missing_artifact(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            executable = Path(report["exe"])
            executable.write_bytes(b"new build")
            result = summarize(report, 1, 3, recorded_executable_identity=True)
            identity = result["executable_identity"]
            self.assertEqual(identity["validation_mode"], "recorded_identity")
            self.assertEqual(identity["current_path_status"], "differs")
            self.assertEqual(identity["recorded_sha256"], report["exe_sha256"])
            self.assertEqual(identity["current_path_sha256"], sha256(executable))
            self.assertFalse(identity["historical_binary_verified"])
            self.assertFalse(result["normal_regression_comparable"])
            executable.unlink()
            result = summarize(report, 1, 3, recorded_executable_identity=True)
            self.assertEqual(result["executable_identity"]["current_path_status"], "missing")
            self.assertFalse(result["executable_identity"]["historical_binary_verified"])
            with self.assertRaises(FileNotFoundError):
                summarize(report, 1, 3)

    def test_recorded_identity_still_requires_runner_session_consensus(self):
        with tempfile.TemporaryDirectory() as directory:
            report = fixture(Path(directory))
            Path(report["exe"]).write_bytes(b"new build")
            update_session(report["runs"][0], lambda session: session["manifest"]["metadata"].update(executable_sha256="f" * 64))
            with self.assertRaisesRegex(ValueError, "does not match the study runner"):
                summarize(report, 1, 3, recorded_executable_identity=True)
            del report["exe_sha256"]
            with self.assertRaisesRegex(ValueError, "must record"):
                summarize(report, 1, 3, recorded_executable_identity=True)


class CpuObserverStudyTest(unittest.TestCase):
    def test_unbalanced_trial_count_is_rejected(self):
        argv = ["study", "--exe", "engine.exe", "--tracy-capture", "capture.exe", "--out", "study-output", "--trials", "7"]
        with patch.object(sys, "argv", argv), redirect_stderr(io.StringIO()) as stderr:
            with self.assertRaises(SystemExit) as ex:
                cpu_observer_study.main()
        self.assertEqual(ex.exception.code, 2)
        self.assertIn("multiple of 6", stderr.getvalue())

    def test_trace_file_and_client_exit_are_distinct(self):
        for exit_code, trace_saved, expected in ((7, True, "exited with status 7"), (0, False, "No Tracy capture")):
            with self.subTest(exit=exit_code, trace=trace_saved), tempfile.TemporaryDirectory() as directory:
                dest = Path(directory)
                if trace_saved:
                    (dest / "01-tracy.tracy").write_bytes(b"partial trace")
                with patch.object(cpu_observer_study.subprocess, "Popen") as popen, \
                     patch.object(cpu_observer_study.subprocess, "run") as process:
                    popen.return_value.wait.return_value = exit_code
                    popen.return_value.poll.return_value = exit_code
                    process.return_value.stdout = json.dumps({
                        "mode": "tracy", "workload": "cpu_scope_pair",
                        "tracy_connected": True, "native_collection": "synchronous",
                    })
                    process.return_value.stderr = ""
                    with self.assertRaisesRegex(RuntimeError, expected):
                        cpu_observer_study.run("engine.exe", "capture.exe", dest, 1, "tracy", "cpu_scope_pair")


if __name__ == "__main__":
    unittest.main()
