"""Create primitives, assign and edit materials, rename built-ins, and reopen through the Windows editor."""

import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile


DEFAULT_MATERIAL = "bd12e3b0-7345-561b-aac2-f6871ca274cf"
SPHERE_MESH = "1131f99c-d0b9-5ef4-ac99-fbe404c9cf6c"
MATERIAL_SLOT = "details.mesh_component.material.0"
ROUGHNESS = "asset_inspector.material.roughness"
ALPHA_BLEND = "asset_inspector.material.alpha_blend"
OPACITY = "asset_inspector.material.opacity"
MASK_CUTOFF = "asset_inspector.material.alpha_cutoff"


def read(path):
    return json.loads(path.read_bytes())


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def assert_value(widget, value):
    return f"assert\t{widget}\tvalue\t{value}"


def menu_command(action):
    return [perform("command.100"), perform(f"command.{action}.menu")]


def add_primitive(key):
    return [perform("command.600"), perform("create.primitives"), perform(f"create.entity.{key}")]


def asset_records():
    return {item["id"]: (path, item) for path in project.parent.rglob("*.tasset") if (item := read(path))}


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, *([] if args.hardware else ["--warp"]), "--ui-script", script],
                                env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=130)
    text = output.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        lines = [line for line in text.splitlines() if not line.startswith('{"op":"snapshot"')]
        print("\n".join(lines[-12:])[-6500:], flush=True)
        result.check_returncode()
    assert any(line.startswith('{"op":"complete"') for line in text.splitlines()), output


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--hardware", action="store_true", help="Run the same workflow on the default hardware adapter.")
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-primitive-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
project = run / "Project" / "Primitives.tproject"
initialized = subprocess.run([args.exe, "--project", project, "--init-project", "Primitive authoring"],
                             env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                             capture_output=True, text=True, encoding="utf-8", timeout=50)
if initialized.returncode:
    raise RuntimeError(initialized.stdout + initialized.stderr)
level = project.parent / "Content" / "Levels" / "Main.tlevel"
initial = read(level)
first = initial["graph"]["next_entity_id"]
shapes = ["box", "column", "plane", "sphere", "cylinder", "cone"]
sphere = first + shapes.index("sphere")
child = first + len(shapes)
steps = []
for index, shape in enumerate(shapes):
    steps += [*add_primitive(shape),
              assert_value("details.field.0", shape.title()),
              f"assert\t{MATERIAL_SLOT}\tlabel\tDefault Surface"]
    if shape == "sphere":
        steps += [*menu_command(109), f"assert-missing\toutliner.entity.{sphere}",
                  *menu_command(110), f"assert\toutliner.entity.{sphere}\tlabel\tSphere",
                  assert_value("details.field.0", "Sphere")]
    steps += [perform("details.field.1", "set-value", f"{index * 2 - 5} m"),
              perform("details.field.3", "set-value", "0 m")]
steps += [f"click\toutliner.entity.{first}\tright", perform("outliner.context.add_child"),
          perform("create.primitives"), perform("create.entity.cone"),
          assert_value("details.field.0", "Cone"), *menu_command(101),
          "snapshot\tPrimitive creation and material slots"]
execute("create-and-history", steps)
authored = read(level)
entities = {entity["id"]: entity for entity in authored["graph"]["entities"]}
assert len(entities) == len(initial["graph"]["entities"]) + len(shapes) + 1, authored
for index, shape in enumerate(shapes):
    entity = entities[first + index]
    assert entity["name"] == shape.title() and not entity.get("parent"), entity
    assert "static_mesh" in entity["components"] and not entity.get("composition"), entity
assert entities[child]["parent"] == first and entities[child]["position"] == [0, 0, 0], entities[child]
records = asset_records()
assert len(records) == len(shapes) + 1, records
assert records[DEFAULT_MATERIAL][1]["kind"] == "material", records[DEFAULT_MATERIAL]
for _, record in records.values():
    if record["kind"] == "static_mesh":
        assert record["payload"]["material_slots"][0]["material"] == DEFAULT_MATERIAL, record
print("PASS creation: six primitive types, automatic selection, child placement, undo/redo, shared material, and Save.", flush=True)

execute("edit-and-assign-materials", [
    perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"),
    assert_value(ROUGHNESS, "0.5"),
    assert_value(ALPHA_BLEND, "Off"), f"assert\t{OPACITY}\tenabled\tfalse",
    perform(ALPHA_BLEND), f"assert\t{OPACITY}\tenabled\ttrue",
    perform(OPACITY, "set-value", "0.35"), perform(MASK_CUTOFF, "set-value", "0.2"),
    perform(ALPHA_BLEND), assert_value(ALPHA_BLEND, "Off"), f"assert\t{OPACITY}\tenabled\ttrue",
    perform(MASK_CUTOFF, "set-value", "0"), f"assert\t{OPACITY}\tenabled\tfalse",
    perform(ALPHA_BLEND), assert_value(OPACITY, "0.35"),
    perform(OPACITY, "set-value", "1"), perform(ALPHA_BLEND), f"assert\t{OPACITY}\tenabled\tfalse",
    f"edit-activate\t{ROUGHNESS}\t0.64\tcommand.101",
    perform("document.tab.1"),
    perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform("asset.choice.create_slot_instance"),
    "edit-activate\tmodal.asset_value\tSphere finish\tmodal.apply",
    f"assert\t{MATERIAL_SLOT}\tlabel\tSphere finish",
    perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"),
    assert_value(ROUGHNESS, "0.64"),
    f"edit-activate\t{ROUGHNESS}\t0.18\tcommand.101",
    perform("document.tab.1"), *menu_command(101),
    "snapshot\tAssigned material instance returns to the Level",
])
records = asset_records()
instance = next(record for _, record in records.values() if record["name"] == "Sphere finish")
assert instance["kind"] == "material_instance" and instance["payload"]["parent"] == DEFAULT_MATERIAL, instance
assert math.isclose(instance["payload"]["overrides"]["roughness"], .18, abs_tol=1e-6), instance
assert math.isclose(records[DEFAULT_MATERIAL][1]["payload"]["parameters"]["roughness"], .64, abs_tol=1e-6)
authored = read(level)
entities = {entity["id"]: entity for entity in authored["graph"]["entities"]}
assert entities[sphere]["components"]["static_mesh"]["materials"]["surface"] == instance["id"], entities[sphere]
assert all(not entities[first + index]["components"]["static_mesh"].get("materials")
           for index, shape in enumerate(shapes) if shape != "sphere"), entities
print("PASS material authoring: edit the shared default, create and assign an instance, save each, and retain entity-only assignment.", flush=True)

capsule = authored["graph"]["next_entity_id"]
second_sphere = capsule + 1
execute("rename-and-reuse", [
    perform("command.126"), perform("content.asset_search", "set-value", "Default Surface"),
    f"click\tcontent.asset.{DEFAULT_MATERIAL}\tright", perform("asset.rename"),
    "edit-activate\tmodal.asset_value\tWorkshop Surface\tmodal.apply",
    perform("content.asset_search", "set-value", "Sphere"),
    f"click\tcontent.asset.{SPHERE_MESH}\tright", perform("asset.rename"),
    "edit-activate\tmodal.asset_value\tRound Form\tmodal.apply",
    *add_primitive("capsule"), assert_value("details.field.0", "Capsule"),
    f"assert\t{MATERIAL_SLOT}\tlabel\tWorkshop Surface",
    *add_primitive("sphere"), assert_value("details.field.0", "Sphere"),
    "assert\tdetails.mesh_component.open\tlabel\tRound Form",
    f"assert\t{MATERIAL_SLOT}\tlabel\tWorkshop Surface",
    *menu_command(101),
    "snapshot\tRenamed built-ins reused by new entities",
])
records = asset_records()
assert len(records) == len(shapes) + 3, records
assert records[DEFAULT_MATERIAL][1]["name"] == "Workshop Surface", records[DEFAULT_MATERIAL]
assert records[SPHERE_MESH][1]["name"] == "Round Form", records[SPHERE_MESH]
entities = {entity["id"]: entity for entity in read(level)["graph"]["entities"]}
assert entities[second_sphere]["components"]["static_mesh"]["mesh"] == SPHERE_MESH, entities[second_sphere]
assert not entities[second_sphere]["components"]["static_mesh"].get("materials"), entities[second_sphere]
assert entities[capsule]["name"] == "Capsule" and entities[capsule]["position"][1] >= 1, entities[capsule]
print("PASS reuse: renaming shared material and geometry keeps their identities; new shapes and placements create no redundant defaults.", flush=True)

execute("reopen", [
    perform(f"outliner.entity.{sphere}"), f"assert\t{MATERIAL_SLOT}\tlabel\tSphere finish",
    perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"), assert_value(ROUGHNESS, "0.18"),
    perform("document.tab.1"),
    perform(f"outliner.entity.{second_sphere}"), "assert\tdetails.mesh_component.open\tlabel\tRound Form",
    f"assert\t{MATERIAL_SLOT}\tlabel\tWorkshop Surface",
    perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"), assert_value(ROUGHNESS, "0.64"),
    "snapshot\tSaved primitive materials after reopening",
])
print("PASS reopen: renamed geometry, the shared default, and the entity material instance remain editable with saved values.", flush=True)

instance_tile = f"content.asset.{instance['id']}"
execute("drag-material", [
    perform(f"outliner.entity.{second_sphere}"),
    perform("command.126"), perform("content.asset_search", "set-value", "Sphere finish"),
    f"pointer\tdown\t{instance_tile}\t0.5\t0.5",
    f"pointer\tmove\t{MATERIAL_SLOT}\t0.5\t0.5",
    "assert\tstatus.save\tlabel\tSaved",
    f"assert\t{MATERIAL_SLOT}\tlabel\tWorkshop Surface",
    "key\tEscape",
    "assert\tstatus.save\tlabel\tSaved",
    f"assert\t{MATERIAL_SLOT}\tlabel\tWorkshop Surface",
    f"drag\t{instance_tile}\t{MATERIAL_SLOT}",
    "assert\tstatus.save\tlabel\tUnsaved (1)",
    f"assert\t{MATERIAL_SLOT}\tlabel\tSphere finish",
    *menu_command(109),
    "assert\tstatus.save\tlabel\tSaved",
    f"assert\t{MATERIAL_SLOT}\tlabel\tWorkshop Surface",
])
print("PASS material drag: hovering and canceling leave the Level saved, and a drop commits one undoable edit.", flush=True)
