"""Measure WM_NULL and content grid wheel dispatch during editor import.

Run with TajsEngine.exe --artifacts <new directory> for a tiny control. Add --node
<pinned GLB> for a heavy model, --batch 123 to put it at file 82 of a mixed batch.
Use --bulk --batch 32 --edit to move the active camera, undo, redo and save
while the import progress window is visible.
"""

import argparse
import csv
import ctypes
from ctypes import wintypes
from dataclasses import dataclass, field
import filecmp
import hashlib
import json
import os
import project_catalog as fixture_io
from pathlib import Path
import struct
import subprocess
import time
import uuid

from native_editor import user32, windows, window_pid, window_text


# KhronosGroup/glTF-Sample-Assets c864b5328b84efb25576b11e54a06da4fdb28430
# Models/NodePerformanceTest/glTF-Binary/NodePerformanceTest.glb
NODE_SHA256 = "81eec3b14b8ed25068448ffdc824528d03f1e844b20e017f5c3aab3f076b1fb8"


user32.IsWindowEnabled.argtypes = (wintypes.HWND,)
user32.ClientToScreen.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.POINT))
user32.GetDpiForWindow.argtypes = (wintypes.HWND,)


def engine_path(value):
    # The caller selects a trusted local build. Use a canonical executable and
    # argument vectors throughout, never a command string or a batch script.
    try:
        path = Path(value).resolve(strict=True)
    except OSError as error:
        raise argparse.ArgumentTypeError(str(error)) from error
    if path.drive.startswith("\\") or path.name.casefold() != "tajsengine.exe" or not path.is_file():
        raise argparse.ArgumentTypeError("Expected a local TajsEngine.exe")
    return path


def send_probe(pid, handle, message=0, wparam=0, lparam=None):
    if window_pid(handle) != pid:
        raise RuntimeError("The disposable editor window closed")
    result = ctypes.c_size_t()
    start = time.perf_counter()
    if not user32.SendMessageTimeoutW(handle, message, wparam, lparam, 0, 60000, ctypes.byref(result)):
        raise RuntimeError(f"Message {message:#x} failed after {time.perf_counter() - start:.1f}s")
    return (time.perf_counter() - start) * 1000


def wheel_position(handle, bounds):
    x, y, width, height = bounds
    scale = user32.GetDpiForWindow(handle) / 96
    point = wintypes.POINT(round((x + width / 2) * scale), round((y + height / 2) * scale))
    if not user32.ClientToScreen(handle, ctypes.byref(point)):
        raise ctypes.WinError()
    return (point.x & 0xffff) | ((point.y & 0xffff) << 16)


def progress_window(pid):
    # Only address the native progress dialog belonging to the disposable editor.
    for dialog in windows(pid, "#32770"):
        if window_text(dialog) == "Importing assets":
            return dialog
    return None


def seed_catalog(exe, project, env):
    # Recreate the #297 benchmark with its triangle, 120 folders and 12k materials.
    triangle = project.parent.parent / "Triangle.obj"
    triangle.write_text("o Triangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="ascii")
    subprocess.run([exe, "--project", project, "--import-asset", triangle], env=env, shell=False, check=True, timeout=60)
    content = project.parent / "Content"
    content.mkdir(exist_ok=True)
    for index in range(120):
        (content / f"Folder{index:03}").mkdir()
    subprocess.run([exe, "--storage", "seed", project, "12000"], env=env, check=True, timeout=120)


def bulk_model(root):
    model = root / "Bulk.obj"
    header = "mtllib Bulk.mtl\no Imported\nv 0 0 0\nv 1 0 0\nv 0 1 0\n"
    model.write_text(header + "".join(f"usemtl Paint{i}\nf 1 2 3\n" for i in range(512)), encoding="ascii")
    model.with_suffix(".mtl").write_text(
        "".join(f"newmtl Paint{i}\nKd 0.1 0.5 {i / 512:.5f}\n" for i in range(512)), encoding="ascii")
    return model


def verify_source(project_dir, source, path, mode):
    assert source["original_path"] == path.as_posix() and source["options"]["source_mode"] == mode, path
    if mode == "standalone":
        assert source["path"] == path.as_posix(), path
        return
    group = str(uuid.UUID(source["group"]))
    fingerprint = bytes.fromhex(source["fingerprint"]).hex()
    relative = Path("Sources", "Imports", group, fingerprint, path.name)
    assert len(fingerprint) == 64 and source["path"] == relative.as_posix(), path
    stored = (project_dir / relative).resolve(strict=True)
    if not stored.is_relative_to(project_dir / "Sources" / "Imports"):
        raise ValueError(f"Managed source outside project: {stored}")
    assert filecmp.cmp(stored, path, shallow=False), stored


def verify_reopen(exe, project, paths, env, mode):
    listing = project.parent.parent / "reopen.tsv"
    with listing.open("wb") as out:
        subprocess.run([exe, "--project", project, "--list-assets"], env=env, shell=False, stdout=out, timeout=300, check=True)
    with listing.open(encoding="utf-8") as file:
        # A model's tab-separated dependency list can exceed the CSV parser's field limit.
        catalog = {}
        for line in file:
            identity, _, name, revision, _ = line.split("\t", 4)
            catalog[identity] = (name, revision)
    for path in paths:
        folder = project.parent / "Content" / path.stem
        if path.name == "Broken.obj":
            assert not any(fixture_io.paths(folder)), folder
            continue
        scene = path.suffix != ".tga"
        file = folder / (path.stem + ".tscene") if scene else folder / "Textures" / (path.stem + ".tasset")
        record = json.loads(fixture_io.read(file, exe))
        source = record["source"]
        verify_source(project.parent, source, path, mode)
        assert catalog[record["id"]] == (record["name"], str(record["revision"])), file
        if path.name == "Bulk.obj":
            assert len(list(fixture_io.paths(folder / "Materials", "*.tasset"))) == 512


def prepare_workload(args, root, project, env):
    subprocess.run([args.exe, "--project", project, "--init-project", "Import"], env=env, shell=False, check=True, timeout=60)
    # Live rendering can wrap the default 8K event history while the initial
    # diagnostics manifest is being prepared on a busy machine.
    descriptor = json.loads(fixture_io.read(project))
    descriptor["diagnostics_settings"].update(event_capacity=65536, frame_capacity=8192)
    if args.batch > 32:
        # Keep room for late save groups without exceeding the session
        # exporter's byte budget on the documented paced workload.
        descriptor["diagnostics_settings"]["capture_event_limit"] = 350000
    fixture_io.set_descriptor(project, descriptor)
    paths = []
    for i in range(args.batch):
        source = root / f"Sample{i:03}.tga"
        # Tiny RGB textures isolate the per-file fixed costs from the heavy model.
        header = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, 2, 2, 24, 0x20)
        source.write_bytes(header + bytes((i % 256, 91, 47)) * 4)
        paths.append(source)
    if args.bulk:
        seed_catalog(args.exe, project, env)
        paths[0] = bulk_model(root)
    if args.node:
        with args.node.open("rb") as model:
            assert hashlib.file_digest(model, "sha256").hexdigest() == NODE_SHA256, "Expected pinned Khronos GLB"
        paths[0 if args.cancel else min(len(paths) - 1, 81)] = args.node
    if args.batch > 2:
        paths[1] = root / "Broken.obj"
        paths[1].write_text("mtllib Unavailable.mtl\nv 0 0 0\n", encoding="utf-8")
        summary = f"Imported {args.batch - 1} of {args.batch} files · 1 failed · Broken.obj"
    elif args.batch == 2:
        summary = "Imported 2 of 2 files"
    else:
        summary = "Imported " + paths[0].name
    return paths, summary


def write_script(args, root, paths, summary, mode):
    start, stop = root / "start", root / "stop"
    steps = ["perform\tcommand.126\tactivate", "snapshot\tgrid", "drop-file\tcontent.entries\t" + "\t".join(map(str, paths)),
             "wait-for\tmodal.title\tlabel\tImport assets", f"perform\timport.mode.{mode}\tactivate",
             f"wait-file\t{start}", "perform\tmodal.save\tactivate"]
    if len(paths) == 1 and paths[0].suffix.lower() in (".gltf", ".glb"):
        steps += ["wait-for\timport.review.accept\tenabled\ttrue\t600000", "perform\timport.review.accept\tactivate"]
    if args.cancel:
        summary = "Imported "
    if args.edit:
        steps += ["wait-state\timport_pending\teq\t1", "perform\toutliner.entity.1\tactivate",
                  "remember\tinitial_frames\tscene_frames", "perform\tdetails.field.1\tset-value\t2",
                  "assert\tdocument.tab.1\tlabel\tMain *", "perform\tcommand.109\tactivate",
                  "assert\tdocument.tab.1\tlabel\tMain", "perform\tcommand.110\tactivate",
                  "assert\tdocument.tab.1\tlabel\tMain *", "wait-state\tscene_frames\tgt\t$initial_frames",
                  "snapshot\tedited", "perform\tstatus.save\tactivate", "perform\tcommand.101.menu\tactivate"]
    steps += [f"wait-for\tstatus.message\tlabel-prefix\t{summary}\t600000", "snapshot\tfinished", f"wait-file\t{stop}"]
    script = root / "import.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    return script


def read_events(stream):
    # Hold a partial JSON line until the editor finishes writing it.
    pending = b""
    while True:
        lines = (pending + stream.read()).split(b"\n")
        pending = lines.pop()
        yield [json.loads(line) for line in lines if line.startswith(b'{"op":')]


@dataclass
class Probe:
    pid: int
    root: Path
    cancel: bool
    before: float = 0
    handle: int = 0
    position: int = 0
    active: bool = False
    next_check: float = 0
    next_wheel: float = 0
    progress_ms: float | None = None
    edit_start_ms: float = 0
    edit_ms: float | None = None
    status: str | None = None
    samples: list = field(default_factory=list)
    wheels: list = field(default_factory=list)

    def elapsed(self):
        return (time.perf_counter() - self.before) * 1000

    def observe(self, event):
        if event.get("label") == "grid":
            self.handle = event["window_handle"]
            grid = next(node for node in event["nodes"] if node["id"] == "content.entries")
            self.position = wheel_position(self.handle, grid["bounds"])
        elif event.get("id", "").startswith("import.mode."):
            send_probe(self.pid, self.handle)
            self.before = time.perf_counter()
            (self.root / "start").touch()
        elif event.get("id") == "modal.save":
            self.active = True
            self.edit_start_ms = self.elapsed()
        elif event.get("label") == "edited":
            assert event["diagnostics"]["import_pending"], "The editor did not present the edit during import"
            self.edit_ms = self.elapsed() - self.edit_start_ms
        elif event.get("label") == "finished":
            self.status = next(node["label"] for node in event["nodes"] if node["id"] == "status.message")

    def check_progress(self):
        self.next_check = time.perf_counter() + .05
        dialog = progress_window(self.pid)
        if not dialog:
            return
        self.progress_ms = self.elapsed()
        if self.cancel and not user32.PostMessageW(dialog, 0x0111, 2, 0):  # WM_COMMAND / IDCANCEL
            raise ctypes.WinError()

    def sample(self):
        now = time.perf_counter()
        if self.progress_ms is None and now >= self.next_check:
            self.check_progress()
        enabled = bool(user32.IsWindowEnabled(self.handle))
        # Never inject global input or bypass the editor's disabled state.
        # Alternate wheel direction on the grid, away from scene authoring.
        if self.active and enabled and (now >= self.next_wheel or self.status):
            delta = 120 if len(self.wheels) % 2 else -120
            latency = send_probe(self.pid, self.handle, 0x020A, (delta & 0xffff) << 16, self.position)
            self.wheels.append((self.elapsed(), latency))
            self.next_wheel = now + .025
        latency = send_probe(self.pid, self.handle)
        self.samples.append((self.elapsed(), latency, enabled))


def monitor(editor, events, probe, interval_ms):
    deadline = time.monotonic() + 660
    for updates in read_events(events):
        if time.monotonic() >= deadline:
            raise TimeoutError("Timed out measuring import")
        for event in updates:
            probe.observe(event)
        if probe.before:
            probe.sample()
        if probe.status:
            (probe.root / "stop").touch()
            return editor.wait(timeout=90)
        if editor.poll() is not None:
            return editor.returncode
        # The heartbeat cadence is part of the measurement. Windows process
        # waits can round 5 ms up to a full system tick (about 16 ms).
        time.sleep(interval_ms / 1000)


def measure(args, root, project, env, paths, summary, mode):
    script = write_script(args, root, paths, summary, mode)
    log = root / "import.jsonl"
    command = [args.exe, "--open", project, "--ui-script", script, "--diagnostics-session", root / "diag"]
    with log.open("wb") as output, log.open("rb") as events, subprocess.Popen(
            command, env=env, shell=False, stdout=output, stderr=subprocess.STDOUT) as editor:
        probe = Probe(editor.pid, root, args.cancel)
        try:
            if monitor(editor, events, probe, args.interval_ms) or not probe.status:
                raise RuntimeError(log.read_text(encoding="utf-8", errors="replace")[-450:])
        finally:
            if editor.poll() is None:
                editor.kill()
    return probe


def max_gap(samples):
    times = [0] + [sample[0] for sample in samples]
    return max(b - a for a, b in zip(times, times[1:]))


def write_report(root, args, mode, probe):
    with (root / "heartbeat.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["end_ms", "round_trip_ms", "window_enabled"])
        writer.writerows(probe.samples)
    with (root / "wheel.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["end_ms", "dispatch_ms"])
        writer.writerows(probe.wheels)
    assert probe.wheels, "No wheel event dispatched while enabled"
    disabled = sum(b[0] - a[0] for a, b in zip(probe.samples, probe.samples[1:]) if not a[2])
    timings = {}
    threads = {}
    with (root / "diag" / "events.csv").open(encoding="utf-8") as events:
        for event in csv.DictReader(events):
            if event["status"] == "valid" and event["elapsed_ms"] and (
                    "import" in event["label"].lower() or event["label"] in {
                        "Project refresh_for_write", "Project stage", "Project validate_scenes",
                        "Project encode", "Project publish", "Project write"}):
                timings.setdefault(event["label"], []).append(float(event["elapsed_ms"]))
                threads.setdefault(event["label"], set()).add(int(event["thread"]))
    report = {"status": probe.status, "mode": mode, "files": args.batch, "frame_limit": args.frame_limit,
              "interval_ms": args.interval_ms,
              "model": "Bulk.obj" if args.bulk else args.node.name if args.node else None,
              "progress_ms": probe.progress_ms, "edit_undo_redo_ms": probe.edit_ms,
              "samples": len(probe.samples), "elapsed_ms": probe.samples[-1][0],
              "disabled_ms": disabled, "wheel_samples": len(probe.wheels),
              "max_wheel_dispatch_ms": max(ms for _, ms in probe.wheels),
              "max_wheel_gap_ms": max_gap(probe.wheels),
              "max_round_trip_ms": max(ms for _, ms, _ in probe.samples),
              "max_gap_ms": max_gap(probe.samples),
              "stage_threads": {name: sorted(ids) for name, ids in threads.items()},
              "stages_ms": {name: {"count": len(v), "max": max(v), "total": sum(v)} for name, v in timings.items()}}
    print(json.dumps(report, indent=2))
    (root / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    return report


def verify_stages(report, processed):
    # The editor groups up to four reads per writer transaction. The invalid
    # OBJ reaches apply but must never contribute a committed document.
    groups = (processed + 3) // 4
    expected = {"Import read": processed, "Import apply": processed,
                "Import commit": processed - int(report["files"] > 2),
                "Import save": groups + int(report["edit_undo_redo_ms"] is not None),
                "Import handoff": groups, "Import refresh": groups}
    actual = {name: data["count"] for name, data in report["stages_ms"].items() if name in expected}
    assert expected == actual, (expected, actual)
    threads = report["stage_threads"]
    owner = threads["Import handoff"]
    assert len(owner) == 1 and owner == threads["Import refresh"], threads
    for stage in ("Import read", "Import apply", "Import commit", "Import save", "Import rebase"):
        assert owner[0] not in threads.get(stage, []), (stage, threads)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=engine_path, help="Trusted local TajsEngine.exe build")
    parser.add_argument("--artifacts", required=True, type=Path)
    workload = parser.add_mutually_exclusive_group()
    workload.add_argument("--bulk", action="store_true", help="512-material OBJ in a populated catalog")
    workload.add_argument("--node", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--batch", type=int, default=1)
    parser.add_argument("--cancel", action="store_true", help="Cancel a heavy batch after the current group")
    parser.add_argument("--edit", action="store_true", help="Edit, undo, redo and save during the bulk import")
    parser.add_argument("--reference", action="store_true")
    parser.add_argument("--interval-ms", type=int, default=5, choices=range(1, 101), metavar="MS",
                        help="Delay between WM_NULL probes (default 5 ms, up to 100 ms)")
    parser.add_argument("--frame-limit", type=int, default=0, choices=range(1001), metavar="FPS",
                        help="Set the disposable editor presentation limit (0 is unlimited)")
    parser.add_argument("--max-gap-ms", type=float, default=1000)
    parser.add_argument("--max-elapsed-ms", type=float, help="Optional end-to-end import time budget")
    args = parser.parse_args()
    if args.batch < 1:
        parser.error("--batch must be positive")
    if args.cancel and (args.batch < 8 or not (args.bulk or args.node)):
        parser.error("--cancel requires --bulk or --node and a batch of at least 8")
    if args.edit and (not args.bulk or args.cancel):
        parser.error("--edit requires --bulk without --cancel")
    root = args.artifacts.resolve()
    root.mkdir(parents=True)
    env = dict(os.environ, LOCALAPPDATA=str(root / "profile"))
    if args.frame_limit:
        settings = root / "profile" / "Programs" / "TajemnikTV" / "TajsEngine" / "settings.ini"
        settings.parent.mkdir(parents=True, exist_ok=True)
        settings.write_text(f"frame_limit={args.frame_limit}\n", encoding="utf-8")
    project = root / "Project" / "Heartbeat.tproject"
    paths, summary = prepare_workload(args, root, project, env)
    mode = "reference" if args.reference else "managed"
    probe = measure(args, root, project, env, paths, summary, mode)
    report = write_report(root, args, mode, probe)
    status = probe.status
    if args.cancel:
        assert probe.progress_ms is not None and " · Canceled · 1 failed · Broken.obj" in status, status
        processed = int(status.split()[1]) + 1
        assert 1 < processed < len(paths), status
        for path in paths[processed:]:
            assert not any(fixture_io.paths(project.parent / "Content" / path.stem)), path
        paths = paths[:processed]
    verify_reopen(args.exe, project, paths, env, "standalone" if args.reference else "managed")
    if args.edit:
        assert probe.edit_ms is not None
        scene = project.parent / "Content" / "Scenes" / "Main.tscene"
        entities = json.loads(fixture_io.read(scene, args.exe))["payload"]["graph"]["entities"]
        camera = next(entity for entity in entities if entity["id"] == 1)
        assert camera["position"][0] == 2, camera
    assert report["disabled_ms"] == 0, "Import disabled the editor"
    verify_stages(report, len(paths))
    if args.max_elapsed_ms is not None:
        assert report["elapsed_ms"] <= args.max_elapsed_ms, "Import time exceeded budget"
    assert report["max_wheel_dispatch_ms"] <= args.max_gap_ms, "Wheel dispatch exceeded budget"
    assert report["max_gap_ms"] <= args.max_gap_ms, "UI message gap exceeded budget"


if __name__ == "__main__":
    main()
