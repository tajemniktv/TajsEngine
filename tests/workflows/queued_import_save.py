"""Exercise Save at a known point between import publication and its disk commit."""
from contextlib import contextmanager
import ctypes
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

import project_fixture as fixture
from native_editor import wait_for


@contextmanager
def hold_writer(root):
    # ProjectLock in native_file_transaction.cpp serializes catalog publication.
    # Taking its mutex leaves readers free and needs no timing hook in the editor.
    key = 14695981039346656037
    for (unit,) in struct.iter_unpack("<H", str(root).upper().encode("utf-16le")):
        key = ((key ^ unit) * 1099511628211) & 0xffffffffffffffff
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateMutexW.restype = ctypes.c_void_p
    handle = ctypes.c_void_p(kernel.CreateMutexW(None, False, f"Global\\TajsEngineNativeAssets-{key:016x}"))
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        if kernel.WaitForSingleObject(handle, 5000) != 0:
            raise RuntimeError("Cannot acquire the fixture project lock")
        try:
            yield
        finally:
            kernel.ReleaseMutex(handle)
    finally:
        kernel.CloseHandle(handle)


def exercise(exe, root, commands, check_limit=False, *, reviewed_source=None, detach=False):
    root.mkdir()
    project = root / "Queue.tproject"
    env = dict(os.environ, LOCALAPPDATA=str(root / "profile"))
    subprocess.run([exe, "--project", project, "--init-project", "Queue"], env=env, check=True, timeout=30)
    scene = root / "Content" / "Scenes" / "Main.tscene"
    original = json.loads(fixture.read(scene))
    camera = original["payload"]["graph"]["entities"][0]["id"]
    if reviewed_source is None:
        source = root / "Triangle.obj"
        source.write_text("o Triangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="ascii")
    else:
        source = reviewed_source
    start = root / "start"
    script = root / "queue.tsv"
    log = root / "output.jsonl"
    edits = []
    for index, command in enumerate(commands, 1):
        status = "Save All queued" if command == 659 else "Save queued"
        edits += [
            f"perform\tdetails.field.0\tset-value\tAt save {index}",
            "perform\tstatus.save\tactivate", f"perform\tcommand.{command}.menu\tactivate",
            f"assert\timport.progress\tlabel\t{status}",
        ]
    if check_limit:
        edits += [
            "perform\tstatus.save\tactivate", "perform\tcommand.659.menu\tactivate",
            "assert\timport.progress\tlabel\tSave queue full. Retry after the pending saves finish.",
        ]
    history = []
    if reviewed_source:
        # The accepted graph has one undo action even before the writer can persist it.
        history = [
            "perform\tstatus.save\tactivate", "perform\tcommand.669.menu\tactivate",
            "assert\tstatus.save\tlabel\tSaved",
            "perform\tstatus.save\tactivate", "perform\tcommand.670.menu\tactivate",
            "assert\tstatus.save\tlabel\tUnsaved (1)",
        ]
    # Move the document to a second host after queuing the saves. A receipt
    # addressed to the old view could erase the newer edit or lose its Undo.
    detached = [f"host\t{original['id']}"] if detach else []
    script.write_text("\n".join([
        "perform\tcommand.126\tactivate", f"drop-file\tcontent.entries\t{source}",
        "wait-for\tmodal.title\tlabel\tImport assets", "assert-missing\timport.mode",
        "perform\tmodal.save\tactivate",
        "wait-for\timport.review.accept\tenabled\ttrue", "snapshot\tready", f"wait-file\t{start}",
        "perform\timport.review.accept\tactivate", "wait-for\tstatus.save\tlabel\tUnsaved (1)",
        "assert\timport.progress\tlabel\tSaving accepted assets…", *history,
        f"perform\toutliner.entity.{camera}\tactivate",
        *edits,
        *(["drag\tdocument.tab.1\tworkspace.status", *detached] if detach else []),
        "perform\tdetails.field.0\tset-value\tLater draft", "snapshot\tedited",
        *(["host\tmain"] if detach else []),
        f"wait-for\tstatus.message\tlabel-prefix\tImported {source.name}",
        *detached,
        "assert\tdetails.field.0\tvalue\tLater draft", "snapshot\tfinished",
        "key\tZ\tctrl", f"assert\tdetails.field.0\tvalue\tAt save {len(commands)}",
        "assert\tstatus.save\tlabel\tSaved",
        "key\tY\tctrl", "assert\tdetails.field.0\tvalue\tLater draft", "assert\tstatus.save\tlabel\tUnsaved (1)",
    ]) + "\n", encoding="utf-8")

    def snapshot(label):
        for line in log.read_bytes().splitlines(keepends=True):
            if line.endswith(b"\n") and line.startswith(b'{"op":"snapshot"'):
                event = json.loads(line)
                if event["label"] == label:
                    return event
        if process.poll() is not None:
            raise AssertionError(log.read_text(encoding="utf-8")[-900:])
        return None

    with log.open("wb") as stream, subprocess.Popen(
        [exe, "--open", project, "--ui-script", script], env=env, stdout=stream, stderr=subprocess.STDOUT
    ) as process:
        try:
            wait_for(lambda: snapshot("ready"), "import dialog")
            with hold_writer(root):
                start.touch()
                wait_for(lambda: snapshot("edited"), "edit during blocked import commit", timeout=8)
            if process.wait(timeout=45):
                raise AssertionError(log.read_text(encoding="utf-8")[-900:])
        finally:
            if process.poll() is None:
                process.kill()

    nodes = {item["id"]: item for item in snapshot("finished")["nodes"]}
    records = dict(fixture.documents(project))
    assert any(item.get("source", {}).get("path", "").endswith(source.name) for item in records.values()), list(records)
    saved = records[scene]
    name = next(item["name"] for item in saved["payload"]["graph"]["entities"] if item["id"] == camera)
    assert name == f"At save {len(commands)}", (root.name, "persisted camera", name)
    assert saved["revision"] == original["revision"] + len(commands), (root.name, "merged saves", saved["revision"])
    assert nodes["status.save"]["label"] == "Unsaved (1)", (root.name, nodes["status.save"]["label"])
    print(f"PASS {root.name} retained each snapshot and kept the later edit dirty", flush=True)


if __name__ == "__main__":
    directory = Path(tempfile.mkdtemp(prefix="tajs-queued-save-"))
    print(f"Artifacts: {directory}", flush=True)
    for case, commands in [("target", [101]), ("all", [659]), ("all-then-target", [659, 101])]:
        exercise(Path(sys.argv[1]).resolve(), directory / case, commands)
    exercise(Path(sys.argv[1]).resolve(), directory / "detached", [659, 101], detach=True)
    exercise(Path(sys.argv[1]).resolve(), directory / "limit", [101] * 16, check_limit=True)
