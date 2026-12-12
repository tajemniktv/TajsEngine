"""Exercise pending edits against the actual Windows Editor and reopen saved files."""
import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile
import uuid

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
adapter_options = parser.add_mutually_exclusive_group()
adapter_options.add_argument("--hardware", action="store_true", default=True, help="Use the default hardware adapter.")
adapter_options.add_argument("--warp", dest="hardware", action="store_false", help="Use WARP for diagnostics.")
parser.add_argument("--artifacts", type=Path, help="Write a new artifact directory instead of using the system temp folder.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-editor-audit-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
FIELD = "asset_inspector.material.roughness"

def read(path):
    return json.loads(path.read_bytes())

def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))

def execute(case, project, phase, steps):
    script = case / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = case / f"{phase}.jsonl"
    env = dict(os.environ, LOCALAPPDATA=str(case / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, *([] if args.hardware else ["--warp"]), "--ui-script", script],
                                env=env, stdout=log, stderr=subprocess.STDOUT, timeout=70)
    if result.returncode:
        print(output.read_text(encoding="utf-8", errors="replace")[-4500:])
        result.check_returncode()
    assert any(line.startswith('{"op":"complete"') for line in output.read_text(encoding="utf-8").splitlines()), output

def fixture(case):
    project = case / "Project" / "Materials.tproject"
    subprocess.run([args.exe, "--project", project, "--init-project", "Material save workflow"],
                   env=dict(os.environ, LOCALAPPDATA=str(case / "profile-cli")),
                   stdout=subprocess.DEVNULL, check=True, timeout=50)
    content = project.parent / "Content"
    paths = []
    for name in ("Editable surface", "Unchanged surface"):
        path = content / f"{name}.tasset"
        path.write_text(json.dumps({
            "schema_version": 2, "id": str(uuid.uuid4()), "kind": "material", "name": name, "revision": 1,
            "payload": {"shading_model": "pbr", "parameters": {"roughness": 0.5}},
        }), encoding="utf-8")
        paths.append(path)
    return project, content / "Scenes" / "Main.tscene", *paths

for variant, expected in (("docked", "0.27"), ("detached", "0.43")):
    case = run / variant
    project, level_path, material_path, sibling_path = fixture(case)
    sibling_bytes = sibling_path.read_bytes()
    material = read(material_path)
    entity = read(level_path)["payload"]["graph"]["entities"][0]["id"]
    tile = "content.asset." + material["id"]
    browse = [perform("command.126"), perform("content.asset_search", "set-value", material["name"])]
    open_material = [*browse, perform(tile)]
    steps = [perform(f"outliner.entity.{entity}"),
             perform("details.field.0", "set-value", "Unrelated dirty Level"),
             *browse,
             f"click\t{tile}",
             "assert\tdetails.field.0\tvalue\tUnrelated dirty Level",
             "assert-missing\tdetails.show_asset",
             f"assert-missing\t{FIELD}",
             perform(tile)]
    save = ["edit-activate", FIELD, expected, "status.save"]
    if variant == "detached":
        steps.append("drag\tdocument.tab.2\tworkspace.status")
        save.append(material["id"])
    steps.append("\t".join(save))
    if variant == "detached":
        steps.append(f"host\t{material['id']}")
    steps.extend([perform("command.101.menu"), "assert\tstatus.save\tlabel\tSaved", "snapshot\tAfter first Save"])
    execute(case, project, "first-save", steps)
    after = read(material_path)
    assert after["id"] == material["id"] and after["revision"] == material["revision"] + 1, after
    assert math.isclose(after["payload"]["parameters"]["roughness"], float(expected), abs_tol=1e-6), after
    assert read(level_path)["payload"]["graph"]["entities"][0]["name"] == "Unrelated dirty Level"
    saved_level_bytes = level_path.read_bytes()
    assert sibling_path.read_bytes() == sibling_bytes, "Save touched an unchanged Material"
    execute(case, project, "reopen", [
        *open_material,
        f"assert\t{FIELD}\tvalue\t{expected}",
        "snapshot\tMaterial value after reopening",
    ])
    print(f"PASS {variant}: Save All persisted {expected} and the dirty Level, leaving the unchanged Material alone.", flush=True)
    initial_saved_bytes = material_path.read_bytes()
    execute(case, project, "dirty-close", [
        *open_material,
        *(["drag\tdocument.tab.2\tworkspace.status",
           "\t".join(["edit-activate", FIELD, "0.62", "title.close", material["id"]]),
           "wait\t200"] if variant == "detached" else [f"edit-activate\t{FIELD}\t0.62\tdocument.close.2"]),
        "assert-missing\tmodal.title",
        "assert-missing\tdocument.tab.2",
        perform(tile),
        f"assert\t{FIELD}\tvalue\t0.62",
        f"assert\tdocument.tab.3\tlabel\t{material['name']} *",
    ])
    assert material_path.read_bytes() == initial_saved_bytes, "Closing a Material view wrote to disk"
    execute(case, project, "save-after-close", [
        *open_material,
        f"edit-activate\t{FIELD}\t0.68\tdocument.close.2",
        "assert-missing\tmodal.title",
        "assert-missing\tdocument.tab.2",
        perform("document.close.1"),
        "assert\tworkspace.no_document\tlabel\tProject overview",
        perform("status.save"), perform("command.101.menu"),
    ])
    closed = read(material_path)
    assert closed["id"] == after["id"] and closed["revision"] == after["revision"] + 1, closed
    assert math.isclose(closed["payload"]["parameters"]["roughness"], 0.68, abs_tol=1e-6), closed
    assert level_path.read_bytes() == saved_level_bytes and sibling_path.read_bytes() == sibling_bytes, "Close touched another document"
    print(f"PASS {variant}: Closing keeps the Material draft and Save All publishes the closed document.", flush=True)

case = run / "fiber"
project, _, material_path, _ = fixture(case)
material = read(material_path)
open_material = [perform("command.126"), perform("content.asset_search", "set-value", material["name"]),
                 perform("content.asset." + material["id"])]
model = "asset_inspector.shading"
longitudinal = "asset_inspector.material.hair_beta_m"
execute(case, project, "author", [
    *open_material,
    perform(model), perform("asset.shading.hair"),
    f"assert-missing\t{FIELD}",
    perform("asset_inspector.material.hair_absorption", "set-value", "0.5, 1, 2"),
    f"edit-activate\t{longitudinal}\t0.21\tstatus.save",
    perform("command.101.menu"),
])
saved = read(material_path)
parameters = saved["payload"]["parameters"]
assert saved["id"] == material["id"] and parameters["hair"] is True, saved
assert parameters["hair_absorption"] == [0.5, 1, 2] and math.isclose(parameters["hair_beta_m"], 0.21, abs_tol=1e-6), saved
execute(case, project, "reopen", [
    *open_material,
    f"assert\t{longitudinal}\tvalue\t0.21",
    perform(model), perform("asset.shading.surface"),
    f"assert-missing\t{longitudinal}",
    f"assert\t{FIELD}\tvalue\t0.5",
    perform(model), perform("asset.shading.hair"),
    f"assert\t{longitudinal}\tvalue\t0.21",
])
print("PASS fiber: changing models preserves both workflows and saves pending hair edits.", flush=True)

case = run / "cross-window"
project, level_path, material_path, _ = fixture(case)
material_bytes = material_path.read_bytes()
material = read(material_path)
entity = read(level_path)["payload"]["graph"]["entities"][0]["id"]
tile = "content.asset." + material["id"]
browse = [perform("command.126"), perform("content.asset_search", "set-value", material["name"])]
name = "Cross-window Undo leaves this edit intact"
def edit_other_host(value, button):
    return "\t".join(["edit-activate", FIELD, value, button, material["id"], "main"])

execute(case, project, "undo-and-save", [
    perform(f"outliner.entity.{entity}"),
    perform("details.field.0", "set-value", name),
    *browse,
    perform(tile),
    "assert\tstatus.save\tlabel\tUnsaved (1)",
    perform("status.save"),
    "assert\tcommand.101.menu\tenabled\ttrue",
    "assert\tcommand.102.menu\tenabled\tfalse",
    "assert\tcommand.600.menu\tenabled\tfalse",
    "key\tEscape",
    "drag\tdocument.tab.2\tworkspace.status",
    "assert-missing\tdocument.tab.2",
    perform("status.save"),
    "assert\tcommand.102.menu\tenabled\ttrue",
    "assert\tcommand.600.menu\tenabled\ttrue",
    edit_other_host("0.51", "command.109.menu"),
    f"assert\tdetails.field.0\tvalue\t{name}",
    perform("status.save"),
    perform("command.101.menu"),
])
assert material_path.read_bytes() == material_bytes, "Undo did not consume the pending Material edit before Save All"
assert read(level_path)["payload"]["graph"]["entities"][0]["name"] == name, "Undo changed the unrelated Level edit"
saved_level = level_path.read_bytes()
execute(case, project, "cancel-exit", [
    *browse,
    perform(tile),
    "drag\tdocument.tab.2\tworkspace.status",
    edit_other_host("0.52", "title.close"),
    "wait-for\tmodal.title\tlabel\tUnsaved changes",
    perform("modal.cancel"),
    "snapshot\tApplication exit cancelled",
])
assert material_path.read_bytes() == material_bytes, "Cancelling exit published the Material draft"
execute(case, project, "save-all", [
    *browse,
    perform(tile),
    "drag\tdocument.tab.2\tworkspace.status",
    perform("status.save"),
    edit_other_host("0.57", "command.659.menu"),
])
after = read(material_path)
assert after["id"] == material["id"] and after["revision"] == material["revision"] + 1, after
assert math.isclose(after["payload"]["parameters"]["roughness"], 0.57, abs_tol=1e-6), after
assert level_path.read_bytes() == saved_level, "Save All unexpectedly republished the unchanged Level"
print("PASS cross-window: command availability follows the active document, Undo consumes the detached pending edit first,"
      " application exit protects detached pending text, and Save All publishes it in the same cycle.", flush=True)

execute(case, project, "render-residency", [
    "assert-state\tresident_render_views\teq\t1",
    *browse,
    perform(tile),
    "wait\t1800",
    "assert-state\tresident_render_views\teq\t2",
    "wait\t4500",
    "assert-state\tresident_render_views\teq\t1",
    perform("document.tab.1"),
    "assert-state\tresident_render_views\teq\t2",
    "wait\t5600",
    "assert-state\tresident_render_views\teq\t1",
    perform("document.tab.2"),
    "wait\t1800",
    "assert-state\tresident_render_views\teq\t2",
    f"assert\t{FIELD}\tvalue\t0.57",
])
print("PASS render residency: inactive Scene and Material renderers release resources and recreate them on activation.", flush=True)
