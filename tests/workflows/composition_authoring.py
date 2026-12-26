"""Exercise linked Scene editing through the real Windows editor and persisted documents."""

import project_fixture as fixture_io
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
    return json.loads(fixture_io.read(path))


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


def execute(phase, steps, gizmo=None, *, scene=None):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        command = [args.exe, "--open", scene or project, "--ui-script", script]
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
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-linked-scene-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
cli_environment = dict(os.environ, LOCALAPPDATA=str(run / "profile-cli"))
project = run / "Project" / "Linked.tproject"
cli("--project", project, "--init-project", "Linked Scenes")
scene_folder = project.parent / "Content" / "Scenes"
campus = scene_folder / "Main.tscene"
source_id = str(uuid.uuid4())
source_path = scene_folder / "Lamp.tscene"
scene_manifest = read(campus)
# A light and its data layer exercise typed links without external files.
fixture_io.seed(source_path, json.dumps({
    "schema_version": scene_manifest["schema_version"],
    "id": source_id,
    "kind": "scene",
    "name": "Lamp",
    "revision": 1,
    "payload": {
        "graph": {
            "schema_version": scene_manifest["payload"]["graph"]["schema_version"],
            "next_entity_id": 4,
            "entities": [
                {"id": 1, "name": "Lamp", "position": [0, 0, 0]},
                {"id": 2, "name": "Bulb", "parent": 1, "position": [0, 2, 0],
                 "components": {"light": {"kind": "point", "intensity": 120}}},
                {"id": 3, "name": "Circuit", "parent": 1, "position": [0, 0, 0],
                 "components": {"data_layer": {"active": True}}},
            ],
        },
        "settings": {},
    },
}, indent=2) + "\n")
for _ in range(2):
    cli("--project", project, "--place-asset", source_id, "--open", campus, "--save-scene", campus)
assert read(project)["startup_scene"] == read(campus)["id"]
assert read(source_path)["id"] == source_id

intensity = "details.field.7"
save_scene = [perform("status.save"), perform("command.101.menu")]
rows = list(csv.DictReader(io.StringIO(cli("--open", campus, "--list-entities")), delimiter="\t"))
linked = [row for row in rows if row["name"] == "Bulb" and row["origin"] == "linked-member"]
assert len(linked) == 2, rows
first_entity_row, second_entity_row = [f"outliner.entity.{row['id']}" for row in linked]
placements = [int(row["instance"]) for row in linked]
before_placement = {entity["id"]: entity for entity in read(campus)["payload"]["graph"]["entities"]}
source_before_placement = fixture_io.read(source_path)
execute("placement-ownership", [
    perform(first_entity_row),
    f"click\t{first_entity_row}\tright",
    "assert\toutliner.context.add_child\tenabled\ttrue",
    "assert\toutliner.context.parent\tenabled\tfalse",
    "assert\toutliner.context.delete\tenabled\tfalse",
    "assert\toutliner.context.duplicate\tenabled\tfalse",
    "key\tEscape",
    perform(f"outliner.entity.{placements[0]}"),
    assert_value("details.field.1", "0"),
    perform("details.field.1", "set-value", "4"),
    perform("command.109"),
    assert_value("details.field.1", "0"),
    perform("command.110"),
    assert_value("details.field.1", "4"),
    *save_scene,
])
after_placement = {entity["id"]: entity for entity in read(campus)["payload"]["graph"]["entities"]}
assert after_placement[placements[0]]["position"][0] == 4
assert after_placement[placements[1]] == before_placement[placements[1]]
assert fixture_io.read(source_path) == source_before_placement
campus_before = fixture_io.read(campus)
initial_scale = read(source_path)["payload"]["graph"]["entities"][1].get("basis", [[1]])[0][0]
gizmo_finished = run / "source-gizmo-finished"

execute("in-context-source", [
    perform(first_entity_row),
    perform("details.composition.edit_source_in_context"),
    "assert\tdetails.source_edit\tlabel\tEditing source · Lamp",
    assert_value("details.field.2", "2"),
    perform("details.field.2", "set-value", "3"),
    assert_value("details.field.2", "3"),
    perform("command.109"),
    assert_value("details.field.2", "2"),
    perform("command.110"),
    assert_value("details.field.2", "3"),
    perform("command.603"),
    perform("command.641"),
    "snapshot\tReady to drag the source gizmo",
    f"wait-file\t{gizmo_finished}",
    perform(intensity, "set-value", "330"),
    *save_scene,
    perform("details.source_edit.exit"),
    "assert-missing\tdetails.source_edit",
    perform(second_entity_row),
    assert_value("details.field.2", "3"),
    assert_value(intensity, "330"),
    "assert-missing\tdocument.tab.2",
    "snapshot\tSource saved in the containing viewport",
], gizmo=gizmo_finished)
assert fixture_io.read(campus) == campus_before
source = read(source_path)
assert source["payload"]["graph"]["entities"][1]["components"]["light"]["intensity"] == 330
assert source["payload"]["graph"]["entities"][1]["basis"][0][0] > initial_scale

execute("scene-local-override", [
    perform(first_entity_row),
    perform(intensity, "set-value", "80"),
    *save_scene,
    perform(second_entity_row),
    perform("details.composition.edit_source_in_context"),
    assert_value(intensity, "330"),
    perform(intensity, "set-value", "360"),
    *save_scene,
    perform("details.source_edit.exit"),
    perform(first_entity_row),
    assert_value(intensity, "80"),
    perform(second_entity_row),
    assert_value(intensity, "360"),
])
execute("reopen-and-create-scenes", [
    perform(first_entity_row),
    assert_value(intensity, "80"),
    perform(second_entity_row),
    assert_value(intensity, "360"),
    perform("status.save"),
    perform("command.103.menu"),
    *save_scene,
    perform("status.save"),
    perform("command.103.menu"),
    *save_scene,
])
first_scene = read(scene_folder / "Untitled.tscene")
second_scene = read(scene_folder / "Untitled 2.tscene")
assert first_scene["kind"] == second_scene["kind"] == "scene"
assert first_scene["id"] != second_scene["id"]
source_before_bindings = fixture_io.read(source_path)
first_layer = next(row["id"] for row in rows if row["name"] == "Circuit" and int(row["instance"]) == placements[0])
child = read(campus)["payload"]["graph"]["next_entity_id"]
execute("local-child-and-cross-placement-layer", [
    perform(first_entity_row),
    f"click\t{first_entity_row}\tright",
    perform("outliner.context.add_child"),
    perform("create.entity.empty"),
    perform("details.field.0", "set-value", "Shade"),
    perform(second_entity_row),
    perform("details.layer.member"),
    perform(f"details.layer.member.choice.{first_layer}"),
    perform("details.component.point-light.remove"),
    f"assert-missing\t{intensity}",
    *save_scene,
])
assert fixture_io.read(source_path) == source_before_bindings
graph = read(campus)["payload"]["graph"]
assert next(item for item in graph["entities"] if item["id"] == child)["name"] == "Shade"
assert sorted(graph["bindings"], key=lambda entry: entry["field"]) == [
    {"owner": {"entity": placements[1], "path": [{"scene": source_id, "entity": 2}]},
     "field": "/components/layer_membership/layer",
     "target": {"entity": placements[0], "path": [{"scene": source_id, "entity": 3}]}},
    {"owner": {"entity": child, "path": []}, "field": "/parent",
     "target": {"entity": placements[0], "path": [{"scene": source_id, "entity": 2}]}},
]
execute("restore-suppressed-component", [
    perform(f"outliner.entity.{child}"),
    "assert\tdetails.composition.local_child\tlabel\tLocal child · Lamp",
    perform(second_entity_row),
    f"assert-missing\t{intensity}",
    perform("details.composition.changes"),
    perform("override/components/light"),
    assert_value(intensity, "360"),
    f"assert\tdetails.layer.member\tlabel\tLamp #{placements[0]} · Circuit",
    *save_scene,
])
execute("revert-and-detach", [
    perform(first_entity_row),
    perform("details.composition.revert"),
    assert_value(intensity, "360"),
    perform(f"outliner.entity.{placements[0]}"),
    perform("details.composition.detach"),
    "assert-missing\tdetails.composition.source",
    f"assert-missing\t{first_entity_row}",
    *save_scene,
])
entities = read(campus)["payload"]["graph"]["entities"]
first_root = next(entity for entity in entities if entity["id"] == placements[0])
second_root = next(entity for entity in entities if entity["id"] == placements[1])
detached_source_root = next(entity for entity in entities if entity.get("parent") == placements[0])
detached_bulb = next(entity for entity in entities if entity.get("parent") == detached_source_root["id"] and entity["name"] == "Bulb")
assert "scene_instance" not in first_root
assert second_root["scene_instance"]["source"] == source_id
assert not second_root["scene_instance"].get("overrides")
assert math.isclose(detached_bulb["components"]["light"]["intensity"], 360)
assert next(entity for entity in entities if entity["id"] == child)["parent"] == detached_bulb["id"]
local_layer = next(entry["id"] for entry in entities if entry.get("parent") == detached_source_root["id"] and entry["name"] == "Circuit")
assert read(campus)["payload"]["graph"]["bindings"] == [
    {"owner": {"entity": placements[1], "path": [{"scene": source_id, "entity": 2}]},
     "field": "/components/layer_membership/layer", "target": {"entity": local_layer, "path": []}},
]
assert fixture_io.read(source_path) == source_before_bindings

# Remove the source member while the containing Scene still owns its
# connection, an attached child and a name override. Repair all three on reopen.
replacement = next(row["id"] for row in rows
                   if row["name"] == "Lamp" and row["origin"] == "linked-member" and int(row["instance"]) == placements[1])
wire = read(campus)["payload"]["graph"]["next_entity_id"]
execute("remove-source-member", [
    perform(second_entity_row),
    perform("details.field.0", "set-value", "Socket"),
    f"click\t{second_entity_row}\tright",
    perform("outliner.context.add_child"),
    perform("create.entity.empty"),
    perform("details.field.0", "set-value", "Wire"),
    *save_scene,
    perform(second_entity_row),
    perform("details.composition.edit_source_in_context"),
    f"click\t{second_entity_row}\tright",
    perform("outliner.context.delete"),
    *save_scene,
    perform("details.source_edit.exit"),
    f"assert-missing\t{second_entity_row}",
])
assert not any(item["id"] == 2 for item in read(source_path)["payload"]["graph"]["entities"])
missing = read(campus)["payload"]["graph"]
assert any(entry["owner"]["path"] == [{"scene": source_id, "entity": 2}] for entry in missing["bindings"])
execute("repair-on-reopen", [
    perform(f"outliner.entity.{placements[1]}"),
    perform("details.composition.repair"),
    perform("repair.0"),
    perform(f"repair.0.{replacement}"),
    "assert-missing\tdetails.composition.repair",
    perform("command.109"),
    "assert\tdetails.composition.repair\tenabled\ttrue",
    perform("command.110"),
    "assert-missing\tdetails.composition.repair",
    perform(f"outliner.entity.{replacement}"),
    assert_value("details.field.0", "Socket"),
    *save_scene,
])
repaired = read(campus)["payload"]["graph"]
address = {"entity": placements[1], "path": [{"scene": source_id, "entity": 1}]}
assert sorted(repaired["bindings"], key=lambda entry: entry["field"]) == [
    {"owner": address, "field": "/components/layer_membership/layer", "target": {"entity": local_layer, "path": []}},
    {"owner": {"entity": wire, "path": []}, "field": "/parent", "target": address},
]
assert read(source_path)["payload"]["graph"]["entities"][0]["name"] == "Lamp"

# A nested member has two different edit targets. Show which Scene will
# receive in-context overrides before the author enters that mode.
room = scene_folder / "Untitled.tscene"
building = scene_folder / "Untitled 2.tscene"
cli("--project", project, "--place-asset", source_id, "--open", room, "--save-scene", room)
cli("--project", project, "--place-asset", first_scene["id"], "--open", building, "--save-scene", building)
building_before = fixture_io.read(building)
lamp_before = fixture_io.read(source_path)
nested_rows = csv.DictReader(io.StringIO(cli("--open", building, "--list-entities")), delimiter="\t")
circuit, = [row["id"] for row in nested_rows if row["name"] == "Circuit" and row["origin"] == "linked-member"]
nested_row = f"outliner.entity.{circuit}"
owner = first_scene["name"]
execute("nested-source-context-ownership", [
    perform(nested_row),
    "assert\tdetails.composition.source\tlabel\tSource: Lamp",
    f"assert\tdetails.composition.edit_source_in_context\tlabel\tEdit {owner} in Context",
    f"click\t{nested_row}\tright",
    f"assert\toutliner.context.edit_source_in_context\tlabel\tEdit {owner} in Context",
    perform("outliner.context.edit_source_in_context"),
    f"assert\tdetails.source_edit\tlabel\tEditing source · {owner}",
    perform("details.field.0", "set-value", "Room circuit"),
    *save_scene,
    perform("details.source_edit.exit"),
    assert_value("details.field.0", "Room circuit"),
], scene=building)
assert fixture_io.read(building) == building_before
assert fixture_io.read(source_path) == lamp_before
placement, = [entity["scene_instance"] for entity in read(room)["payload"]["graph"]["entities"] if "scene_instance" in entity]
assert placement["source"] == source_id
override, = placement["overrides"]
assert override["properties"] == [{"property": "/name", "value": "Room circuit"}]
print("PASS Scene placement, source editing, local children, typed links, suppression, Repair, Revert, Detach and New Scene.", flush=True)
