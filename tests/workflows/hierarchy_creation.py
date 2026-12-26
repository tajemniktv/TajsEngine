"""Exercise native entity creation, parenting, undo, and persistence through the Windows editor."""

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
        print(text[-6500:], flush=True)
        result.check_returncode()
    assert any(line.startswith('{"op":"complete"') for line in text.splitlines()), output


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-hierarchy-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
project = run / "Project" / "Hierarchy.tproject"
initialized = subprocess.run([args.exe, "--project", project, "--init-project", "Entity hierarchy"],
                             env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                             capture_output=True, text=True, encoding="utf-8", timeout=50)
if initialized.returncode:
    raise RuntimeError(initialized.stdout + initialized.stderr)
level = project.parent / "Content" / "Scenes" / "Main.tscene"
initial = read(level)
parent = initial["payload"]["graph"]["next_entity_id"]
child = parent + 1
assets_before = set(fixture_io.paths(project.parent, "*.tasset"))

execute("create-and-history", [
    perform("outliner.root", "collapse"),
    "click\toutliner.entities\tright",
    "assert\toutliner.context.add\tenabled\ttrue",
    perform("outliner.context.add"),
    perform("create.entity.empty"),
    assert_value("details.field.0", "Empty Entity"),
    perform("details.field.0", "set-value", "Fixture parent"),
    perform("details.field.1", "set-value", "2"),
    perform("details.field.2", "set-value", "3"),
    perform("details.field.3", "set-value", "4"),
    f"click\toutliner.entity.{parent}\tright",
    "assert\toutliner.context.add_child\tenabled\ttrue",
    perform("outliner.context.add_child"),
    perform("create.entity.point-light"),
    assert_value("details.field.0", "Point Light"),
    *menu_command(109),
    f"assert-missing\toutliner.entity.{child}",
    *menu_command(110),
    f"assert\toutliner.entity.{child}\tlabel\tPoint Light",
    perform(f"outliner.entity.{child}"),
    assert_value("details.field.0", "Point Light"),
    *menu_command(101),
    perform(f"outliner.entity.{parent}", "add-to-selection"),
    # A narrowed hierarchy can hide part of a group without clearing it.
    perform("outliner.search", "set-value", "Point Light"),
    f"assert-missing\toutliner.entity.{parent}",
    "assert\toutliner.count\tlabel\t2 selected",
    perform("outliner.search", "set-value", ""),
    f"click\toutliner.entity.{child}\tright",
    "assert\toutliner.context.delete\tlabel\tDelete 2 entities",
    perform("outliner.context.delete"),
    f"assert-missing\toutliner.entity.{parent}",
    f"assert-missing\toutliner.entity.{child}",
    *menu_command(109),
    f"assert\toutliner.entity.{parent}\tlabel\tFixture parent",
    f"assert\toutliner.entity.{child}\tlabel\tPoint Light",
    perform(f"outliner.entity.{parent}", "select"),
    perform(f"outliner.entity.{parent}", "focus"),
    "key\tDown\tshift",
    f"click\toutliner.entity.{parent}\tright",
    perform("outliner.context.duplicate"),
    f"assert\toutliner.entity.{child + 2}\tlabel\tPoint Light",
    f"assert-missing\toutliner.entity.{child + 3}",
    *menu_command(109),
    "snapshot\tNative parent and child restored by redo",
])
authored = read(level)
entities = {item["id"]: item for item in authored["payload"]["graph"]["entities"]}
assert len(entities) == len(initial["payload"]["graph"]["entities"]) + 2, authored
assert entities[parent]["name"] == "Fixture parent" and not entities[parent].get("parent"), entities[parent]
assert entities[parent]["position"] == [2, 3, 4], entities[parent]
assert entities[child]["parent"] == parent and entities[child]["position"] == [0, 0, 0], entities[child]
assert entities[child]["components"]["light"]["kind"] == "point", entities[child]
assert not entities[parent].get("scene_instance") and not entities[child].get("scene_instance"), entities
assert set(fixture_io.paths(project.parent, "*.tasset")) == assets_before, "Creating an entity or light must not create an asset"
print("PASS creation: blank hierarchy Add, Add child at the parent's origin, selection, undo/redo, and save.", flush=True)

root_light = authored["payload"]["graph"]["next_entity_id"]
layer = root_light + 1
execute("reopen-and-root", [
    f"assert\toutliner.entity.{parent}\tlabel\tFixture parent",
    f"assert\toutliner.entity.{child}\tlabel\tPoint Light",
    perform(f"outliner.entity.{parent}"),
    assert_value("details.field.0", "Fixture parent"),
    perform("outliner.root", "collapse"),
    "click\toutliner.entities\tright",
    perform("outliner.context.add"),
    perform("create.entity.point-light"),
    assert_value("details.field.0", "Point Light"),
    *menu_command(101),
    "snapshot\tBlank hierarchy adds an independent root",
    perform("outliner.more"), perform("outliner.action.add"), perform("create.entity.data-layer"),
    perform("details.field.0", "set-value", "Night"),
    perform(f"outliner.entity.{parent}"),
    perform("details.layer.member"), perform(f"details.layer.member.choice.{layer}"),
    perform(f"outliner.entity.{layer}"),
    perform("details.layer.active"),
    assert_value(f"outliner.entity.{child}", "Inactive data layer"),
    *menu_command(109),
    assert_value(f"outliner.entity.{child}", "Visible in viewport"),
    *menu_command(110),
    assert_value(f"outliner.entity.{child}", "Inactive data layer"),
    *menu_command(101),
    "snapshot\tDisabled layer preserves its hierarchy",
])
authored = read(level)
entities = {item["id"]: item for item in authored["payload"]["graph"]["entities"]}
assert len(entities) == len(initial["payload"]["graph"]["entities"]) + 4, authored
assert entities[layer]["components"]["data_layer"]["active"] is False, entities[layer]
assert entities[parent]["components"]["layer_membership"]["layer"] == layer, entities[parent]
assert not entities[root_light].get("parent"), "Blank hierarchy creation must not inherit the current selection"
assert entities[root_light]["components"]["light"]["kind"] == "point", entities[root_light]
assert entities[child]["parent"] == parent and entities[child]["position"] == [0, 0, 0], entities[child]
assert set(fixture_io.paths(project.parent, "*.tasset")) == assets_before, "A root light must remain a native entity"
print("PASS reopen: saved ECS hierarchy and components survived reopening; blank Add ignored the selected parent.", flush=True)


files = [project.parent / "Content" / f"selection-{i}.txt" for i in range(3)]
files[0].parent.mkdir(exist_ok=True)
for path in files:
    path.write_text("fixture", encoding="utf-8")
destination = files[0].parent / "Moved"
destination.mkdir()
first, second, third = [f"content.path.{path.as_posix()}" for path in files]
execute("content-selection", [
    perform("command.126"),
    perform("content.asset_search", "set-value", "selection-"),
    perform(first, "focus"),
    "key\tA\tctrl",
    f"click\t{second}\tright",
    "assert\tbrowser.delete\tlabel\tDelete 3 items…",
    "key\tEscape",
    perform(first, "select"),
    perform(second, "add-to-selection"),
    f"click\t{first}\tright",
    "assert\tbrowser.delete\tlabel\tDelete 2 items…",
    "key\tEscape",
    f"click\t{third}\tright",
    "assert\tbrowser.rename\tenabled\ttrue",
    "key\tEscape",
    perform(first, "select"),
    perform(second, "add-to-selection"),
    perform("content.actions"),
    perform("browser.move"),
    perform("modal.asset_value", "set-value", str(destination)),
    perform("modal.apply"),
])
assert [path.exists() for path in files] == [False, False, True]
moved = [destination / path.name for path in files[:2]]
assert all(path.exists() for path in moved)
execute("content-delete", [
    perform("command.126"),
    perform("content.asset_search", "set-value", "selection-"),
    perform(f"content.path.{moved[0].as_posix()}", "select"),
    perform(f"content.path.{moved[1].as_posix()}", "add-to-selection"),
    f"click\tcontent.path.{moved[1].as_posix()}\tright",
    perform("browser.delete"),
    perform("modal.confirm"),
])
assert not any(path.exists() for path in moved) and files[2].exists()
print("PASS content: selected files moved and deleted together, leaving the unselected file intact.", flush=True)
