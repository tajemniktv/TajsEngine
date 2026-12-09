"""Recover a model with missing textures, then explicitly repair its material through the Windows editor."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile


TEXTURE_FIELD = "asset_inspector.material.base_color_texture"


def read(path):
    return json.loads(path.read_bytes())


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def wait_for(widget, field, value):
    return "\t".join(["wait-for", widget, field, value])


def menu_command(command):
    return [perform("command.100"), perform(f"command.{command}.menu")]


def records():
    return {record["id"]: record for path in project.parent.rglob("*.tasset") if (record := read(path))}


def source_member(catalog, key):
    matched = [record for record in catalog.values() if record.get("source", {}).get("object") == key]
    assert len(matched) == 1, (key, matched)
    return matched[0]


def texture_binding(material):
    return material["payload"]["parameters"].get("base_color_texture")


def write_tga(path, color):
    path.parent.mkdir(parents=True, exist_ok=True)
    # Uncompressed 2x2, top-left origin, BGR pixels.
    header = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, 2, 2, 24, 0x20)
    path.write_bytes(header + bytes(reversed(color)) * 4)


def write_dds(path, color):
    # A 2x2 DX10 RGBA8 texture with straight alpha and a single mip.
    data = bytearray(148)
    data[:4] = b"DDS "
    data[84:88] = b"DX10"
    for offset, value in [(4, 124), (8, 0x100f), (12, 2), (16, 2), (20, 8), (76, 32), (80, 4),
                          (108, 0x1000), (128, 28), (132, 3), (140, 1), (144, 1)]:
        struct.pack_into("<I", data, offset, value)
    path.write_bytes(data + bytes(color) * 4)


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, *([] if args.hardware else ["--warp"]), "--ui-script", script],
                                env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=180)
    text = output.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        lines = [line for line in text.splitlines() if not line.startswith('{"op":"snapshot"')]
        print("\n".join(lines[-15:])[-7000:], flush=True)
        result.check_returncode()
    events = [json.loads(line) for line in text.splitlines() if line.startswith('{"op":')]
    assert any(event["op"] == "complete" for event in events), output
    return events


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--hardware", action="store_true", help="Run the same workflow on the default hardware adapter.")
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-model-import-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
project = run / "Project" / "Recovery.tproject"
initialized = subprocess.run([args.exe, "--project", project, "--init-project", "Model import recovery"],
                             env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                             capture_output=True, text=True, encoding="utf-8", timeout=50)
if initialized.returncode:
    raise RuntimeError(initialized.stdout + initialized.stderr)

source = run / "Source" / "Recovery.obj"
source.parent.mkdir(parents=True)
source.write_text("""mtllib Recovery.mtl
o Recovery
v -1 0 0
v 1 0 0
v 1 1 0
v -1 1 0
vt 0 0
vt 1 0
vt 1 1
vt 0 1
vn 0 0 1
usemtl Found
f 1/1/1 2/2/1 3/3/1
usemtl Missing
f 1/1/1 3/3/1 4/4/1
""", encoding="utf-8")
source.with_suffix(".mtl").write_text("""newmtl Found
Kd 1 1 1
Pr 0.5
map_Kd textures/Present.tga
newmtl Missing
Kd 0.2 0.6 0.9
Pr 0.7
map_Kd textures/Restored.tga
""", encoding="utf-8")
write_tga(source.parent / "textures" / "Present.tga", (230, 80, 35))
broken = source.parent / "Broken.obj"
broken.write_text("mtllib Unavailable.mtl\nv 0 0 0\n", encoding="utf-8")
initial = records()

execute("cancel-and-strict-errors", [
    perform("command.126"),
    f"drop-file\tcontent.entries\t{source}",
    wait_for("modal.title", "label", "Missing textures"),
    "assert\tmodal.save\tlabel\tImport without missing textures",
    "assert-missing\tmodal.discard",
    perform("modal.cancel"),
    wait_for("status.message", "label", "Import canceled."),
    "assert-missing\tmodal",
    perform("command.100"), "assert\tcommand.109.menu\tenabled\tfalse",
    "click\toutliner.entities", "assert-missing\tmenu.file",
    f"drop-file\tcontent.entries\t{broken}",
    wait_for("status.message", "label-prefix", "Broken.obj:"),
    "assert-missing\tmodal",
    "snapshot\tStrict missing-file failure kept the catalog unchanged",
])
assert records() == initial, "Canceling recovery or a non-image source error changed native assets"
print("PASS strict import: explicit missing-image choice, Cancel, no draft undo entry, and non-image errors remain failures.", flush=True)

events = execute("recover-and-save", [
    perform("command.126"),
    f"drop-file\tcontent.entries\t{source}",
    wait_for("modal.title", "label", "Missing textures"),
    "assert\tmodal.save\tlabel\tImport without missing textures",
    "assert-missing\tmodal.discard",
    "snapshot\tMissing-image recovery choice",
    perform("modal.save"),
    wait_for("status.message", "label-prefix", "Imported Recovery.obj"),
    "assert-missing\tmodal",
    "assert\tstatus.save\tlabel\tSaved",
    *menu_command(109),
    "assert\tstatus.save\tlabel\tUnsaved (1)",
    *menu_command(110),
    "assert\tstatus.save\tlabel\tSaved",
    "snapshot\tRecovered model saved as native assets",
])
modal = next(event for event in events if event.get("label") == "Missing-image recovery choice")
nodes = {node["id"]: node for node in modal["nodes"]}
retry = nodes["modal.save"]["bounds"]
cancel = nodes["modal.cancel"]["bounds"]
assert retry[2] >= 180 and retry[0] + retry[2] <= cancel[0], (retry, cancel)

recovered = records()
members = {key: value for key, value in recovered.items() if value.get("source", {}).get("importer") == "obj"}
assert members, recovered
composition = next(value for value in members.values() if value["kind"] == "composition")
found = source_member(members, "material:name:Found")
missing = source_member(members, "material:name:Missing")
present = source_member(members, "texture:path:textures/Present.tga")
mesh = source_member(members, "mesh:name:Recovery")
assert texture_binding(found)["texture"] == present["id"], found
assert texture_binding(missing) is None, missing
assert all(value["source"]["options"]["allow_missing_textures"] for value in members.values()), members
assert all(value["source"]["options"]["source_mode"] == "standalone" for value in members.values()), members
assert all(value["source"]["group"] == composition["source"]["group"] for value in members.values()), members
assert all(len(value["source"]["fingerprint"]) == 64 for value in members.values()), members
assert any(value.get("components", {}).get("static_mesh", {}).get("mesh") == mesh["id"]
           for value in composition["payload"]["graph"]["entities"]), composition
assert all(not (value["kind"] == "texture_2d" and value["name"] == "Restored") for value in members.values()), members
print("PASS recovery: geometry, both materials, available texture, persistent policy, provenance, destination, and automatic save.", flush=True)

write_tga(source.parent / "textures" / "Restored.tga", (25, 160, 225))
execute("reimport-and-place", [
    perform("command.126"), perform("content.asset_search", "set-value", composition["name"]),
    f"click\tcontent.asset.{composition['id']}\tright", perform("asset.reimport"),
    wait_for("status.message", "label-prefix", "Reimported Recovery.obj"),
    "assert-missing\tmodal",
    f"click\tcontent.asset.{composition['id']}\tright", perform("asset.place"),
    "assert\tdetails.composition.source\tlabel\tSource: " + composition["name"],
    *menu_command(101),
    "snapshot\tReimported model placed as a linked instance",
])
refreshed = records()
assert set(recovered).issubset(refreshed), "Reimport lost an existing native asset identity"
restored = source_member(refreshed, "texture:path:textures/Restored.tga")
assert set(refreshed) - set(recovered) == {restored["id"]}, (set(refreshed) - set(recovered), restored)
assert texture_binding(refreshed[found["id"]]) == texture_binding(found), "Reimport replaced an authored texture binding"
assert texture_binding(refreshed[missing["id"]]) is None, "Reimport silently filled an authored empty material slot"
assert refreshed[composition["id"]]["payload"]["graph"] == composition["payload"]["graph"], "Reimport changed an unchanged hierarchy"
level = read(project.parent / "Content" / "Levels" / "Main.tlevel")
assert any(entity.get("composition", {}).get("source") == composition["id"] for entity in level["graph"]["entities"]), level
print("PASS reimport: restored image becomes a texture asset, IDs and material bindings stay intact, linked Level placement saves.", flush=True)

execute("assign-material-texture", [
    perform("command.126"), perform("content.asset_search", "set-value", missing["name"]),
    perform(f"content.asset.{missing['id']}"),
    f"assert\t{TEXTURE_FIELD}\tlabel\tChoose texture…",
    perform(TEXTURE_FIELD), perform(f"asset.choice.{restored['id']}"),
    f"assert\t{TEXTURE_FIELD}\tlabel\t{restored['name']}",
    *menu_command(109), f"assert\t{TEXTURE_FIELD}\tlabel\tChoose texture…",
    *menu_command(110), f"assert\t{TEXTURE_FIELD}\tlabel\t{restored['name']}",
    *menu_command(101),
    "snapshot\tMissing native material binding explicitly repaired",
])
assigned = records()
assert texture_binding(assigned[missing["id"]])["texture"] == restored["id"], assigned[missing["id"]]
assert texture_binding(assigned[found["id"]]) == texture_binding(found), "Repair changed the other material"
assert set(assigned) == set(refreshed), "Assigning an existing texture created duplicate assets"

execute("reopen-and-preserve-repair", [
    perform("command.126"), perform("content.asset_search", "set-value", composition["name"]),
    f"click\tcontent.asset.{composition['id']}\tright", perform("asset.reimport"),
    wait_for("status.message", "label-prefix", "Reimported Recovery.obj"),
    perform("content.asset_search", "set-value", missing["name"]), perform(f"content.asset.{missing['id']}"),
    f"assert\t{TEXTURE_FIELD}\tlabel\t{restored['name']}",
    "snapshot\tSaved material repair survived reopen and reimport",
])
final = records()
assert texture_binding(final[missing["id"]])["texture"] == restored["id"], final[missing["id"]]
assert set(final) == set(refreshed), "Reopen or unchanged reimport created duplicate assets"
print("PASS repair: material inspector assignment, Undo/Redo, Save All, reopen, and subsequent Reimport preserve the repair.", flush=True)

direct_tga = source.parent / "DirectTga.TGA"
direct_dds = source.parent / "DirectDds.dDs"
write_tga(direct_tga, (80, 160, 240))
write_dds(direct_dds, (210, 130, 40, 192))
execute("direct-texture-drops", [
    perform("command.126"),
    f"drop-file\tcontent.entries\t{direct_tga}",
    wait_for("status.message", "label-prefix", "Imported " + direct_tga.name),
    f"drop-file\tcontent.entries\t{direct_dds}",
    wait_for("status.message", "label-prefix", "Imported " + direct_dds.name),
    "snapshot\tDirect TGA and DDS drops saved as native textures",
])
dropped = records()
assert len(dropped) == len(final) + 2 and set(final).issubset(dropped), "Direct texture drops changed unrelated assets"
textures = {}
for path in (direct_tga, direct_dds):
    matched = [record for record in dropped.values()
               if record.get("source", {}).get("importer") == "image" and record["name"] == path.stem]
    assert len(matched) == 1, (path, matched)
    texture = textures[path] = matched[0]
    assert texture["kind"] == "texture_2d" and texture["payload"]["extent"] == [2, 2], texture
    assert texture["payload"]["image"] == {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                                          "bytes": path.stat().st_size}, texture
    assert not texture["source"]["options"]["allow_missing_textures"], texture

steps = [perform("command.126")]
for path in (direct_tga, direct_dds):
    steps += [f"drop-file\tcontent.entries\t{path}",
              wait_for("status.message", "label-prefix", "Imported " + path.name)]
for texture in textures.values():
    steps += [perform("content.asset_search", "set-value", texture["name"]),
              perform(f"content.asset.{texture['id']}"),
              "assert\tasset_inspector.image_dimensions\tlabel\t2 × 2"]
steps += ["snapshot\tSaved texture identities reused after reopen and repeated drops"]
execute("reopen-direct-textures", steps)
assert set(records()) == set(dropped), "Repeated source drops after reopen created duplicate texture assets"
print("PASS direct texture drops: mixed-case TGA/DDS extensions, native image bytes and dimensions, automatic save, reopen, and stable reuse.", flush=True)
