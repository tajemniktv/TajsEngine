"""Verify that the first project save preserves placement history in the Windows editor."""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import user32, wait_for, window_callback, window_class, window_pid, windows


def perform(widget):
    return f"perform\t{widget}\tactivate"


def events(path):
    with path.open(encoding="utf-8", errors="replace") as stream:
        return [json.loads(line) for line in stream if line.startswith('{"op":') and line.endswith("\n")]


def snapshot(path, label):
    return next((event for event in events(path) if event.get("label") == label), None)


def read(path):
    return json.loads(path.read_bytes())


def save_destination(process_id, owner, project):
    """Submit the fixture path to the common dialog without global keyboard input."""
    user32.GetDlgItem.argtypes = (wintypes.HWND, ctypes.c_int)
    user32.GetDlgItem.restype = wintypes.HWND
    user32.SendMessageTimeoutW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, ctypes.c_void_p,
                                           wintypes.UINT, wintypes.UINT, ctypes.POINTER(ctypes.c_size_t))
    user32.SendMessageTimeoutW.restype = wintypes.LPARAM
    user32.PostMessageW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)

    def controls():
        dialogs = [handle for handle in windows(process_id, "#32770") if user32.GetWindow(handle, 4) == owner]  # GW_OWNER
        if not dialogs:
            return None
        dialog, = dialogs
        filenames = []

        @window_callback
        def find_edit(handle, _):
            # Explorer-style and classic common dialog filename edit controls.
            if window_class(handle) == "Edit" and user32.GetDlgCtrlID(handle) in (1001, 0x480) and user32.IsWindowVisible(handle):
                filenames.append(handle)
            return True

        user32.EnumChildWindows(dialog, find_edit, 0)
        accept = user32.GetDlgItem(dialog, 1)  # IDOK
        if not filenames or not accept:
            return None
        filename, = filenames
        assert window_pid(filename) == window_pid(accept) == process_id
        return dialog, filename, accept

    dialog, filename, accept = wait_for(controls, "the disposable editor's Save dialog")
    intended = ctypes.create_unicode_buffer(str(project))
    entered = ctypes.create_unicode_buffer(len(intended) + 1)
    result = ctypes.c_size_t()
    abort_if_hung = 2
    assert user32.SendMessageTimeoutW(filename, 0x000C, 0, intended, abort_if_hung, 2000, ctypes.byref(result))  # WM_SETTEXT
    assert user32.SendMessageTimeoutW(filename, 0x000D, len(entered), entered, abort_if_hung, 2000, ctypes.byref(result))  # WM_GETTEXT
    assert entered.value == intended.value, "The Save dialog did not accept the fixture path"
    assert not project.exists() and user32.GetWindow(dialog, 4) == owner and window_pid(dialog) == process_id
    assert user32.PostMessageW(dialog, 0x0111, 1, accept)  # WM_COMMAND / IDOK


def workflow(exe, run, warp):
    profile = dict(os.environ, LOCALAPPDATA=str(run / "profile"))
    source = run / "FirstSaveTriangle.obj"
    source.write_text("o FirstSaveTriangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8")
    project = run / "Project" / "FirstSave.tproject"
    project.parent.mkdir()
    level = project.parent / "Content" / "Levels" / "Main.tlevel"
    trace = run / "first-save.log"
    script = run / "first-save.tsv"
    initial_ack = run / "first-save-verified"
    undo_ack = run / "undo-save-verified"
    selection = "details.composition.source\tlabel\tSource: FirstSaveTriangle"
    script.write_text("\n".join([
        "assert\tdocument.tab.1\tlabel\tUntitled",
        "remember\tstartup_view\tactive_view",
        perform("command.126"),
        f"drop-file\tcontent.native_assets\t{source}",
        "wait-for\tstatus.message\tlabel-prefix\tImported FirstSaveTriangle.obj",
        "assert\tcontent.actions\tenabled\ttrue",
        perform("content.actions"),
        "assert\tasset.place\tlabel\tPlace linked instance",
        perform("asset.place"),
        "assert\t" + selection,
        "snapshot\tPlacement before first save",
        perform("command.101"),
        "wait-for\tstatus.message\tlabel\tSaved FirstSave.tproject",
        "assert-state\tactive_view\teq\t$startup_view",
        "assert\tdocument.tab.1\tlabel\tMain",
        "assert\tstatus.save\tlabel\tSaved",
        "assert\t" + selection,
        "snapshot\tFirst project save kept the selected placement",
        f"wait-file\t{initial_ack}",
        perform("command.100"),
        "assert\tcommand.109.menu\tenabled\ttrue",
        perform("command.109.menu"),
        "assert-state\tactive_view\teq\t$startup_view",
        "assert-missing\tdetails.composition.source",
        perform("command.101"),
        "assert\tstatus.save\tlabel\tSaved",
        "snapshot\tUndo removed the placement and saved",
        f"wait-file\t{undo_ack}",
        perform("command.100"),
        "assert\tcommand.110.menu\tenabled\ttrue",
        perform("command.110.menu"),
        "assert-state\tactive_view\teq\t$startup_view",
        perform("command.101"),
        "assert\tstatus.save\tlabel\tSaved",
        "snapshot\tRedo restored the placement and saved",
    ]) + "\n", encoding="utf-8")

    def assets():
        return {file: file.read_bytes() for file in project.parent.rglob("*.tasset")}

    def saved_placements(asset):
        return [entity for entity in read(level)["graph"]["entities"] if entity.get("composition", {}).get("source") == asset]

    with trace.open("wb") as stream:
        process = subprocess.Popen([exe, *(["--warp"] if warp else []), "--ui-script", script], env=profile, stdout=stream,
                                   stderr=subprocess.STDOUT)
        try:
            def observed(label):
                def check():
                    if process.poll() is not None:
                        raise RuntimeError(f"Editor exited before {label}")
                    return snapshot(trace, label)

                return wait_for(check, label, timeout=40)

            placement = observed("Placement before first save")
            save_destination(process.pid, placement["window_handle"], project)
            observed("First project save kept the selected placement")
            first_descriptor = project.read_bytes()
            level_id = read(level)["id"]
            assert read(project)["startup_level"] == level_id
            first_assets = assets()
            composition, = [asset for manifest in first_assets.values() if (asset := json.loads(manifest))["kind"] == "composition"]
            placed, = saved_placements(composition["id"])
            initial_ack.touch()

            observed("Undo removed the placement and saved")
            assert not saved_placements(composition["id"]), "Undo kept the placement"
            assert read(level)["id"] == level_id and project.read_bytes() == first_descriptor
            assert assets() == first_assets, "Undo changed the imported assets on disk"
            undo_ack.touch()

            assert process.wait(timeout=45) == 0
            assert any(event["op"] == "complete" for event in events(trace))
            restored, = saved_placements(composition["id"])
            assert restored == placed, "Redo changed the placement or its identity"
            assert read(level)["id"] == level_id and project.read_bytes() == first_descriptor
            assert assets() == first_assets, "Redo changed the imported assets on disk"
        except Exception:
            lines = trace.read_text(encoding="utf-8", errors="replace").splitlines()
            print("\n".join(line for line in lines if not line.startswith('{"op":') or line.startswith('{"op":"error"'))[-5000:],
                  flush=True)
            raise
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)
    print("PASS: First save kept the Level and selection. Undo removed only the placement, and Redo restored its identity.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--warp", action="store_true")
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-first-save-"))
    if args.artifacts:
        run.mkdir(parents=True)
    print(f"Artifacts: {run}", flush=True)
    workflow(args.exe, run, args.warp)


if __name__ == "__main__":
    main()
