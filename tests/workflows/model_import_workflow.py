"""Exercise import recovery, asset organization and linked chair authoring in the Windows editor."""

import project_fixture as fixture_io
import argparse
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib


TEXTURE_FIELD = "asset_inspector.material.base_color_texture"
METALLIC_ROUGHNESS_FIELD = "asset_inspector.material.metallic_roughness_texture"


def read(path):
    return json.loads(fixture_io.read(path))


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def wait_for(widget, field, value):
    return "\t".join(["wait-for", widget, field, value])


def menu_command(command):
    return [perform("status.save"), perform(f"command.{command}.menu")]


def open_import(source):
    return [*menu_command(664), wait_for("modal.title", "label", "Import assets"),
            perform("import.source", "set-value", str(source))]


def drop_import(source):
    return [f"drop-file\tcontent.entries\t{source}", wait_for("modal.title", "label", "Import assets"),
            perform("modal.save")]


def accept_review():
    return [wait_for("import.review.accept", "enabled", "true"), perform("import.review.accept")]


def missing_review():
    return [wait_for("import.review.title", "label", "Missing external image"),
            "assert\timport.review.accept\tenabled\tfalse",
            "assert\timport.review.choice.recover\tlabel\tInspect without missing images",
            "assert-missing\tmodal.discard"]


def records():
    return {record["id"]: record for _, record in fixture_io.documents(project)}


def source_member(catalog, key):
    matched = [record for record in catalog.values() if record.get("source", {}).get("object") == key]
    assert len(matched) == 1, (key, matched)
    return matched[0]


def texture_binding(material):
    return material["payload"]["parameters"].get("base_color_texture")


def metallic_roughness_binding(material):
    return material["payload"]["parameters"].get("metallic_roughness_texture")


def open_texture_channels():
    return [perform(METALLIC_ROUGHNESS_FIELD + ".sampling"), perform("asset.binding.channels")]


def open_product_choices():
    return [perform(METALLIC_ROUGHNESS_FIELD + ".sampling"), perform("asset.binding.product")]


def assert_texture_channels(roughness, metallic, inverted):
    inversion = "Use roughness directly" if inverted else "Invert roughness"
    return [*open_texture_channels(),
            f"assert\tasset.roughness.{roughness}\tenabled\tfalse",
            f"assert\tasset.metallic.{metallic}\tenabled\tfalse",
            f"assert\tasset.roughness.invert\tlabel\t{inversion}", "key\tEscape"]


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


def write_chair(path):
    faces = [(4, 3, 2, 1), (5, 6, 7, 8), (1, 2, 6, 5), (2, 3, 7, 6), (3, 4, 8, 7), (4, 1, 5, 8)]
    lines = ["mtllib Chair.mtl", "o Chair frame", "usemtl CherryWood"]
    boxes = [(-.30, .45, -.27, .30, .54, .27), (-.30, .54, .19, .30, 1.10, .27)]
    boxes.extend((x, 0, z, x + .08, .45, z + .08) for x in (-.26, .18) for z in (-.23, .15))
    for index, (x0, y0, z0, x1, y1, z1) in enumerate(boxes):
        corners = [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0),
                   (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]
        lines.extend(f"v {x} {y} {z}" for x, y, z in corners)
        lines.extend("f " + " ".join(str(vertex + 8 * index) for vertex in face) for face in faces)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    path.with_suffix(".mtl").write_text("newmtl CherryWood\nKd 0.62 0.13 0.06\nPr 0.45\n", encoding="utf-8")


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, "--ui-script", script],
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

source = project.parent / "Content" / "Source" / "Recovery.obj"
source.parent.mkdir(parents=True)
destination = project.parent / "Content" / "Locations" / "Castle"
assert not destination.exists()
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
    *drop_import(source),
    *missing_review(),
    perform("import.review.cancel"),
    wait_for("status.message", "label", "Import canceled."),
    "assert-missing\tmodal",
    perform("status.save"), "assert\tcommand.109.menu\tenabled\tfalse",
    "click\toutliner.entities", "assert-missing\tmenu.project.actions",
    *open_import(broken), perform("modal.save"),
    wait_for("import.review.title", "label", "Invalid source"),
    "assert\timport.review.accept\tenabled\tfalse", "assert-missing\timport.review.choice.recover",
    wait_for("import.review.detail", "label-prefix", "Broken.obj:"), perform("import.review.cancel"),
    "assert-missing\tmodal",
    "snapshot\tStrict missing-file failure kept the catalog unchanged",
])
assert records() == initial, "Canceling recovery or a non-image source error changed native assets"
print("PASS strict import: explicit missing-image choice, Cancel, no draft undo entry, and non-image errors remain failures.", flush=True)

events = execute("recover-and-save", [
    perform("command.126"),
    perform("content.asset_search", "set-value", source.name),
    f"click\tcontent.path.{source.as_posix()}\tright",
    "assert\tbrowser.open_externally\tlabel\tOpen externally",
    "key\tEscape",
    f"click\tcontent.path.{source.as_posix()}\tdouble",
    wait_for("modal.title", "label", "Import assets"),
    "assert\timport.format\tlabel\tOBJ",
    "assert-missing\timport.mode",
    perform("import.destination", "set-value", str(project.parent)),
    perform("modal.save"),
    "assert\tmodal.title\tlabel\tImport assets",
    wait_for("modal.error", "label-prefix", "Project path is outside the project"),
    perform("import.destination", "set-value", str(destination)),
    perform("modal.save"),
    *missing_review(),
    "snapshot\tMissing-image recovery choice",
    perform("import.review.choice.recover"),
    *accept_review(),
    wait_for("status.message", "label-prefix", "Imported Recovery.obj"),
    "assert-missing\tmodal",
    "assert\tstatus.save\tlabel\tSaved",
    # Import without placement changes project assets, never the active Scene.
    perform("status.save"), "assert\tcommand.109.menu\tenabled\tfalse",
    "assert\tcommand.670.menu\tenabled\tfalse", perform("command.669.menu"),
    "assert\tstatus.save\tlabel\tUnsaved (1)",
    perform("status.save"), "assert\tcommand.110.menu\tenabled\tfalse", perform("command.670.menu"),
    "assert\tstatus.save\tlabel\tSaved",
    "snapshot\tRecovered model saved as native assets",
])
modal = next(event for event in events if event.get("label") == "Missing-image recovery choice")
nodes = {node["id"]: node for node in modal["nodes"]}
retry = nodes["import.review.choice.recover"]["bounds"]
cancel = nodes["import.review.cancel"]["bounds"]
assert retry[2] >= 180 and retry[1] + retry[3] <= cancel[1], (retry, cancel)

recovered = records()
members = {key: value for key, value in recovered.items() if value.get("source", {}).get("importer") == "obj"}
assert members, recovered
composition = next(value for value in members.values() if value["kind"] == "scene")
found = source_member(members, "material:name:Found")
missing = source_member(members, "material:name:Missing")
present = source_member(members, "texture:path:textures/Present.tga")
mesh = source_member(members, "mesh:name:Recovery")
assert texture_binding(found)["texture"] == present["id"], found
assert texture_binding(missing) is None, missing
assert all(value["source"]["options"]["allow_missing_textures"] for value in members.values()), members
assert all(value["source"]["options"]["source_mode"] == "standalone" for value in members.values()), members
assert all(value["source"]["group"] == composition["source"]["group"] for value in members.values()), members
assert "snapshot" not in composition["source"]
snapshot = composition["source"]["inputs"]
assert {item["path"] for item in snapshot} == {"Recovery.obj", "Recovery.mtl", "textures/Present.tga"}
for item in snapshot:
    assert item["sha256"] == hashlib.sha256((source.parent / item["path"]).read_bytes()).hexdigest()
assert all(len(value["source"]["fingerprint"]) == 64 for value in members.values()), members
model_folder = destination / source.stem
assert read(model_folder / "Recovery.tscene")["id"] == composition["id"]
assert {read(path)["id"] for path in fixture_io.paths(model_folder, "*.tasset")} == set(members) - {composition["id"]}
assert {path.parent.name for path in fixture_io.paths(model_folder, "*.tasset")} == {"Materials", "Meshes", "Textures"}
assert any(value.get("components", {}).get("static_mesh", {}).get("mesh") == mesh["id"]
           for value in composition["payload"]["graph"]["entities"]), composition
assert all(not (value["kind"] == "texture_2d" and value["name"] == "Restored") for value in members.values()), members
print("PASS recovery: geometry, both materials, available texture, persistent policy, provenance, destination, and automatic save.", flush=True)

write_tga(source.parent / "textures" / "Restored.tga", (25, 160, 225))
execute("reimport-and-place", [
    perform("command.126"), perform("content.asset_search", "set-value", composition["name"]),
    f"click\tcontent.level.{composition['id']}\tright", perform("browser.scene_reimport"),
    wait_for("modal.title", "label", "Reimport assets"),
    "assert\timport.allow_missing_textures\tvalue\tOn", perform("import.place"), perform("modal.save"),
    wait_for("import.review.accept", "enabled", "false"),
    perform("import.review.choice.local"),
    *accept_review(),
    wait_for("status.message", "label-prefix", "Reimported Recovery.obj and placed linked instance"),
    "assert-missing\tmodal",
    "assert\tdetails.composition.source\tlabel\tSource: " + composition["name"],
    *menu_command(101),
    "snapshot\tReimported model placed as a linked instance",
])
refreshed = records()
assert set(recovered).issubset(refreshed), "Reimport lost an existing native asset identity"
restored = source_member(refreshed, "texture:path:textures/Restored.tga")
assert set(refreshed) - set(recovered) == {restored["id"]}, (set(refreshed) - set(recovered), restored)
assert any(read(path)["id"] == restored["id"] for path in fixture_io.paths(model_folder / "Textures", "*.tasset", False)), restored
assert texture_binding(refreshed[found["id"]]) == texture_binding(found), "Reimport replaced an authored texture binding"
assert texture_binding(refreshed[missing["id"]]) is None, "Reimport silently filled an authored empty material slot"
assert refreshed[composition["id"]]["payload"]["graph"] == composition["payload"]["graph"], "Reimport changed an unchanged hierarchy"
level = read(project.parent / "Content" / "Scenes" / "Main.tscene")
assert any(entity.get("scene_instance", {}).get("source") == composition["id"] for entity in level["payload"]["graph"]["entities"]), level
print("PASS reimport: restored image becomes a texture asset, IDs and material bindings stay intact, linked Scene placement saves.", flush=True)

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
    f"click\tcontent.level.{composition['id']}\tright", perform("browser.scene_reimport"),
    wait_for("modal.title", "label", "Reimport assets"), perform("modal.save"),
    *accept_review(),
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
    perform("content.add"), perform("content.import"), wait_for("modal.title", "label", "Import assets"),
    perform("import.source", "set-value", str(direct_tga)), perform("modal.save"),
    *accept_review(),
    wait_for("status.message", "label-prefix", "Imported " + direct_tga.name),
    *drop_import(direct_dds),
    *accept_review(),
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
    assert "snapshot" not in texture["source"]
    assert texture["source"]["inputs"] == [{"path": path.name, **texture["payload"]["image"]}]
    assert texture["source"]["options"]["source_mode"] == "standalone", texture

steps = [perform("command.126")]
for path in (direct_tga, direct_dds):
    steps += [*drop_import(path), *accept_review(), wait_for("status.message", "label-prefix", "Imported " + path.name)]
for path, texture in textures.items():
    steps += [perform("content.asset_search", "set-value", texture["name"]),
              perform(f"content.asset.{texture['id']}"),
              "assert-missing\tasset_inspector.source_policy",
              "assert\tasset_inspector.image_dimensions\tlabel\t2 × 2"]
steps += ["snapshot\tSaved texture identities reused after reopen and repeated drops"]
execute("reopen-direct-textures", steps)
assert set(records()) == set(dropped), "Repeated source drops after reopen created duplicate texture assets"
print("PASS direct texture drops: mixed-case TGA/DDS extensions, native image bytes and dimensions, automatic save, reopen, and stable reuse.", flush=True)

open_repaired_material = [perform("command.126"), perform("content.asset_search", "set-value", missing["name"]),
                          perform(f"content.asset.{missing['id']}")]
metal_texture = textures[direct_dds]
replacement = textures[direct_tga]
execute("author-metallic-roughness-channels", [
    *open_repaired_material,
    f"assert\t{METALLIC_ROUGHNESS_FIELD}\tlabel\tChoose texture…",
    perform(METALLIC_ROUGHNESS_FIELD), perform(f"asset.choice.{present['id']}"),
    *assert_texture_channels(2, 3, False),
    *open_texture_channels(), perform("asset.roughness.1"),
    *open_texture_channels(), perform("asset.metallic.4"),
    *open_texture_channels(), perform("asset.metallic.source"), perform(f"asset.choice.{metal_texture['id']}"),
    perform(METALLIC_ROUGHNESS_FIELD + ".sampling"), perform("asset.binding.metallic_mapping"),
    perform("asset.binding.u.1"),
    *open_product_choices(), perform("asset.product.1"),
    *open_texture_channels(), perform("asset.roughness.invert"),
    *assert_texture_channels(1, 4, True),
    *menu_command(109), *assert_texture_channels(1, 4, False),
    *menu_command(110), *assert_texture_channels(1, 4, True),
    *menu_command(101), wait_for("status.save", "label", "Saved"),
    "snapshot\tSaved a split metallic and inverted roughness binding",
])
channel_authored = records()
authored_binding = metallic_roughness_binding(channel_authored[missing["id"]])
assert authored_binding["texture"] == present["id"], authored_binding
assert authored_binding["address_u"] == "repeat", authored_binding
assert authored_binding["metallic_roughness"] == {"roughness_channel": "r", "metallic_channel": "a",
                                                 "invert_roughness": True, "metallic_texture": metal_texture["id"],
                                                 "metallic_mapping": {"texcoord": 0, "address_u": "clamp", "address_v": "repeat"},
                                                 "compression": "none"}, authored_binding

execute("reassign-and-reset-metallic-roughness", [
    *open_repaired_material,
    f"assert\t{METALLIC_ROUGHNESS_FIELD}\tlabel\t{present['name']}",
    *open_product_choices(), "assert\tasset.product.1\tenabled\tfalse", "key\tEscape",
    *assert_texture_channels(1, 4, True),
    perform(METALLIC_ROUGHNESS_FIELD + ".sampling"), perform("asset.binding.metallic_mapping"),
    "assert\tasset.binding.u.1\tenabled\tfalse", "key\tEscape",
    perform(METALLIC_ROUGHNESS_FIELD), perform(f"asset.choice.{replacement['id']}"),
    f"assert\t{METALLIC_ROUGHNESS_FIELD}\tlabel\t{replacement['name']}",
    *open_product_choices(), "assert\tasset.product.0\tenabled\tfalse", "key\tEscape",
    *assert_texture_channels(2, 3, False),
    *menu_command(109), f"assert\t{METALLIC_ROUGHNESS_FIELD}\tlabel\t{present['name']}",
    *assert_texture_channels(1, 4, True),
    *menu_command(110), f"assert\t{METALLIC_ROUGHNESS_FIELD}\tlabel\t{replacement['name']}",
    *assert_texture_channels(2, 3, False),
    *menu_command(101), wait_for("status.save", "label", "Saved"),
    "snapshot\tTexture reassignment reset the split channel and inversion choices",
])
reassigned = records()
reset_binding = metallic_roughness_binding(reassigned[missing["id"]])
assert reset_binding["texture"] == replacement["id"] and "metallic_roughness" not in reset_binding, reset_binding
assert texture_binding(reassigned[missing["id"]]) == texture_binding(dropped[missing["id"]]), "Reassignment altered the base color repair"
assert ({k: v for k, v in reassigned.items() if k != missing["id"]}
        == {k: v for k, v in dropped.items() if k != missing["id"]}), "Channel authoring or reassignment changed unrelated assets"
print("PASS metallic and roughness channels: split source, inversion, Undo/Redo, save, reopen, and reassignment reset.", flush=True)

characters = project.parent / "Content" / "Characters"
characters.mkdir()
execute("create-and-move-in-content", [
    perform("command.126"), perform(f"content.path.{characters.as_posix()}"),
    perform("content.add"), perform("content.asset_new.material"),
    perform("modal.asset_value", "set-value", "Knight Armor"), perform("modal.apply"),
    perform("content.add"), perform("content.new_scene"),
    *menu_command(659), wait_for("status.save", "label", "Saved"),
    perform(f"content.crumb.{(project.parent / 'Content').as_posix()}"),
    perform("content.asset_search", "set-value", mesh["name"]),
    f"click\tcontent.asset.{mesh['id']}\tright", perform("asset.move"),
    perform("modal.asset_value", "set-value", "Characters"), perform("modal.apply"),
    *menu_command(659), wait_for("status.save", "label", "Saved"),
    "snapshot\tCreated a Scene and material and moved a referenced mesh to Characters",
])
assert read(characters / "Untitled.tscene")["name"] == "Untitled"
assert {record["name"] for path in fixture_io.paths(characters, "*.tasset", False) if (record := read(path))} == {"Knight Armor", mesh["name"]}
assert records()[mesh["id"]]["id"] == mesh["id"]
assert records()[composition["id"]]["payload"]["graph"] == composition["payload"]["graph"]
print("PASS author folders: created a Scene and material, and moved a mesh without changing its linked Scene.", flush=True)

batch_folder = project.parent / "Content" / "Batch" / "Images"
first_image, last_image = source.parent / "First.tga", source.parent / "Last.dds"
write_tga(first_image, (130, 180, 230))
write_dds(last_image, (130, 180, 230, 255))
execute("mixed-batch", [
    perform("command.126"),
    f"drop-file\tcontent.entries\t{first_image}\t{broken}\t{last_image}",
    wait_for("modal.title", "label", "Import assets"),
    perform("import.destination", "set-value", str(batch_folder)),
    perform("import.allow_missing_textures"), perform("modal.save"),
    wait_for("status.message", "label-prefix", "Imported 2 of 3 files · 1 failed · Broken.obj"),
    "assert-missing\tmodal",
])
assert {read(path)["name"] for path in fixture_io.paths(batch_folder, "*.tasset")} == {"First", "Last"}
print("PASS batch import: one dialog, nested destination created, failed model did not prevent either image.", flush=True)

# A changed image and an existing OBJ group must both return to individual review.
before_batch = records()
write_dds(last_image, (255, 0, 0, 255))
execute("reject-batch-refresh", [
    perform("command.126"), f"drop-file\tcontent.entries\t{last_image}\t{source}",
    wait_for("modal.title", "label", "Import assets"), perform("modal.save"),
    wait_for("status.message", "label-prefix", "Imported 0 of 2 files · 2 failed · Last.dds"),
    "assert-missing\tmodal",
])
assert records() == before_batch, "Batch import refreshed a reviewed image or model"

project = run / "ChairProject" / "Chairs.tproject"


def cli(*arguments):
    result = subprocess.run([args.exe, *arguments], env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                            capture_output=True, text=True, encoding="utf-8", timeout=180)
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    return result.stdout


cli("--project", project, "--init-project", "Chair authoring")
main = project.parent / "Content" / "Scenes" / "Main.tscene"
furniture = project.parent / "Content" / "Furniture"
furniture.mkdir(parents=True)
chair = run / "Chair.obj"
write_chair(chair)
execute("chair-import-and-first-placement", [
    perform("command.126"), perform("content.add"), perform("content.asset_new.material"),
    perform("modal.asset_value", "set-value", "Painted Wood"), perform("modal.apply"),
    *open_import(chair), perform("import.destination", "set-value", str(furniture)),
    perform("modal.save"),
    *accept_review(),
    wait_for("status.message", "label-prefix", "Imported Chair.obj"),
    "assert\tstatus.place\tlabel\tPlace in Scene",
    perform("status.place"),
    perform("details.field.1", "set-value", "-0.8"), perform("details.field.2", "set-value", "-0.5"),
    perform("details.field.3", "set-value", "3"),
    *menu_command(659),
])
chair_scene_path = furniture / "Chair" / "Chair.tscene"
chair_scene = read(chair_scene_path)
chair_source_bytes = fixture_io.read(chair_scene_path)
chair_id = chair_scene["id"]


def chair_instances():
    return [entity for entity in read(main)["payload"]["graph"]["entities"]
            if entity.get("scene_instance", {}).get("source") == chair_id]


first_placement, = chair_instances()
execute("place-second-chair", [
    perform("command.126"), perform("content.asset_search", "set-value", chair_scene["name"]),
    f"click\tcontent.level.{chair_id}\tright", perform("browser.place_scene"),
    perform("details.field.1", "set-value", "0.8"), perform("details.field.2", "set-value", "-0.5"),
    perform("details.field.3", "set-value", "3"),
    *menu_command(101),
])
left, right = sorted(chair_instances(), key=lambda item: item["position"][0])
assert left == first_placement and left["id"] != right["id"], (left, right)
assert left["position"][0] < 0 < right["position"][0], (left, right)

resolved = list(csv.DictReader(io.StringIO(cli("--open", main, "--list-entities")), delimiter="\t"))
members_by_instance = {int(row["instance"]): int(row["id"]) for row in resolved
                       if row["origin"] == "linked-member" and row["source"] == chair_id and row["components"] == "static-mesh"}
left_widget = f"outliner.entity.{members_by_instance[left['id']]}"
right_widget = f"outliner.entity.{members_by_instance[right['id']]}"
finish, = (record for record in records().values() if record["name"] == "Painted Wood")
slot = "details.mesh_component.material.0"


def assert_material(name):
    return f"assert\t{slot}\tlabel\t{name}"


execute("chair-instance-override-and-undo", [
    perform(left_widget), assert_material("CherryWood"), perform(slot), perform(f"asset.choice.{finish['id']}"),
    assert_material("Painted Wood"),
    "assert\tdetails.composition.override_count\tlabel\t1 local override",
    perform(right_widget), assert_material("CherryWood"),
    "assert\tdetails.composition.override_count\tlabel\tUsing source properties",
    perform(left_widget), *menu_command(109), assert_material("CherryWood"),
    *menu_command(110), assert_material("Painted Wood"),
    perform("title.close"), wait_for("modal.save", "label", "Save"),
    "assert\tmodal.discard\tlabel\tDiscard", perform("modal.cancel"),
    assert_material("Painted Wood"), "assert\tstatus.save\tlabel\tUnsaved (1)",
    "snapshot\tOne chair with a local material override",
    perform("title.close"), wait_for("modal.save", "label", "Save"), perform("modal.save"),
])
left, right = sorted(chair_instances(), key=lambda item: item["position"][0])
override, = left["scene_instance"]["overrides"]
assignment, = override["properties"]
assert assignment["property"].startswith("/components/static_mesh/materials/") and assignment["value"] == finish["id"], left
assert not right["scene_instance"].get("overrides"), right
assert fixture_io.read(chair_scene_path) == chair_source_bytes, "Saving the instance override rewrote its shared source"


def project_files():
    return {path: path.read_bytes() for path in project.parent.rglob("*") if path.is_file()}


saved_files = project_files()
execute("chair-reopen-and-check-overrides", [
    perform(left_widget), assert_material("Painted Wood"),
    perform(right_widget), assert_material("CherryWood"),
    perform(left_widget), perform("details.composition.edit_source_in_context"),
    assert_material("CherryWood"), perform("details.visibility.visible"),
    perform("details.source_edit.exit"), assert_material("Painted Wood"),
    "assert\tstatus.save\tlabel\tUnsaved (1)",
    perform("title.close"), wait_for("modal.discard", "label", "Discard"), perform("modal.discard"),
])
assert project_files() == saved_files, "Discarding a shared source edit changed the saved project"
def decode_png_rgb(path):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    cursor, header, payload = 8, None, bytearray()
    while cursor < len(data):
        length, = struct.unpack_from(">I", data, cursor)
        kind = data[cursor + 4:cursor + 8]
        chunk = data[cursor + 8:cursor + 8 + length]
        crc, = struct.unpack_from(">I", data, cursor + 8 + length)
        assert (zlib.crc32(kind + chunk) & 0xFFFFFFFF) == crc, (path, kind)
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", chunk)
        elif kind == b"IDAT":
            payload.extend(chunk)
        elif kind == b"IEND":
            break
        cursor += length + 12
    width, height, bits, color, compression, filtering, interlace = header
    channels = {2: 3, 6: 4}[color]
    assert bits == 8 and not (compression or filtering or interlace), header
    stride = width * channels
    raw = zlib.decompress(payload)
    assert len(raw) == height * (stride + 1), (len(raw), width, height, channels)
    rows, prior = [], bytearray(stride)
    for y in range(height):
        base = y * (stride + 1)
        mode = raw[base]
        row = bytearray(raw[base + 1:base + 1 + stride])
        for i in range(stride):
            left_byte = row[i - channels] if i >= channels else 0
            up_byte = prior[i]
            up_left = prior[i - channels] if i >= channels else 0
            if mode == 1:
                row[i] = (row[i] + left_byte) & 0xFF
            elif mode == 2:
                row[i] = (row[i] + up_byte) & 0xFF
            elif mode == 3:
                row[i] = (row[i] + ((left_byte + up_byte) >> 1)) & 0xFF
            elif mode == 4:
                p = left_byte + up_byte - up_left
                pa, pb, pc = abs(p - left_byte), abs(p - up_byte), abs(p - up_left)
                predictor = left_byte if pa <= pb and pa <= pc else (up_byte if pb <= pc else up_left)
                row[i] = (row[i] + predictor) & 0xFF
            elif mode != 0:
                raise AssertionError(f"Unsupported PNG filter {mode}")
        rows.append(row)
        prior = row
    return width, height, channels, rows


capture = run / "chair-capture"
report = run / "chair-capture.json"
cli("--open", main, "--capture-dir", capture, "--capture-report", report,
    "--output", "base-color", "--technique", "filtered", "--size", "320x180")
png, = capture.glob("*.png")
width, height, channels, scanlines = decode_png_rgb(png)
assert (width, height) == (320, 180), (width, height)
left_neutral = left_cherry = right_neutral = right_cherry = 0
for row in scanlines:
    for x in range(width):
        r, g, b = row[x * channels], row[x * channels + 1], row[x * channels + 2]
        neutral = r >= 80 and max(r, g, b) - min(r, g, b) <= 3
        cherry = r - g >= 60 and g > b
        if x < width // 2:
            left_neutral += neutral
            left_cherry += cherry
        else:
            right_neutral += neutral
            right_cherry += cherry
assert left_neutral >= 100 and left_cherry == 0, (left_neutral, left_cherry)
assert right_cherry >= 100 and right_neutral == 0, (right_cherry, right_neutral)
assert read(report)["status"] == "success" and project_files() == saved_files
print("PASS Chair Scene: local override, Undo/Redo, Cancel, Save, reopen, Discard source edit and base-color capture.", flush=True)
