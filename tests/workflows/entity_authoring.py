"""Exercise entity keyboard commands, component editing, reveal, and history in the Windows editor."""

import project_fixture as fixture_io
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def read(path):
    return json.loads(fixture_io.read(path))


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def assert_value(widget, value):
    return f"assert\t{widget}\tvalue\t{value}"


def menu_command(action):
    return [perform("status.save"), perform(f"command.{action}.menu")]


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, "--ui-script", script],
                                env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=85)
    text = output.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        lines = [line for line in text.splitlines() if not line.startswith('{"op":"snapshot"')]
        print("\n".join(lines[-12:])[-6500:], flush=True)
        result.check_returncode()
    events = [json.loads(line) for line in text.splitlines() if line.startswith('{"op":')]
    assert any(event["op"] == "complete" for event in events), output
    return {event["label"]: event["nodes"] for event in events if event["op"] == "snapshot"}


def assert_revealed(nodes, widget):
    by_id = {node["id"]: node for node in nodes}
    x, y, width, height = by_id[widget]["bounds"]
    px, py, pw, ph = by_id["outliner.entities"]["bounds"]
    assert width > 0 and height > 0, by_id[widget]
    assert x >= px and y >= py and x + width <= px + pw + 1 and y + height <= py + ph + 1, by_id[widget]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-entity-authoring-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
project = run / "Project" / "Authoring.tproject"
initialized = subprocess.run([args.exe, "--project", project, "--init-project", "Entity authoring"],
                             env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                             capture_output=True, text=True, encoding="utf-8", timeout=50)
if initialized.returncode:
    raise RuntimeError(initialized.stdout + initialized.stderr)
level = project.parent / "Content" / "Scenes" / "Main.tscene"
initial = read(level)
root = initial["payload"]["graph"]["next_entity_id"]
child = root + 1
initial["payload"]["graph"]["entities"].extend([
    {"id": root, "name": "Rig", "position": [2, 3, 4], "components": {}},
    {"id": child, "name": "Bulb", "parent": root, "position": [0, 2, 0],
     "components": {"light": {"kind": "point", "intensity": 120}}},
])
# Enough rows to make a newly appended duplicate start outside the visible range.
for entity in range(child + 1, child + 53):
    initial["payload"]["graph"]["entities"].append({"id": entity, "name": f"Spacer {entity}", "components": {}})
duplicate = child + 53
duplicate_child = duplicate + 1
initial["payload"]["graph"]["next_entity_id"] = duplicate
fixture_io.seed(level, json.dumps(initial, indent=2) + "\n")
assets_before = set(fixture_io.paths(project.parent, "*.tasset"))

snapshots = execute("duplicate-and-components", [
    perform(f"outliner.entity.{root}"),
    perform(f"outliner.entity.{root}", "focus"),
    "key\tD\tctrl",
    assert_value("details.field.0", "Rig Copy"),
    f"assert\toutliner.entity.{duplicate}\tfocused\ttrue",
    "snapshot\tDuplicate revealed after virtualized rows",
    perform("status.save"),
    # A background row must not edit the graph while an overlay is open.
    "key\tD\tctrl",
    "key\tF2",
    "key\tDelete",
    assert_value("details.field.0", "Rig Copy"),
    perform("command.109.menu"),
    "assert-missing\tdetails.field.0",
    f"assert-missing\toutliner.entity.{duplicate}",
    *menu_command(110),
    assert_value("details.field.0", "Rig Copy"),
    perform(f"outliner.entity.{duplicate}", "focus"),
    "key\tF2",
    "assert\tdetails.field.0\tfocused\ttrue",
    "key\tBackspace",
    assert_value("details.field.0", ""),
    "edit-activate\tdetails.field.0\tWorklight Rig\tdetails.components.add",
    perform("component.add.point-light"),
    assert_value("details.field.0", "Worklight Rig"),
    perform("details.field.7", "set-value", "321"),
    f"assert-missing\toutliner.component.{duplicate}.point-light",
    perform("details.component.point-light.actions"), perform("component.copy"),
    perform("details.component.point-light.actions"), perform("component.reset"),
    assert_value("details.field.7","120"),
    perform("details.component.point-light.actions"), perform("component.paste"),
    assert_value("details.field.7", "321"),
    perform("details.component.point-light.remove"),
    f"assert\toutliner.entity.{duplicate}\tlabel\tWorklight Rig",
    "assert-missing\tdetails.field.7",
    *menu_command(109),
    assert_value("details.field.7", "321"),
    *menu_command(110),
    f"assert-missing\toutliner.component.{duplicate}.point-light",
    *menu_command(109),
    f"click\toutliner.entity.{duplicate}\tright",
    "assert-missing\toutliner.context.add_component",
    "key\tEscape",
    perform("details.components.add"),
    perform("component.add.camera"),
    assert_value("details.field.0", "Worklight Rig"),
    perform("outliner.search", "set-value", "Worklight"),
    perform(f"outliner.entity.{duplicate}"),
    assert_value("outliner.search", "Worklight"),
    perform("details.field.1", "set-value", "2"),
    assert_value("outliner.search", "Worklight"),
    perform("outliner.search", "set-value", "No such fixture"),
    "assert\toutliner.empty\tlabel\tNo matching objects",
    perform("outliner.root", "collapse"),
    "click\toutliner.entities\tright",
    perform("outliner.context.add"),
    perform("create.entity.point-light"),
    assert_value("details.field.0", "Point Light"),
    assert_value("outliner.search", ""),
    "snapshot\tCreation revealed through excluding search and collapsed root",
    *menu_command(101),
])
assert_revealed(snapshots["Duplicate revealed after virtualized rows"], f"outliner.entity.{duplicate}")
authored = read(level)
entities = {item["id"]: item for item in authored["payload"]["graph"]["entities"]}
created = next(item["id"] for item in entities.values() if item["name"] == "Point Light")
assert_revealed(snapshots["Creation revealed through excluding search and collapsed root"], f"outliner.entity.{created}")
assert len(entities) == len(initial["payload"]["graph"]["entities"]) + 3, authored
assert entities[duplicate]["name"] == "Worklight Rig", entities[duplicate]
assert entities[duplicate]["position"] == entities[root]["position"] == [2, 3, 4], entities
assert entities[duplicate]["components"]["light"]["intensity"] == 321, entities[duplicate]
assert "camera" in entities[duplicate]["components"], entities[duplicate]
assert entities[duplicate_child]["parent"] == duplicate, entities[duplicate_child]
assert entities[duplicate_child]["position"] == entities[child]["position"] == [0, 2, 0], entities
assert entities[duplicate_child]["components"] == entities[child]["components"], entities
assert entities[created]["components"]["light"]["kind"] == "point", entities[created]
assert not entities[created].get("parent"), entities[created]
assert set(fixture_io.paths(project.parent, "*.tasset")) == assets_before, "Entity authoring must not manufacture assets"
print("PASS duplicate/components: Ctrl+D, one-step undo/redo, F2 selection, pending rename, component attach/remove, and reveal.", flush=True)

execute("delete-parent-and-reopen", [
    perform(f"outliner.entity.{root}"),
    assert_value("details.field.0", "Rig"),
    perform(f"outliner.entity.{root}", "focus"),
    "key\tDelete",
    f"assert-missing\toutliner.entity.{root}",
    perform(f"outliner.entity.{child}"),
    assert_value("details.field.1", "2"),
    assert_value("details.field.2", "5"),
    assert_value("details.field.3", "4"),
    *menu_command(109),
    f"assert\toutliner.entity.{root}\tlabel\tRig",
    perform(f"outliner.entity.{child}"),
    assert_value("details.field.1", "0"),
    assert_value("details.field.2", "2"),
    assert_value("details.field.3", "0"),
    *menu_command(110),
    f"assert-missing\toutliner.entity.{root}",
    *menu_command(101),
    "snapshot\tParent deletion preserved the child world transform",
])
entities = {item["id"]: item for item in read(level)["payload"]["graph"]["entities"]}
assert root not in entities and not entities[child].get("parent"), entities[child]
assert entities[child]["position"] == [2, 5, 4], entities[child]
assert entities[duplicate_child]["parent"] == duplicate and entities[duplicate_child]["position"] == [0, 2, 0], entities[duplicate_child]
assert entities[duplicate]["components"]["light"]["intensity"] == 321, entities[duplicate]
print("PASS deletion/reopen: saved duplicate survived reopening; Delete kept children in place, with reversible hierarchy history.", flush=True)
