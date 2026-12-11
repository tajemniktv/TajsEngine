"""Exercise linked Composition editing through the real Windows editor and persisted documents."""

import argparse
import csv
import io
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import user32, wait_for


def read(path):
    return json.loads(path.read_bytes())


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def assert_value(widget, value):
    return f"assert\t{widget}\tvalue\t{value}"


def cli(*arguments):
    result = subprocess.run([str(args.exe), *map(str, arguments)], env=cli_environment,
                            capture_output=True, text=True, encoding="utf-8", timeout=50)
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    return result.stdout


def execute(phase, steps, gizmo=None):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        command = [args.exe, "--open", project, "--warp", "--ui-script", script]
        with subprocess.Popen(command, env=environment, stdout=log, stderr=subprocess.STDOUT) as process:
            try:
                if gizmo is not None:
                    def ready():
                        for line in output.read_text(encoding="utf-8", errors="replace").splitlines(keepends=True):
                            if line.startswith('{"op":"snapshot"') and line.endswith("\n"):
                                event = json.loads(line)
                                if event.get("label") == "Ready to drag the source gizmo":
                                    return event
                        return None

                    frame = wait_for(ready, "source gizmo", timeout=30)
                    window = frame["window_handle"]
                    rect = next(node["bounds"] for node in frame["nodes"] if node["id"] == "viewport.image")
                    dpi = user32.GetDpiForWindow(window) / 96
                    x = round((rect[0] + rect[2] / 2) * dpi)
                    y = round((rect[1] + rect[3] / 2) * dpi)
                    end_y = y - round(rect[3] * 0.2 * dpi)
                    for message, flags, row in ((0x0201, 1, y), (0x0200, 1, end_y), (0x0202, 0, end_y)):
                        assert user32.PostMessageW(window, message, flags, x | (row << 16))
                    gizmo.touch()
                code = process.wait(timeout=85)
            finally:
                if process.poll() is None:
                    process.terminate()
    text = output.read_text(encoding="utf-8", errors="replace")
    if code:
        print(text[-6500:], flush=True)
        raise subprocess.CalledProcessError(code, command)
    assert any(line.startswith('{"op":"complete"') for line in text.splitlines()), output


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-composition-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
cli_environment = dict(os.environ, LOCALAPPDATA=str(run / "profile-cli"))
project = run / "Project" / "Linked.tproject"
cli("--project", project, "--init-project", "Composition workflow")
level = project.parent / "Content" / "Levels" / "Main.tlevel"
source_id = str(uuid.uuid4())
source_path = project.parent / "Content" / "Lamp.tasset"
# This fixture intentionally needs no imported geometry or external source file.
# The C++ test covers shared mesh data; this exercises hierarchy and light-only previews.
source_path.write_text(json.dumps({
    "schema_version": 2,
    "id": source_id,
    "kind": "composition",
    "name": "Lamp",
    "revision": 1,
    "payload": {"graph": {
        "schema_version": 3,
        "next_entity_id": 3,
        "entities": [
            {"id": 1, "name": "Lamp", "position": [0, 0, 0], "components": {}},
            {"id": 2, "name": "Bulb", "parent": 1, "position": [0, 2, 0],
             "components": {"light": {"kind": "point", "intensity": 120}}},
        ],
    }},
}, indent=2) + "\n", encoding="utf-8")
for _ in range(2):
    cli("--project", project, "--place-asset", source_id, "--open", level, "--save-level", level)
authored = read(level)
instances = [item["id"] for item in authored["graph"]["entities"] if item.get("composition", {}).get("source") == source_id]
assert len(instances) == 2, authored
rows = list(csv.DictReader(io.StringIO(cli("--open", level, "--list-entities")), delimiter="\t"))
bulbs = {
    int(row["instance"]): int(row["id"])
    for row in rows if row["name"] == "Bulb" and row["origin"] == "linked-member"
}
first, second = (bulbs[instance] for instance in instances)
cli("--open", level, "--set-property", first, "light.intensity", "75", "--save-level", level)
saved_level = level.read_bytes()

intensity = "details.field.7"
source_component = "outliner.component.2.point-light"
first_component = f"outliner.component.{first}.point-light"
second_component = f"outliner.component.{second}.point-light"
save_level = [perform("command.100"), perform("command.101.menu")]

execute("source-and-hosting", [
    perform(first_component),
    "assert\tdetails.component_selection\tlabel\tBulb / Point Light",
    assert_value(intensity, "75"),
    "assert\tdetails.composition.source\tlabel\tSource: Lamp",
    "assert\tdetails.composition.open_source\tenabled\ttrue",
    "assert\tdetails.composition.revert\tenabled\ttrue",
    "assert\tdetails.composition.detach\tlabel\tDetach Lamp",
    "assert\tdetails.composition.detach\tenabled\ttrue",
    perform(second_component),
    assert_value(intensity, "120"),
    "assert\tdetails.composition.source\tlabel\tSource: Lamp",
    "assert\tdetails.composition.revert\tenabled\tfalse",
    "assert\tdetails.composition.detach\tenabled\ttrue",
    f"click\toutliner.entity.{first}\tright",
    "assert\toutliner.context.add_child\tenabled\tfalse",
    "assert\toutliner.context.parent\tenabled\tfalse",
    "assert\toutliner.context.delete\tenabled\tfalse",
    "assert\toutliner.context.duplicate\tenabled\tfalse",
    "assert\toutliner.context.source\tlabel\tEdit source",
    "assert\toutliner.context.source\tenabled\ttrue",
    "assert\toutliner.context.revert\tenabled\ttrue",
    "assert\toutliner.context.detach\tlabel\tDetach Lamp",
    "assert\toutliner.context.detach\tenabled\ttrue",
    perform("outliner.context.source"),
    perform(source_component),
    "assert\tdetails.component_selection\tlabel\tBulb / Point Light",
    assert_value(intensity, "120"),
    perform("asset_document.frame"),
    perform("command.641"),
    "\t".join(["drag", "asset_document.preview", "asset_document.frame", intensity, "200"]),
    *save_level,
    perform("document.tab.1"),
    perform(first_component),
    assert_value(intensity, "75"),
    perform(second_component),
    assert_value(intensity, "200"),
    perform("document.tab.2"),
    perform(source_component),
    "drag\tdocument.tab.2\tworkspace.status",
    "wait\t300",
    "\t".join(["edit-activate", intensity, "240", "command.101", source_id]),
    perform("document.tab.1"),
    perform(first_component),
    assert_value(intensity, "75"),
    perform(second_component),
    assert_value(intensity, "240"),
    "snapshot\tSource edits propagated from the floating editor",
])
source = read(source_path)
assert source["revision"] == 4, source
assert source["payload"]["graph"]["entities"][1]["components"]["light"]["intensity"] == 240, source
basis = source["payload"]["graph"]["entities"][1].get("basis", [[1, 0, 0], [0, 1, 0], [0, 0, 1]])
assert all(basis[axis][axis] > 1.01 for axis in range(3)), "Pending Details edit cancelled the gizmo drag"
assert level.read_bytes() == saved_level, "Saving the source rewrote its dependent Level"
print("PASS source: inherited structural actions disabled, source-link actions enabled, dedicated editor, pending edits, rehosting, and overrides preserved.", flush=True)

execute("revert-and-detach", [
    perform(first_component),
    assert_value(intensity, "75"),
    perform(second_component),
    assert_value(intensity, "240"),
    perform(f"outliner.entity.{first}"),
    perform("details.composition.revert"),
    assert_value(intensity, "240"),
    "assert\tdetails.composition.revert\tenabled\tfalse",
    "assert\tdetails.composition.open_source\tenabled\ttrue",
    "assert\tdetails.composition.detach\tenabled\ttrue",
    *save_level,
    perform(f"outliner.entity.{instances[0]}"),
    perform("details.composition.detach"),
    "assert-missing\tdetails.composition.source",
    f"assert-missing\toutliner.entity.{first}",
    *save_level,
    perform(f"outliner.entity.{second}"),
    perform("details.composition.open_source"),
    perform(source_component),
    "\t".join(["edit-activate", intensity, "250", "command.101"]),
    perform("document.tab.1"),
    perform(second_component),
    assert_value(intensity, "250"),
    "snapshot\tOne detached lamp and one linked lamp",
])
authored = read(level)
first_root = next(item for item in authored["graph"]["entities"] if item["id"] == instances[0])
second_root = next(item for item in authored["graph"]["entities"] if item["id"] == instances[1])
detached_bulb = next(item for item in authored["graph"]["entities"] if item.get("parent") == instances[0] and item["name"] == "Bulb")
assert "composition" not in first_root, first_root
assert second_root["composition"]["source"] == source_id, second_root
assert not second_root["composition"].get("overrides"), second_root
assert math.isclose(detached_bulb["components"]["light"]["intensity"], 240), detached_bulb
assert read(source_path)["payload"]["graph"]["entities"][1]["components"]["light"]["intensity"] == 250
print("PASS reuse: reopen kept overrides, Revert restored source values, Detach preserved local values after another source edit.", flush=True)

legacy_files = {file: file.read_bytes() for file in (project, level, source_path)}
cli("--project", project, "--preview-scene-upgrade")
assert all(file.read_bytes() == contents for file, contents in legacy_files.items())
cli("--project", project, "--upgrade-scenes")
assert not level.exists() and not source_path.exists()
level = level.with_suffix(".tscene")
source_path = source_path.with_suffix(".tscene")
assert read(project)["startup_scene"] == read(level)["id"]
assert read(source_path)["id"] == source_id
cli("--project", project, "--place-asset", source_id, "--open", level, "--save-scene", level)
rows = list(csv.DictReader(io.StringIO(cli("--open", level, "--list-entities")), delimiter="\t"))
linked = [row for row in rows if row["name"] == "Bulb" and row["origin"] == "linked-member"]
assert len(linked) == 2, rows
first_component, second_component = [f"outliner.component.{row['id']}.point-light" for row in linked]
placements = [int(row["instance"]) for row in linked]
before_placement = {entity["id"]: entity for entity in read(level)["payload"]["graph"]["entities"]}
source_before_placement = source_path.read_bytes()
execute("placement-ownership", [
    perform(f"outliner.entity.{placements[0]}"),
    assert_value("details.field.1", "0 m"),
    perform("details.field.1", "set-value", "4 m"),
    perform("command.109"),
    assert_value("details.field.1", "0 m"),
    perform("command.110"),
    assert_value("details.field.1", "4 m"),
    *save_level,
])
after_placement = {entity["id"]: entity for entity in read(level)["payload"]["graph"]["entities"]}
assert after_placement[placements[0]]["position"][0] == 4
assert after_placement[placements[1]] == before_placement[placements[1]]
assert source_path.read_bytes() == source_before_placement
campus_before = level.read_bytes()
initial_scale = read(source_path)["payload"]["graph"]["entities"][1]["basis"][0][0]
gizmo_finished = run / "source-gizmo-finished"

execute("in-context-source", [
    perform(first_component),
    perform("details.composition.edit_source_in_context"),
    "assert\tdetails.source_edit\tlabel\tEditing source · Lamp",
    assert_value("details.field.2", "2 m"),
    perform("details.field.2", "set-value", "3 m"),
    assert_value("details.field.2", "3 m"),
    perform("command.109"),
    assert_value("details.field.2", "2 m"),
    perform("command.110"),
    assert_value("details.field.2", "3 m"),
    perform("command.603"),
    perform("command.641"),
    "snapshot\tReady to drag the source gizmo",
    f"wait-file\t{gizmo_finished}",
    perform(intensity, "set-value", "330"),
    *save_level,
    perform("details.source_edit.exit"),
    "assert-missing\tdetails.source_edit",
    perform(second_component),
    assert_value("details.field.2", "3 m"),
    assert_value(intensity, "330"),
    "assert-missing\tdocument.tab.2",
    "snapshot\tSource saved in the containing viewport",
], gizmo=gizmo_finished)
assert level.read_bytes() == campus_before
source = read(source_path)
assert source["payload"]["graph"]["entities"][1]["components"]["light"]["intensity"] == 330
assert source["payload"]["graph"]["entities"][1]["basis"][0][0] > initial_scale

execute("scene-local-override", [
    perform(first_component),
    perform(intensity, "set-value", "80"),
    *save_level,
    perform(second_component),
    perform("details.composition.edit_source_in_context"),
    assert_value(intensity, "330"),
    perform(intensity, "set-value", "360"),
    *save_level,
    perform("details.source_edit.exit"),
    perform(first_component),
    assert_value(intensity, "80"),
    perform(second_component),
    assert_value(intensity, "360"),
])
execute("reopen-and-create-scenes", [
    perform(first_component),
    assert_value(intensity, "80"),
    perform(second_component),
    assert_value(intensity, "360"),
    perform("command.100"),
    perform("command.103.menu"),
    *save_level,
    perform("command.100"),
    perform("command.103.menu"),
    *save_level,
])
scene_folder = project.parent / "Content" / "Scenes"
first_scene = read(scene_folder / "Untitled.tscene")
second_scene = read(scene_folder / "Untitled 2.tscene")
assert first_scene["kind"] == second_scene["kind"] == "scene"
assert first_scene["id"] != second_scene["id"]
print("PASS Scene upgrade, in-context source Undo/Redo and Save, local overrides on reopen, and shared New Scene action.", flush=True)
