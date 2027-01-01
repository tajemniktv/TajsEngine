"""Exercise pending edits against the actual Windows Editor and reopen saved files."""
import project_fixture as fixture_io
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
parser.add_argument("--artifacts", type=Path, help="Write a new artifact directory instead of using the system temp folder.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-editor-audit-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
FIELD = "asset_inspector.material.roughness"

def read(path):
    return json.loads(fixture_io.read(path))

def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))

def execute(case, project, phase, steps):
    script = case / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = case / f"{phase}.jsonl"
    env = dict(os.environ, LOCALAPPDATA=str(case / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, "--ui-script", script],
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
        fixture_io.seed(path, json.dumps({
            "schema_version": 2, "id": str(uuid.uuid4()), "kind": "material", "name": name, "revision": 1,
            "payload": {"shading_model": "pbr", "parameters": {"roughness": 0.5}},
        }))
        paths.append(path)
    return project, content / "Scenes" / "Main.tscene", *paths

# DESIGN.md, Saving and undo. Always leave a newer action in a different
# document. Following the project tail would pass a simple edit/undo pair.
case = run / "scoped"
project, level_path, material_path, sibling_path = fixture(case)
original = read(level_path)["payload"]["graph"]["entities"][0]
material_bytes = fixture_io.read(material_path)
material = read(material_path)
sibling = read(sibling_path)
select_entity = perform(f"outliner.entity.{original['id']}")
scene_tab = perform("document.tab.1")
material_tab = perform("document.tab.2")
open_material = [perform("command.126"), perform("content.asset_search", "set-value", material["name"]),
                 perform("content.asset." + material["id"])]
edit_scene = [select_entity, perform("details.field.0", "set-value", "Edited camera")]
edit_material = perform(FIELD, "set-value", "0.37")
open_history = [perform("status.save"), perform("command.671.menu")]
execute(case, project, "scope", [
    *edit_scene, *open_material, edit_material, scene_tab,
    # The older Scene action is review-only in the project stack. Explicitly
    # switching to its document makes that same action eligible for Undo.
    *open_history,
    "assert\thistory.undo\tlabel\tUndo (2)",
    "assert\thistory.review.title\tlabel\tEdit Material · Editable surface",
    perform("history.review.search", "set-value", "Main"),
    "assert\thistory.review.title\tlabel\tRename entity",
    "assert\thistory.apply\tenabled\tfalse",
    perform("history.document"),
    "assert\thistory.undo\tlabel\tUndo (1)",
    "assert\thistory.review.detail\tlabel\tMain",
    "assert\thistory.apply\tenabled\ttrue", perform("history.apply"),
    f"assert\tdetails.field.0\tvalue\t{original['name']}",
    *open_history, perform("history.document"), perform("history.redo"),
    "assert\thistory.review.detail\tlabel\tMain", perform("history.apply"),
    "assert\tdetails.field.0\tvalue\tEdited camera",
    "key\tZ\tctrl",
    f"assert\tdetails.field.0\tvalue\t{original['name']}",
    material_tab, f"assert\t{FIELD}\tvalue\t0.37",
    perform("status.save"), perform("command.109.menu"),
    f"assert\t{FIELD}\tvalue\t0.5",
    scene_tab, "key\tY\tctrl",
    "assert\tdetails.field.0\tvalue\tEdited camera",
    material_tab, f"assert\t{FIELD}\tvalue\t0.5",
    perform("status.save"), perform("command.110.menu"),
    f"assert\t{FIELD}\tvalue\t0.37",
    scene_tab,
    perform("content.asset_search", "set-value", sibling["name"]), perform("content.asset." + sibling["id"]),
    perform("status.save"),
    "assert\tcommand.669.menu\tlabel\tUndo Project Action · Edit Material · Editable surface",
    "assert\tcommand.109.menu\tenabled\tfalse", "assert\tcommand.110.menu\tenabled\tfalse", "key\tEscape",
    scene_tab, "key\tS\tctrl",
    material_tab, f"assert\t{FIELD}\tvalue\t0.37",
    "assert\tstatus.save\tlabel\tUnsaved (1)",
])
assert fixture_io.read(material_path) == material_bytes, "Scene Save published an independent Material"
assert read(level_path)["payload"]["graph"]["entities"][0]["name"] == "Edited camera"
execute(case, project, "scope-reopen", [
    select_entity, "assert\tdetails.field.0\tvalue\tEdited camera",
    *open_material, f"assert\t{FIELD}\tvalue\t0.5",
    perform("status.save"), "assert\tcommand.109.menu\tenabled\tfalse",
    perform("command.671.menu"), "assert\thistory.empty\tlabel\tNothing to undo",
    "assert\thistory.apply\tenabled\tfalse", "key\tEscape", "assert-missing\tmodal.title",
])

saved_scene = fixture_io.read(level_path)
subprocess.run([args.exe, "--project", project, "--set-render-setting", "lighting_transport", "path",
                "--set-render-setting", "path_sample_limit", "5"],
               env=dict(os.environ, LOCALAPPDATA=str(case / "profile-cli")), check=True, timeout=50)
samples = "project.render.path_sample_limit.value"
execute(case, project, "settings-scope", [
    select_entity, perform("details.field.0", "set-value", "Not saved"),
    perform("status.save"), perform("command.646.menu"), perform("project.settings.group.5"),
    f"assert\t{samples}\tvalue\t5", perform(samples, "set-value", "7"),
    "key\tS\tctrl", "assert\tstatus.save\tlabel\tUnsaved (1)",
    "key\tZ\tctrl", f"assert\t{samples}\tvalue\t5",
    scene_tab, "assert\tdetails.field.0\tvalue\tNot saved",
])
assert read(project)["render_settings"]["path_sample_limit"] == 7
assert fixture_io.read(level_path) == saved_scene, "Saving Project Settings wrote a Scene edit"

for variant, expected in (("docked", "0.27"), ("detached", "0.43")):
    case = run / variant
    project, level_path, material_path, sibling_path = fixture(case)
    sibling_bytes = fixture_io.read(sibling_path)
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
    saved_level_bytes = fixture_io.read(level_path)
    steps.extend([f"assert\t{FIELD}\tvalue\t{expected}", "assert\tstatus.save\tlabel\tUnsaved (2)",
                  perform("command.101.menu"), "assert\tstatus.save\tlabel\tUnsaved (1)", "snapshot\tAfter first Save"])
    execute(case, project, "first-save", steps)
    after = read(material_path)
    assert after["id"] == material["id"] and after["revision"] == material["revision"] + 1, after
    assert math.isclose(after["payload"]["parameters"]["roughness"], float(expected), abs_tol=1e-6), after
    assert fixture_io.read(level_path) == saved_level_bytes, "Material Save published an independent Scene"
    assert fixture_io.read(sibling_path) == sibling_bytes, "Save touched an unchanged Material"
    execute(case, project, "reopen", [
        *open_material,
        f"assert\t{FIELD}\tvalue\t{expected}",
        "snapshot\tMaterial value after reopening",
    ])
    print(f"PASS {variant}: Save persisted {expected} and left the dirty Scene and sibling Material alone.", flush=True)
    initial_saved_bytes = fixture_io.read(material_path)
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
    assert fixture_io.read(material_path) == initial_saved_bytes, "Closing a Material view wrote to disk"
    execute(case, project, "save-after-close", [
        *open_material,
        f"edit-activate\t{FIELD}\t0.68\tdocument.close.2",
        "assert-missing\tmodal.title",
        "assert-missing\tdocument.tab.2",
        perform("document.close.1"),
        "assert\tworkspace.no_document\tlabel\tProject overview",
        perform("status.save"), "assert\tcommand.101.menu\tenabled\tfalse",
        "assert\tcommand.109.menu\tenabled\tfalse", perform("command.669.menu"),
        "assert\tstatus.save\tlabel\tSaved",
        perform("status.save"), perform("command.670.menu"),
        "assert\tstatus.save\tlabel\tUnsaved (1)", *open_history,
        "assert\thistory.document\tenabled\tfalse", "assert\thistory.review.detail\tlabel\tEditable surface",
        perform("history.apply"),
        "assert\tstatus.save\tlabel\tSaved",
        perform("status.save"), perform("command.670.menu"),
        "assert\tstatus.save\tlabel\tUnsaved (1)",
        perform("status.save"), perform("command.659.menu"),
    ])
    closed = read(material_path)
    assert closed["id"] == after["id"] and closed["revision"] == after["revision"] + 1, closed
    assert math.isclose(closed["payload"]["parameters"]["roughness"], 0.68, abs_tol=1e-6), closed
    assert fixture_io.read(level_path) == saved_level_bytes and fixture_io.read(sibling_path) == sibling_bytes, "Close touched another document"
    print(f"PASS {variant}: Closing keeps the Material draft and Save All publishes the closed document.", flush=True)

case = run / "fiber"
project, _, material_path, _ = fixture(case)
material = read(material_path)
open_material = [perform("command.126"), perform("content.asset_search", "set-value", material["name"]),
                 perform("content.asset." + material["id"])]
model = "asset_inspector.scattering_model"
longitudinal = "asset_inspector.material.hair_beta_m"
recessed = "asset_inspector.material.recessed_displacement"
execute(case, project, "author", [
    *open_material,
    f"assert\t{recessed}\tvalue\tOff", perform(recessed),
    perform(model), perform("asset.scattering_model.hair"),
    f"assert-missing\t{recessed}",
    f"assert-missing\t{FIELD}",
    perform("asset_inspector.material.hair_absorption", "set-value", "0.5, 1, 2"),
    f"edit-activate\t{longitudinal}\t0.21\tstatus.save",
    perform("command.101.menu"),
])
saved = read(material_path)
parameters = saved["payload"]["parameters"]
assert saved["id"] == material["id"] and parameters["hair"] is True, saved
assert parameters["recessed_displacement"] is True, saved
assert parameters["hair_absorption"] == [0.5, 1, 2] and math.isclose(parameters["hair_beta_m"], 0.21, abs_tol=1e-6), saved
execute(case, project, "reopen", [
    *open_material,
    f"assert\t{longitudinal}\tvalue\t0.21",
    perform(model), perform("asset.scattering_model.surface"),
    f"assert-missing\t{longitudinal}",
    f"assert\t{recessed}\tvalue\tOn",
    f"assert\t{FIELD}\tvalue\t0.5",
    perform(model), perform("asset.scattering_model.hair"),
    f"assert\t{longitudinal}\tvalue\t0.21",
])
print("PASS fiber: changing models preserves both workflows and saves pending hair edits.", flush=True)

case = run / "cross-window"
project, level_path, material_path, _ = fixture(case)
material_bytes = fixture_io.read(material_path)
material = read(material_path)
entity = read(level_path)["payload"]["graph"]["entities"][0]["id"]
tile = "content.asset." + material["id"]
browse = [perform("command.126"), perform("content.asset_search", "set-value", material["name"])]
name = "Main camera edit"
entity_name = read(level_path)["payload"]["graph"]["entities"][0]["name"]
def edit_other_host(value, button):
    return "\t".join(["edit-activate", FIELD, value, button, material["id"], "main"])

# The project menu offers the Scene action. Flushing a pending edit in
# another window must never silently switch that proposal to the Material.
execute(case, project, "stale-project-undo", [
    perform(f"outliner.entity.{entity}"), perform("details.field.0", "set-value", name),
    *browse, perform(tile), "drag\tdocument.tab.2\tworkspace.status",
    perform("status.save"), edit_other_host("0.39", "command.669.menu"),
    "assert\tstatus.message\tlabel\tHistory changed. Review the action again.",
    "assert\tstatus.save\tlabel\tUnsaved (2)",
    f"assert\tdetails.field.0\tvalue\t{name}",
    f"host\t{material['id']}", f"assert\t{FIELD}\tvalue\t0.39",
    "host\tmain", *open_history,
    "assert\thistory.review.detail\tlabel\tEditable surface",
    edit_other_host("0.42", "history.apply"),
    "assert\tstatus.message\tlabel\tHistory changed. Review the action again.",
    "assert\tstatus.save\tlabel\tUnsaved (3)",
    f"host\t{material['id']}", f"assert\t{FIELD}\tvalue\t0.42",
])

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
    f"assert\tdetails.field.0\tvalue\t{entity_name}",
    perform("status.save"),
    perform("command.110.menu"),
    f"assert\tdetails.field.0\tvalue\t{name}",
    "key\tS\tctrl",
    f"host\t{material['id']}", f"assert\t{FIELD}\tvalue\t0.51",
])
assert fixture_io.read(material_path) == material_bytes, "Saving the Scene also saved detached input"
assert read(level_path)["payload"]["graph"]["entities"][0]["name"] == name, "Scene Redo was lost"
saved_level = fixture_io.read(level_path)
execute(case, project, "cancel-exit", [
    *browse,
    perform(tile),
    "drag\tdocument.tab.2\tworkspace.status",
    edit_other_host("0.52", "title.close"),
    "wait-for\tmodal.title\tlabel\tUnsaved changes",
    perform("modal.cancel"),
    "snapshot\tApplication exit cancelled",
])
assert fixture_io.read(material_path) == material_bytes, "Cancelling exit published the Material draft"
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
assert fixture_io.read(level_path) == saved_level, "Save All unexpectedly republished the unchanged Level"
print("PASS cross-window: Scene Undo leaves the detached Material edit intact,"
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
