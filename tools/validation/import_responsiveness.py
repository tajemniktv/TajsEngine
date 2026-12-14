"""Measure Windows message service from import confirmation through the final status.

Run with TajsEngine.exe --artifacts <new directory> for a tiny control. Add --node
<pinned GLB> for a heavy model, --batch 123 to put it at file 82 of a mixed batch.
"""

import argparse
import csv
import ctypes
import filecmp
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import time
import uuid

from native_editor import user32, windows, window_text


# KhronosGroup/glTF-Sample-Assets c864b5328b84efb25576b11e54a06da4fdb28430
# Models/NodePerformanceTest/glTF-Binary/NodePerformanceTest.glb
NODE_SHA256 = "81eec3b14b8ed25068448ffdc824528d03f1e844b20e017f5c3aab3f076b1fb8"


def heartbeat(handle):
    result = ctypes.c_size_t()
    # WM_NULL has no side effects. Wait for the editor thread to actually dispatch it.
    start = time.perf_counter()
    if not user32.SendMessageTimeoutW(handle, 0, 0, None, 0, 60000, ctypes.byref(result)):
        raise RuntimeError(f"WM_NULL probe failed after {time.perf_counter() - start:.1f}s")
    return (time.perf_counter() - start) * 1000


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
    subprocess.run([exe, "--project", project, "--import-asset", triangle], env=env, check=True, timeout=60)
    content = project.parent / "Content"
    for index in range(120):
        (content / f"Folder{index:03}").mkdir()
    fixture = Path(__file__).resolve().parents[2] / "projects/Hillside/Content/Materials/Default Surface.tasset"
    material = json.loads(fixture.read_bytes())
    for index in range(12000):
        name = f"Material{index:05}"
        material.update(id=str(uuid.uuid5(uuid.NAMESPACE_URL, name)), name=name)
        (content / f"{name}.tasset").write_text(json.dumps(material), encoding="utf-8")


def bulk_model(root):
    model = root / "Bulk.obj"
    header = "mtllib Bulk.mtl\no Imported\nv 0 0 0\nv 1 0 0\nv 0 1 0\n"
    model.write_text(header + "".join(f"usemtl Paint{i}\nf 1 2 3\n" for i in range(512)), encoding="ascii")
    model.with_suffix(".mtl").write_text(
        "".join(f"newmtl Paint{i}\nKd 0.1 0.5 {i / 512:.5f}\n" for i in range(512)), encoding="ascii")
    return model


def verify_reopen(exe, project, paths, env, mode):
    listing = project.parent.parent / "reopen.tsv"
    with listing.open("wb") as out:
        subprocess.run([exe, "--project", project, "--list-assets"], env=env, stdout=out, timeout=300, check=True)
    with listing.open(encoding="utf-8") as file:
        # A model's tab-separated dependency list can exceed the CSV parser's field limit.
        catalog = {}
        for line in file:
            identity, _, name, revision, _ = line.split("\t", 4)
            catalog[identity] = (name, revision)
    for path in paths:
        folder = project.parent / "Content" / path.stem
        if path.name == "Broken.obj":
            assert not folder.exists(), folder
            continue
        scene = path.suffix != ".tga"
        file = folder / (path.stem + ".tscene") if scene else folder / "Textures" / (path.stem + ".tasset")
        record = json.loads(file.read_text(encoding="utf-8"))
        source = record["source"]
        assert Path(source["original_path"]) == path and source["options"]["source_mode"] == mode, file
        stored = (project.parent / source["path"]).resolve()
        if mode == "managed":
            assert stored.is_relative_to(project.parent / "Sources" / "Imports"), stored
            assert filecmp.cmp(stored, path, shallow=False), stored
        else:
            assert stored == path, stored
        assert catalog[record["id"]] == (record["name"], str(record["revision"])), file
        if path.name == "Bulk.obj":
            assert len(list((folder / "Materials").glob("*.tasset"))) == 512


def prepare_workload(args, root, project, env):
    subprocess.run([args.exe, "--project", project, "--init-project", "Import"], env=env, check=True, timeout=60)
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


def measure(args, root, project, env, paths, summary, mode):
    start, stop = root / "start", root / "stop"
    steps = ["perform\tcommand.126\tactivate", "drop-file\tcontent.entries\t" + "\t".join(map(str, paths)),
             "wait-for\tmodal.title\tlabel\tImport assets", f"perform\timport.mode.{mode}\tactivate",
             f"wait-file\t{start}", "perform\tmodal.save\tactivate"]
    if args.batch > 4 and not args.cancel:
        steps.append("wait-for\tstatus.message\tlabel-prefix\tImporting ")
    if args.cancel:
        summary = "Imported "
    steps += [f"wait-for\tstatus.message\tlabel-prefix\t{summary}\t600000", "snapshot", f"wait-file\t{stop}"]
    script = root / "import.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    trace = root / "diag"
    log = root / "import.jsonl"
    probes = []
    progress_ms = None
    next_check = 0
    status = None
    with log.open("wb") as output, log.open("rb") as events, subprocess.Popen(
            [args.exe, "--open", project, "--ui-script", script, "--diagnostics-session", trace],
            env=env, stdout=output, stderr=subprocess.STDOUT) as editor:
        handle = None
        deadline = time.monotonic() + 660
        pending = b""
        try:
            while editor.poll() is None and not stop.exists():
                if time.monotonic() > deadline:
                    raise TimeoutError(log)
                lines = (pending + events.read()).split(b"\n")
                pending = lines.pop()
                for line in lines:
                    if not line.startswith(b'{"op":'):
                        continue
                    event = json.loads(line)
                    if event["op"] == "perform" and event.get("id") == f"import.mode.{mode}":
                        handle = event["window_handle"]
                        heartbeat(handle)
                        before = time.perf_counter()
                        start.touch()
                    if event["op"] == "snapshot":
                        status = next(node["label"] for node in event["nodes"] if node["id"] == "status.message")
                        stop.touch()
                if handle and not stop.exists():
                    if progress_ms is None and time.perf_counter() >= next_check:
                        next_check = time.perf_counter() + .05
                        if dialog := progress_window(editor.pid):
                            progress_ms = (time.perf_counter() - before) * 1000
                            if args.cancel:
                                # WM_COMMAND / IDCANCEL only to this editor's import dialog.
                                if not user32.PostMessageW(dialog, 0x0111, 2, 0):
                                    raise ctypes.WinError()
                    elapsed = heartbeat(handle)
                    probes.append(((time.perf_counter() - before) * 1000, elapsed))
                time.sleep(.005)
            if editor.wait(timeout=90) or not stop.exists():
                raise RuntimeError(log.read_text(encoding="utf-8", errors="replace")[-450:])
        finally:
            if editor.poll() is None:
                editor.kill()
    return probes, status, progress_ms


def write_report(root, args, mode, probes, status, progress_ms):
    assert probes
    with (root / "heartbeat.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["end_ms", "round_trip_ms"])
        writer.writerows(probes)
    timings = {}
    with (root / "diag" / "events.csv").open(encoding="utf-8") as events:
        for event in csv.DictReader(events):
            if event["status"] == "valid" and event["elapsed_ms"] and "import" in event["label"].lower():
                timings.setdefault(event["label"], []).append(float(event["elapsed_ms"]))
    report = {"status": status, "mode": mode, "files": args.batch,
              "model": "Bulk.obj" if args.bulk else args.node.name if args.node else None,
              "progress_ms": progress_ms, "samples": len(probes), "elapsed_ms": probes[-1][0],
              "max_round_trip_ms": max(ms for _, ms in probes),
              "max_gap_ms": max(t - p for (p, _), (t, _) in zip([(0, 0)] + probes, probes)),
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
                "Import save": groups, "Import handoff": groups, "Import refresh": groups}
    actual = {name: data["count"] for name, data in report["stages_ms"].items() if name in expected}
    assert expected == actual, (expected, actual)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--artifacts", required=True, type=Path)
    workload = parser.add_mutually_exclusive_group()
    workload.add_argument("--bulk", action="store_true", help="512-material OBJ in a populated catalog")
    workload.add_argument("--node", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--batch", type=int, default=1)
    parser.add_argument("--cancel", action="store_true", help="Cancel a heavy batch after the current group")
    parser.add_argument("--reference", action="store_true")
    parser.add_argument("--max-gap-ms", type=float, default=1000)
    parser.add_argument("--max-elapsed-ms", type=float, help="Optional end-to-end import time budget")
    args = parser.parse_args()
    if args.batch < 1:
        parser.error("--batch must be positive")
    if args.cancel and (args.batch < 8 or not (args.bulk or args.node)):
        parser.error("--cancel requires --bulk or --node and a batch of at least 8")
    root = args.artifacts.resolve()
    root.mkdir(parents=True)
    env = dict(os.environ, LOCALAPPDATA=str(root / "profile"))
    project = root / "Project" / "Heartbeat.tproject"
    paths, summary = prepare_workload(args, root, project, env)
    mode = "reference" if args.reference else "managed"
    probes, status, progress_ms = measure(args, root, project, env, paths, summary, mode)
    report = write_report(root, args, mode, probes, status, progress_ms)
    if args.cancel:
        assert progress_ms is not None and " · Canceled · 1 failed · Broken.obj" in status, status
        processed = int(status.split()[1]) + 1
        assert 1 < processed < len(paths), status
        for path in paths[processed:]:
            assert not (project.parent / "Content" / path.stem).exists(), path
        paths = paths[:processed]
    verify_reopen(args.exe, project, paths, env, "standalone" if args.reference else "managed")
    verify_stages(report, len(paths))
    if args.max_elapsed_ms is not None:
        assert report["elapsed_ms"] <= args.max_elapsed_ms, "Import time exceeded budget"
    assert report["max_gap_ms"] <= args.max_gap_ms, "UI message gap exceeded budget"


if __name__ == "__main__":
    main()
