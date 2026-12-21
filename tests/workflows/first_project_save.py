"""Verify that the first project save preserves placement history in the Windows editor."""

import project_fixture as fixture_io
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import submit_fixture_path, wait_for


def perform(widget):
    return f"perform\t{widget}\tactivate"


def events(path):
    with path.open(encoding="utf-8", errors="replace") as stream:
        return [json.loads(line) for line in stream if line.startswith('{"op":') and line.endswith("\n")]


def snapshot(path, label):
    return next((event for event in events(path) if event.get("label") == label), None)


def read(path):
    return json.loads(fixture_io.read(path))


def workflow(exe, run):
    profile = dict(os.environ, LOCALAPPDATA=str(run / "profile"))
    source = run / "FirstSaveTriangle.obj"
    source.write_text("o FirstSaveTriangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8")
    original = source.read_bytes()
    project = run / "Project" / "FirstSave.tproject"
    project.parent.mkdir()
    level = project.parent / "Content" / "Scenes" / "Untitled.tscene"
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
        "wait-for\tmodal.title\tlabel\tImport assets",
        "assert\timport.mode.track\tselected\ttrue", "assert\timport.mode.project\tenabled\tfalse",
        perform("modal.save"),
        "wait-for\tstatus.message\tlabel-prefix\tImported FirstSaveTriangle.obj",
        "assert\tcontent.actions\tenabled\ttrue",
        perform("content.actions"),
        "assert\tasset.place\tlabel\tPlace linked instance",
        perform("asset.place"),
        "assert\t" + selection,
        "snapshot\tPlacement before first save",
        "key\tS\tctrl",
        "wait-for\tstatus.message\tlabel\tSaved FirstSave.tproject",
        "assert-state\tactive_view\teq\t$startup_view",
        "assert\tdocument.tab.1\tlabel\tUntitled",
        "assert\tstatus.save\tlabel\tSaved",
        "assert\t" + selection,
        "snapshot\tFirst project save kept the selected placement",
        f"wait-file\t{initial_ack}",
        perform("status.save"),
        "assert\tcommand.109.menu\tenabled\ttrue",
        perform("command.109.menu"),
        "assert-state\tactive_view\teq\t$startup_view",
        "assert-missing\tdetails.composition.source",
        "key\tS\tctrl",
        "assert\tstatus.save\tlabel\tSaved",
        "snapshot\tUndo removed the placement and saved",
        f"wait-file\t{undo_ack}",
        perform("status.save"),
        "assert\tcommand.110.menu\tenabled\ttrue",
        perform("command.110.menu"),
        "assert-state\tactive_view\teq\t$startup_view",
        "key\tS\tctrl",
        "assert\tstatus.save\tlabel\tSaved",
        "snapshot\tRedo restored the placement and saved",
    ]) + "\n", encoding="utf-8")

    def assets():
        return {file: fixture_io.read(file) for file in (*fixture_io.paths(project.parent, "*.tasset"), *fixture_io.paths(project.parent, "*.tscene")) if file != level}

    def saved_placements(asset):
        return [entity for entity in read(level)["payload"]["graph"]["entities"] if entity.get("scene_instance", {}).get("source") == asset]

    with trace.open("wb") as stream:
        process = subprocess.Popen([exe, "--ui-script", script], env=profile, stdout=stream,
                                   stderr=subprocess.STDOUT)
        try:
            def observed(label):
                def check():
                    if process.poll() is not None:
                        raise RuntimeError(f"Editor exited before {label}")
                    return snapshot(trace, label)

                return wait_for(check, label, timeout=40)

            placement = observed("Placement before first save")
            # First Save must publish the accepted bytes even when the original has moved.
            source.rename(run / "Moved.obj")
            submit_fixture_path(process.pid, placement["window_handle"], project, saving=True)
            observed("First project save kept the selected placement")
            first_descriptor = fixture_io.read(project)
            level_id = read(level)["id"]
            assert read(project)["startup_scene"] == level_id
            first_assets = assets()
            composition, = [asset for manifest in first_assets.values() if (asset := json.loads(manifest))["kind"] == "scene"]
            retained, = composition["source"]["snapshot"]
            assert retained["path"] == source.name and retained["bytes"] == len(original)
            assert fixture_io.object_bytes(project, retained["sha256"], exe) == original
            placed, = saved_placements(composition["id"])
            initial_ack.touch()

            observed("Undo removed the placement and saved")
            assert not saved_placements(composition["id"]), "Undo kept the placement"
            assert read(level)["id"] == level_id and fixture_io.read(project) == first_descriptor
            assert assets() == first_assets, "Undo changed the imported assets on disk"
            undo_ack.touch()

            assert process.wait(timeout=45) == 0
            assert any(event["op"] == "complete" for event in events(trace))
            restored, = saved_placements(composition["id"])
            assert restored == placed, "Redo changed the placement or its identity"
            assert read(level)["id"] == level_id and fixture_io.read(project) == first_descriptor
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
    print("PASS: First save kept the Scene and selection. Undo removed only the placement, and Redo restored its identity.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-first-save-"))
    if args.artifacts:
        run.mkdir(parents=True)
    print(f"Artifacts: {run}", flush=True)
    workflow(args.exe, run)


if __name__ == "__main__":
    main()
