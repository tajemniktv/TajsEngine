"""Create primitives, assign and edit materials, duplicate read-only built-ins, and reopen through the Windows editor."""

import project_fixture as fixture_io
import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile


DEFAULT_MATERIAL = "54414a53-454e-0001-8001-000000000001"
SPHERE_MESH = "54414a53-454e-0001-8001-000000000104"
MATERIAL_SLOT = "details.mesh_component.material.0"
ROUGHNESS = "asset_inspector.material.roughness"
ALPHA_BLEND = "asset_inspector.material.alpha_blend"
OPACITY = "asset_inspector.material.opacity"
MASK_CUTOFF = "asset_inspector.material.alpha_cutoff"


def read(path):
    return json.loads(fixture_io.read(path))


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def assert_value(widget, value):
    return f"assert\t{widget}\tvalue\t{value}"


def menu_command(action):
    return [perform("status.save"), perform(f"command.{action}.menu")]


def add_primitive(key):
    return [perform("outliner.more"), perform("outliner.action.add"), perform("create.primitives"), perform(f"create.entity.{key}")]


def asset_records():
    return {item["id"]: (path, item) for path in fixture_io.paths(project.parent, "*.tasset") if (item := read(path))}


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, "--ui-script", script],
                                env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=130)
    text = output.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        lines = [line for line in text.splitlines() if not line.startswith('{"op":"snapshot"')]
        print("\n".join(lines[-12:])[-6500:], flush=True)
        result.check_returncode()
    assert any(line.startswith('{"op":"complete"') for line in text.splitlines()), output


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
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
level = project.parent / "Content" / "Scenes" / "Main.tscene"
initial = read(level)
first = initial["payload"]["graph"]["next_entity_id"]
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
    steps += [perform("details.field.1", "set-value", f"{index * 2 - 5}"),
              perform("details.field.3", "set-value", "0")]
steps += [f"click\toutliner.entity.{first}\tright", perform("outliner.context.add_child"),
          perform("create.primitives"), perform("create.entity.cone"),
          assert_value("details.field.0", "Cone"), *menu_command(101),
          "snapshot\tPrimitive creation and material slots"]
execute("create-and-history", steps)
authored = read(level)
entities = {entity["id"]: entity for entity in authored["payload"]["graph"]["entities"]}
assert len(entities) == len(initial["payload"]["graph"]["entities"]) + len(shapes) + 1, authored
for index, shape in enumerate(shapes):
    entity = entities[first + index]
    assert entity["name"] == shape.title() and not entity.get("parent"), entity
    assert "static_mesh" in entity["components"] and not entity.get("scene_instance"), entity
assert entities[child]["parent"] == first and entities[child]["position"] == [0, 0, 0], entities[child]
records = asset_records()
assert not records, records
assert entities[sphere]["components"]["static_mesh"]["mesh"] == SPHERE_MESH
print("PASS creation: six primitive types, automatic selection, child placement, undo/redo, shared material, and Save.", flush=True)

execute("explicit-duplicates", [
    perform("command.126"), perform("content.options"), perform("content.namespace"),
    perform("content.asset_search", "set-value", "Sphere"),
    f"click\tcontent.asset.{SPHERE_MESH}\tright", "assert-missing\tasset.rename", "assert-missing\tasset.delete",
    perform("asset.duplicate"), "edit-activate\tmodal.asset_value\tWorkshop Sphere\tmodal.apply",
    perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"),
    "assert\tasset_inspector.engine\tlabel\tEngine Content · Read-only", f"assert-missing\t{ROUGHNESS}",
    perform("asset_inspector.engine.duplicate"), "edit-activate\tmodal.asset_value\tProject Finish\tmodal.apply",
    # Both duplicates are independent of the Scene.
    *menu_command(101), "assert\tstatus.save\tlabel\tUnsaved (2)",
    *menu_command(659), "assert\tstatus.save\tlabel\tSaved"
])
records = asset_records()
assert len(records) == 2 and DEFAULT_MATERIAL not in records and SPHERE_MESH not in records, records
copy_material = next(record["id"] for _,record in records.values() if record["name"] == "Project Finish")
copy_mesh = next(record["id"] for _,record in records.values() if record["name"] == "Workshop Sphere")
assert records[copy_mesh][1]["payload"]["material_slots"][0]["material"] == DEFAULT_MATERIAL
execute("edit-and-assign-materials", [
    perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform(f"asset.choice.{copy_material}"),
    perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"),
    assert_value(ROUGHNESS, "0.5"),
    assert_value(ALPHA_BLEND, "Off"), f"assert\t{OPACITY}\tenabled\tfalse",
    perform(ALPHA_BLEND), f"assert\t{OPACITY}\tenabled\ttrue",
    perform(OPACITY, "set-value", "0.35"), perform(MASK_CUTOFF, "set-value", "0.2"),
    perform(ALPHA_BLEND), assert_value(ALPHA_BLEND, "Off"), f"assert\t{OPACITY}\tenabled\ttrue",
    perform(MASK_CUTOFF, "set-value", "0"), f"assert\t{OPACITY}\tenabled\tfalse",
    perform(ALPHA_BLEND), assert_value(OPACITY, "0.35"),
    perform(OPACITY, "set-value", "1"), perform(ALPHA_BLEND), f"assert\t{OPACITY}\tenabled\tfalse",
    f"edit-activate\t{ROUGHNESS}\t0.64\tstatus.save", perform("command.101.menu"),
    perform("document.tab.1"),
    perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform("asset.choice.create_slot_instance"),
    "edit-activate\tmodal.asset_value\tSphere finish\tmodal.apply",
    f"assert\t{MATERIAL_SLOT}\tlabel\tSphere finish",
    perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"),
    assert_value(ROUGHNESS, "0.64"),
    f"edit-activate\t{ROUGHNESS}\t0.18\tstatus.save", perform("command.101.menu"),
    perform("document.tab.1"), *menu_command(101),
    "snapshot\tAssigned material instance returns to the Level",
])
records = asset_records()
instance = next(record for _, record in records.values() if record["name"] == "Sphere finish")
assert instance["kind"] == "material_instance" and instance["payload"]["parent"] == copy_material, instance
assert math.isclose(instance["payload"]["overrides"]["roughness"], .18, abs_tol=1e-6), instance
assert math.isclose(records[copy_material][1]["payload"]["parameters"]["roughness"], .64, abs_tol=1e-6)
authored = read(level)
entities = {entity["id"]: entity for entity in authored["payload"]["graph"]["entities"]}
assert entities[sphere]["components"]["static_mesh"]["materials"]["surface"] == instance["id"], entities[sphere]
assert all(not entities[first + index]["components"]["static_mesh"].get("materials")
           for index, shape in enumerate(shapes) if shape != "sphere"), entities
print("PASS material authoring: edit the explicit copy, create and assign an instance, save each, and retain entity-only assignment.", flush=True)

capsule = authored["payload"]["graph"]["next_entity_id"]
second_sphere = capsule + 1
execute("rename-and-reuse", [
    perform("command.126"), perform("content.asset_search", "set-value", "Project Finish"),
    f"click\tcontent.asset.{copy_material}\tright", perform("asset.rename"),
    "edit-activate\tmodal.asset_value\tWorkshop Surface\tmodal.apply",
    perform("content.asset_search", "set-value", "Sphere"),
    f"click\tcontent.asset.{copy_mesh}\tright", perform("asset.rename"),
    "edit-activate\tmodal.asset_value\tRound Form\tmodal.apply",
    *add_primitive("capsule"), assert_value("details.field.0", "Capsule"),
    f"assert\t{MATERIAL_SLOT}\tlabel\tDefault Surface",
    *add_primitive("sphere"), assert_value("details.field.0", "Sphere"),
    "assert\tdetails.mesh_component.open\tlabel\tSphere",
    f"assert\t{MATERIAL_SLOT}\tlabel\tDefault Surface",
    perform("details.mesh_component.change"),perform(f"asset.choice.{copy_mesh}"),
    perform(MATERIAL_SLOT), perform(f"asset.choice.{copy_material}"),
    "assert\tdetails.mesh_component.open\tlabel\tRound Form",
    f"assert\t{MATERIAL_SLOT}\tlabel\tWorkshop Surface",
    *menu_command(659),
    "snapshot\tExplicitly selected project copies",
])
records = asset_records()
assert len(records) == 3, records
assert records[copy_material][1]["name"] == "Workshop Surface", records[copy_material]
assert records[copy_mesh][1]["name"] == "Round Form", records[copy_mesh]
entities = {entity["id"]: entity for entity in read(level)["payload"]["graph"]["entities"]}
assert entities[second_sphere]["components"]["static_mesh"]["mesh"] == copy_mesh, entities[second_sphere]
assert entities[second_sphere]["components"]["static_mesh"]["materials"]["surface"] == copy_material, entities[second_sphere]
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

# The direct parent overrides roughness, but the base still supplies metallic.
# Resetting the leaf must reveal the middle value and its author together.
inspect_sources = [
    perform(MATERIAL_SLOT), perform("asset.choice.inspect_material"),
    perform("asset_inspector.sources"),
    "assert\tasset_inspector.chain\tlabel\tWorkshop Surface → Sphere finish → Wet finish",
    "assert\tasset_inspector.scattering_model.source\tlabel\tFrom Workshop Surface",
    "assert\tasset_inspector.material.metallic.source\tlabel\tFrom Workshop Surface",
    f"assert\t{ROUGHNESS}.source\tlabel\tFrom Sphere finish", assert_value(ROUGHNESS, "0.18"),
]
execute("material-sources", [
    perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform("asset.choice.create_slot_instance"),
    "edit-activate\tmodal.asset_value\tWet finish\tmodal.apply",
    *inspect_sources,
    perform("asset_inspector.scattering_model"), perform("asset.scattering_model.surface"),
    "assert\tasset_inspector.scattering_model.source\tlabel\tLocal override",
    perform("asset_inspector.scattering_model.reset"),
    "assert\tasset_inspector.scattering_model.source\tlabel\tFrom Workshop Surface",
    perform(ROUGHNESS, "set-value", "0.42"), assert_value(ROUGHNESS, "0.42"),
    f"assert\t{ROUGHNESS}.source\tlabel\tLocal override",
    perform(ROUGHNESS + ".reset"), assert_value(ROUGHNESS, "0.18"),
    f"assert\t{ROUGHNESS}.source\tlabel\tFrom Sphere finish",
    *menu_command(659),
])
execute("reopen-material-sources", [perform(f"outliner.entity.{sphere}"), *inspect_sources])
print("PASS material sources: the resolved chain and individual field sources follow overrides, reset and reopen.", flush=True)

open_material = [perform(f"outliner.entity.{sphere}"), perform(MATERIAL_SLOT), perform("asset.choice.inspect_material")]
preview_ready = "wait-for\tasset_document.preview\tvalue\tReady\t20000"
execute("material-preview", [
    *open_material, preview_ready,
    "assert\tasset_inspector.preview_mesh\tlabel\tPreview  Sphere",
    perform("asset_inspector.preview_mesh"), perform("asset.choice.54414a53-454e-0001-8001-000000000103"),
    "assert\tasset_inspector.preview_mesh\tlabel\tPreview  Plane", preview_ready,
    perform("asset_inspector.preview_mesh"), perform("asset.choice.preview_sphere"),
    "assert\tasset_inspector.preview_mesh\tlabel\tPreview  Sphere",
    perform("asset_inspector.preview_mesh"), perform(f"asset.choice.{copy_mesh}"),
    "assert\tasset_inspector.preview_mesh\tlabel\tPreview  Round Form", preview_ready,
    perform("asset_inspector.preview_light"), assert_value("asset_inspector.preview_light", "On"), preview_ready,
])
execute("reopen-material-preview", [
    *open_material, assert_value("asset_inspector.preview_light", "Off"),
    "assert\tasset_inspector.preview_mesh\tlabel\tPreview  Sphere",
])
