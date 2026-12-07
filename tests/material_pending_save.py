"""Exercise pending edits against the actual Windows Editor and reopen saved files."""
import argparse
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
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
    return json.loads(path.read_bytes())

def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))

def execute(case, project, phase, steps):
    script = case / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = case / f"{phase}.jsonl"
    env = dict(os.environ, LOCALAPPDATA=str(case / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, "--warp", "--ui-script", script],
                                env=env, stdout=log, stderr=subprocess.STDOUT, timeout=70)
    if result.returncode:
        print(output.read_text(encoding="utf-8", errors="replace")[-4500:])
        result.check_returncode()
    assert any(line.startswith('{"op":"complete"') for line in output.read_text(encoding="utf-8").splitlines()), output

for variant, expected in (("docked", "0.27"), ("detached", "0.43")):
    case = run / variant
    lab = case / "Lab"
    shutil.copytree(ROOT / "projects/Lab", lab)
    level_path = lab / "Content/Levels/Cornell.tlevel"
    material_path = lab / "Content/Materials/Courtyard ground Surface.tasset"
    sibling_path = lab / "Content/Materials/West wall Surface.tasset"
    unchanged = {path: path.read_bytes() for path in (level_path, sibling_path)}
    material = read(material_path)
    entity = read(level_path)["graph"]["entities"][0]["id"]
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
    save = ["edit-activate", FIELD, expected, "asset_document.save"]
    if variant == "detached":
        steps.append(perform("asset_document.host"))
        save.append(material["id"])
    steps += ["\t".join(save), "snapshot\tAfter first Save"]
    execute(case, lab / "Lab.tproject", "first-save", steps)
    after = read(material_path)
    assert after["id"] == material["id"] and after["revision"] == material["revision"] + 1, after
    assert math.isclose(after["payload"]["parameters"]["roughness"], float(expected), abs_tol=1e-6), after
    assert all(path.read_bytes() == original for path, original in unchanged.items()), "Save touched another document"
    execute(case, lab / "Lab.tproject", "reopen", [
        *open_material,
        f"assert\t{FIELD}\tvalue\t{expected}",
        "snapshot\tMaterial value after reopening",
    ])
    print(f"PASS {variant}: first Save persisted {expected}; the unrelated Level and Material did not change.", flush=True)
    initial_saved_bytes = material_path.read_bytes()
    execute(case, lab / "Lab.tproject", "dirty-close", [
        *open_material,
        perform(FIELD, "set-value", "0.62"),
        perform("document.close.2"),
        "assert\tmodal.title\tlabel\tUnsaved changes",
        perform("modal.cancel"),
        f"assert\t{FIELD}\tvalue\t0.62",
        perform("document.close.2"),
        perform("modal.discard"),
        "assert-missing\tdocument.tab.2",
        perform(tile),
        f"assert\t{FIELD}\tvalue\t{expected}",
    ])
    assert material_path.read_bytes() == initial_saved_bytes, "Discard published a Material edit"
    execute(case, lab / "Lab.tproject", "save-through-close", [
        *open_material,
        perform(FIELD, "set-value", "0.68"),
        perform("document.close.2"),
        perform("modal.save"),
        "assert-missing\tdocument.tab.2",
        perform("document.close.1"),
        "assert\tworkspace.no_document\tlabel\tOpen a Level or asset from Content.",
    ])
    closed = read(material_path)
    assert closed["id"] == after["id"] and closed["revision"] == after["revision"] + 1, closed
    assert math.isclose(closed["payload"]["parameters"]["roughness"], 0.68, abs_tol=1e-6), closed
    assert all(path.read_bytes() == original for path, original in unchanged.items()), "Close touched another document"
    print(f"PASS {variant}: Cancel keeps the Material draft, Discard doesn't publish, Save closes it.", flush=True)

case = run / "cross-window"
lab = case / "Lab"
shutil.copytree(ROOT / "projects/Lab", lab)
level_path = lab / "Content/Levels/Cornell.tlevel"
material_path = lab / "Content/Materials/Courtyard ground Surface.tasset"
material_bytes = material_path.read_bytes()
material = read(material_path)
entity = read(level_path)["graph"]["entities"][0]["id"]
tile = "content.asset." + material["id"]
browse = [perform("command.126"), perform("content.asset_search", "set-value", material["name"])]
name = "Cross-window Undo leaves this edit intact"
def edit_other_host(value, button):
    return "\t".join(["edit-activate", FIELD, value, button, material["id"], "main"])

execute(case, lab / "Lab.tproject", "undo-and-save", [
    perform(f"outliner.entity.{entity}"),
    perform("details.field.0", "set-value", name),
    *browse,
    perform(tile),
    perform("command.100"),
    "assert\tcommand.101.menu\tenabled\ttrue",
    "assert\tcommand.102.menu\tenabled\tfalse",
    "assert\tcommand.600.menu\tenabled\tfalse",
    perform("asset_document.host"),
    perform("command.100"),
    "assert\tcommand.102.menu\tenabled\ttrue",
    "assert\tcommand.600.menu\tenabled\ttrue",
    edit_other_host("0.51", "command.109.menu"),
    f"assert\tdetails.field.0\tvalue\t{name}",
    perform("command.100"),
    perform("command.316.menu"),
])
assert material_path.read_bytes() == material_bytes, "Undo did not consume the pending Material edit before Save All"
assert read(level_path)["graph"]["entities"][0]["name"] == name, "Undo changed the unrelated Level edit"
saved_level = level_path.read_bytes()
execute(case, lab / "Lab.tproject", "cancel-close", [
    *browse,
    perform(tile),
    perform("asset_document.host"),
    edit_other_host("0.52", "command.107"),
    "assert\tmodal.title\tlabel\tUnsaved changes",
    perform("modal.cancel"),
    "snapshot\tClose cancelled",
])
assert material_path.read_bytes() == material_bytes, "Cancel Close published the Material draft"
execute(case, lab / "Lab.tproject", "save-all", [
    *browse,
    perform(tile),
    perform("asset_document.host"),
    perform("command.100"),
    edit_other_host("0.57", "command.316.menu"),
])
after = read(material_path)
assert after["id"] == material["id"] and after["revision"] == material["revision"] + 1, after
assert math.isclose(after["payload"]["parameters"]["roughness"], 0.57, abs_tol=1e-6), after
assert level_path.read_bytes() == saved_level, "Save All unexpectedly republished the unchanged Level"
print("PASS cross-window: command availability follows the active document, Undo consumes the detached pending edit first,"
      " Close detects detached pending text, and Save All publishes it in the same cycle.", flush=True)

execute(case, lab / "Lab.tproject", "render-residency", [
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
print("PASS render residency: inactive Level and Material renderers release resources and recreate them on activation.", flush=True)
