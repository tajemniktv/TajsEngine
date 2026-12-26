"""Freeze a working Edit viewport and replay it without the original project."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

import project_fixture


def activate(widget):
    return f"perform\t{widget}\tactivate"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def verify(exe, root):
    def execute(*arguments, reject=False):
        result = subprocess.run([exe, *arguments], capture_output=True, timeout=150, encoding="utf-8", errors="replace",
                                env=dict(os.environ, LOCALAPPDATA=str(root / "profile")))
        log = result.stdout + result.stderr
        assert (result.returncode != 0) == reject, log[-3500:]
        return log

    project = root / "Project" / "Experiments.tproject"
    execute("--project", project, "--init-project", "Experiments")
    scene = project.parent / "Content" / "Scenes" / "Main.tscene"
    original = project_fixture.read(scene)
    document = json.loads(original)
    graph = document["payload"]["graph"]
    sphere = graph["next_entity_id"]
    script = root / "compare.tsv"
    menu = [activate("command.660"), activate("viewport.capture.compare")]
    steps = [
        *menu, activate("modal.cancel"), "assert-state\texperiment_running\teq\t0",
        activate("outliner.more"), activate("outliner.action.add"), activate("create.primitives"),
        activate("create.entity.sphere"), activate("command.603"),
        "perform\tdetails.field.0\tset-value\tOnly in the frozen view",
        # Duplicate the framed view, then move the main camera far off the sphere.
        # Capturing the wrong host leaves both ID images without the new entity.
        activate("status.save"), activate("command.658.menu"),
        "remember\tmain_eye\tviewport_camera_x",
        "camera-step\t0\t50\t0\t0\t0", "assert-state\tviewport_camera_x\tne\t$main_eye",
        f"host\t{document['id']}",
        *menu, "assert\tmodal.title\tlabel\tCompare renderers", "snapshot\tchoices",
        activate("experiment.a.raster"), activate("experiment.b.ray"),
        activate("experiment.a.shadows.0"), activate("experiment.b.shadows.4"),
        activate("experiment.output.2"), activate("experiment.output.5"), activate("modal.save"),
        # Releasing the initiating window and undoing the edits cannot change the capture.
        "assert-state\texperiment_running\teq\t1", "close-host",
        activate("status.save"), activate("command.109.menu"),
        activate("status.save"), activate("command.109.menu"),
        f"assert-missing\toutliner.entity.{sphere}", "assert\tstatus.save\tlabel\tSaved",
        "wait-state\texperiment_running\teq\t0", "assert-state\texperiment_ready\teq\t1",
        activate("command.660"), "assert\tviewport.capture.open\tenabled\ttrue", "key\tEscape",
    ]
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = execute("--open", project, "--ui-script", script)
    assert '{"op":"complete"' in output, output[-3500:]
    assert project_fixture.read(scene) == original
    (bundle,) = (root / "experiments").iterdir()
    manifest = read(bundle / "experiment.json")
    definition = manifest["definition"]
    assert definition["working_state"] and definition["diagnostics"] == ["base-color", "normals", "uv0", "triangle-identity"]
    assert definition["variants"] == [{"primary": "raster", "shadows": "hard"}, {"primary": "software_ray", "shadows": "off"}]
    source = next(row for row in manifest["assets"] if row["id"] == definition["scene"])
    preserved = bundle / "inputs" / source["sha256"]
    assert digest(preserved) == source["sha256"]
    frozen = read(preserved)["payload"]["graph"]["entities"]
    assert any(entity["id"] == sphere and entity["name"] == "Only in the frozen view" for entity in frozen)
    assert any(row["engine_content"] for row in manifest["assets"])
    first = bundle / "first"
    run = read(first / "run.json")
    before = digest(first / "run.json")
    assert run["input_identity"] == manifest["identity"] and run["working_state"] and not run["condition_changes"]
    assert run["definition"] == definition
    assert (first / "index.html").is_file() and (first / "run.js").is_file()
    assert set(run["comparisons"]) == {"lighting", "linear-depth", "surface-id", "base-color", "normals", "uv0", "triangle-identity"}
    triangles = run["comparisons"]["triangle-identity"]
    assert triangles["samples"] == run["comparisons"]["linear-depth"]["samples"] > 0
    assert triangles["changed"] == triangles["different_rows"] + triangles["different_triangles"]
    assert "peak" not in triangles and "rms" not in triangles
    for side, expected in zip(("A", "B"), definition["variants"]):
        variant = run["variants"][side]
        assert variant["primary"] == expected["primary"] and variant["shadows"] == expected["shadows"]
        for name, row in variant["observations"].items():
            assert row["available"] and row["draws"] and row["providers"]["output"]["effective"], (side, name, row)
            # Depth, IDs and material outputs don't run a lighting pass.
            assert row["primary"] == expected["primary"]
            assert row["shadows"] == (expected["shadows"] if name == "lighting" else None), (side, name, row["shadows"])
            assert digest(first / row["raw"]) == row["sha256"]
            assert run["comparisons"][name]["status"] == "compared"
        pixels = (first / variant["observations"]["surface-id"]["raw"]).read_bytes()
        assert len(pixels) == definition["width"] * definition["height"] * 8
        assert any(value == sphere for (value,) in struct.iter_unpack("<Q", pixels))

    # Make the original inaccessible, then retain both runs. No live catalog may
    # supply a missing input or overwrite the recorded measurements.
    project.parent.rename(root / "Archived")
    replay = root / "again"
    execute("--replay-experiment", bundle, "--capture-dir", replay)
    again = read(replay / "run.json")
    assert again["input_identity"] == run["input_identity"] and not again["condition_changes"]
    assert again["definition"] == definition
    for side in ("A", "B"):
        for name in run["comparisons"]:
            row = again["variants"][side]["observations"][name]
            assert digest(replay / row["raw"]) == run["variants"][side]["observations"][name]["sha256"], (side, name)
    assert "Existing files" in execute("--replay-experiment", bundle, "--capture-dir", first, reject=True)
    assert digest(first / "run.json") == before
    broken = root / "missing"
    preserved.rename(root / "retained-scene")
    assert source["sha256"] in execute("--replay-experiment", bundle, "--capture-dir", broken, reject=True)
    assert not broken.exists() and digest(first / "run.json") == before
    (root / "retained-scene").rename(preserved)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    if args.artifacts:
        args.artifacts.mkdir(parents=True)
        verify(args.exe, args.artifacts.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="tajs-experiment-") as directory:
            verify(args.exe, Path(directory))
