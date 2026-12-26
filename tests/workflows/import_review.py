"""Review one static building through editor import, offline reopen and relink."""
import base64
import hashlib
import sqlite3
import copy
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

import project_fixture as catalog
from native_editor import wait_for
from queued_import_save import exercise as queued_import

ENGINE = Path(sys.argv[1]).resolve(strict=True)
FIXTURE = Path(__file__).resolve().parents[1] / "fixtures/rendering/Sources/Textured.gltf"
VARIANTS = "KHR_materials_variants"
TEXEL = bytes((128, 83, 219, 255))


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def building(source):
    model = json.loads(FIXTURE.read_bytes())
    # Two halves of a facade, repeated by the two nodes in the fixture.
    model["meshes"][0]["name"] = "Facade"
    model["accessors"][4]["count"] = 3
    model["accessors"].append(dict(model["accessors"][4], byteOffset=6))
    primitives = model["meshes"][0]["primitives"]
    primitives.append(dict(copy.deepcopy(primitives[0]), indices=5, material=1))
    model["extensionsUsed"] = [VARIANTS]
    model["extensions"] = {VARIANTS: {"variants": [{"name": "Winter"}]}}
    primitives[0]["extensions"] = {VARIANTS: {"mappings": [{"material": 1, "variants": [0]}]}}
    first = model["materials"][0]
    first["pbrMetallicRoughness"].update(metallicFactor=0.5, roughnessFactor=0.25)
    other = copy.deepcopy(first)
    other["name"] = "Glass"
    del other["emissiveTexture"]
    model["materials"].append(other)
    images = model["images"]
    mask = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"\0" + TEXEL)) + chunk(b"IEND", b""))
    images[0]["uri"] = "data:image/png;base64," + base64.b64encode(mask).decode()
    images[3]["uri"] = images[0]["uri"]
    source.parent.mkdir()
    source.with_name("Normal.png").write_bytes(base64.b64decode(images[2]["uri"].split(",")[1]))
    images[2]["uri"] = "Normal.png"
    source.write_text(json.dumps(model))
    return model, mask


def project_command(*args):
    subprocess.run([ENGINE, "--project", project, *args], env=environment, check=True, timeout=60)


def documents():
    return {r["name"]: r for _, r in catalog.documents(project)}


def edit(widget, value):
    return f"perform\t{widget}\tset-value\t{value}"


def click(widget):
    return f"perform\t{widget}\tactivate"


def wait(widget, field, value):
    return f"wait-for\t{widget}\t{field}\t{value}\t20000"


def menu(command):
    return [click("status.save"), click(f"command.{command}.menu")]


def inspect(source, *, place=False):
    return [*menu(664), wait("modal.title", "label", "Import assets"), edit("import.source", source),
            "assert-missing\timport.mode", "assert-missing\timport.replay", *([click("import.place")] if place else []), click("modal.save")]


def execute(phase, steps, on_review=None):
    print(phase, flush=True)
    script = root / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = root / f"{phase}.jsonl"

    def reviewed():
        return any(line.startswith(b'{"op":"snapshot"') and line.endswith(b"\n") and json.loads(line)["label"] == "Reviewed"
                   for line in output.read_bytes().splitlines(keepends=True))

    with output.open("wb") as stream, subprocess.Popen(
        [ENGINE, "--open", project, "--ui-script", script], env=dict(environment, LOCALAPPDATA=str(root / phase)),
        stdout=stream, stderr=subprocess.STDOUT
    ) as process:
        try:
            if on_review:
                wait_for(lambda: reviewed() or process.poll() is not None, "import review", timeout=30)
                if reviewed():
                    on_review()
                    (root / f"{phase}.changed").touch()
            process.wait(timeout=120)
        finally:
            if process.poll() is None:
                process.kill()
    lines = output.read_text(encoding="utf-8", errors="replace").splitlines()
    if process.returncode:
        print("\n".join(line for line in lines if not line.startswith('{"op":"snapshot"'))[-3000:])
        raise subprocess.CalledProcessError(process.returncode, process.args)
    assert any(line.startswith('{"op":"complete"') for line in lines), output
    snapshots = [json.loads(line) for line in lines if line.startswith('{"op":"snapshot"')]
    return {event["label"]: {node["id"]: node["label"] for node in event["nodes"]} for event in snapshots}


work = Path(__file__).resolve().parents[2] / ".codex/temp"
work.mkdir(parents=True, exist_ok=True)
root = Path(tempfile.mkdtemp(prefix="review-", dir=work))
print(root, flush=True)
project = root / "Images" / "Images.tproject"
environment = dict(os.environ, TAJSENGINE_DERIVED_DATA=str(root / "Cache"))
source = root / "Original" / "Building.gltf"
model, mask = building(source)
project_command("--init-project", "Review")
ready = wait("import.review.accept", "enabled", "true")
cancel = click("import.review.cancel")
accept = click("import.review.accept")


def check_inputs(record, path):
    provenance = record["source"]
    assert provenance["path"] == path.as_posix(), provenance
    assert "snapshot" not in provenance
    entries = provenance["inputs"]
    with sqlite3.connect(project) as db:
        assert db.execute("SELECT COUNT(*) FROM objects WHERE hash=?", (hashlib.sha256(path.read_bytes()).hexdigest(),)).fetchone() == (0,)
    expected = [path, path.with_name("Normal.png")]
    assert sorted(item["path"] for item in entries) == sorted(p.name for p in expected), entries
    for original in expected:
        entry, = [item for item in entries if item["path"] == original.name]
        assert entry["bytes"] == original.stat().st_size
        assert entry["sha256"] == hashlib.sha256(original.read_bytes()).hexdigest()


def check_graph(records, name):
    scene = records[name]
    mesh = records["Facade"]
    assert scene["kind"] == "scene" and mesh["kind"] == "static_mesh"
    assert [entity["components"]["static_mesh"]["mesh"] for entity in scene["payload"]["graph"]["entities"]
            if "static_mesh" in entity.get("components", {})] == [mesh["id"]] * 2
    mask_asset = records["Base color and cutout"]
    independent = records["Painted marks"]
    assert mask_asset["id"] != independent["id"]
    for texture in (mask_asset, independent):
        assert texture["kind"] == "texture_2d" and texture["payload"]["extent"] == [1, 1]
        assert catalog.object_bytes(project, texture["payload"]["image"]["sha256"]) == mask
    for name in ("Painted metal", "Glass"):
        assert records[name]["kind"] == "material"
        params = records[name]["payload"]["parameters"]
        assert params["base_color_texture"]["texture"] == mask_asset["id"]
        assert params["normal_texture"]["texture"] == records["Normal pattern"]["id"]
    return scene["id"]


def check_placement(records, scene):
    placements = [e for e in records["Main"]["payload"]["graph"]["entities"]
                  if e.get("scene_instance", {}).get("source") == scene]
    assert len(placements) == 1, placements
    return placements[0]


def saved_files():
    return {path: path.read_bytes() for path in project.parent.rglob("*") if path.is_file()}


def refresh(action):
    return [click("command.126"), edit("content.asset_search", "Building"),
            f"click\tcontent.level.{scene_id}\tright", click("browser.scene_" + action)]


def retry_image(path, contents, kind):
    path.write_bytes(b"bad image")
    initial = documents()
    # SQLite maintains a shared memory index and an empty write-ahead log while the editor is open.
    transient = {Path(str(project) + "-shm"), Path(str(project) + "-wal")}

    def persistent_files():
        return {path: data for path, data in saved_files().items() if path not in transient}

    before = persistent_files()

    def repair():
        assert persistent_files() == before, "Inspecting invalid image published project files"
        assert documents() == initial, "Review published a catalog entry"
        path.write_bytes(contents)

    settings = []
    if kind == "texture_2d":
        for key, option in (("image.color", "linear"), ("image.compression", "none"), ("image.mips", "off")):
            settings.extend([click("import.review.row." + key), click("import.review.choice." + option), ready])
    else:
        settings = ["assert-missing\timport.review.row.image.color", "assert-missing\timport.review.row.image.mips"]
    execute(path.stem, [
        *inspect(path), wait("import.review.accept", "enabled", "false"), "snapshot\tReviewed",
        f"wait-file\t{root / (path.stem + '.changed')}", click("import.review.retry"), ready,
        click("import.review.row.image"), "assert\timport.review.images.after\trole\timage", *settings, accept,
        wait("status.message", "label-prefix", "Imported " + path.name),
    ], on_review=repair)
    saved = documents()
    image = saved.pop(path.stem)
    assert saved == initial, "Image approval changed unrelated documents"
    assert image["kind"] == kind, image
    assert image["source"]["options"]["source_mode"] == "standalone"
    assert catalog.object_bytes(project, image["payload"]["image"]["sha256"]) == contents
    if kind == "texture_2d":
        policy = image["payload"]
        assert policy["color_space"] == "linear" and not policy["generate_mips"]
        assert policy["compression_override"] and policy["compression"] == "none"
    return image


swatch = retry_image(root / "Swatch.png", mask, "texture_2d")
retry_image(root / "Sunset.pfm", b"PF\n2 1\n-1.0\n" + struct.pack("<6f", 0.125, 0.5, 0.75, 4, 2, 1),
            "environment_texture")

replacement = source.with_name("Normal.png")
execute("image-relink", [
    click("command.126"), edit("content.asset_search", "Swatch"),
    f"click\tcontent.asset.{swatch['id']}\tright", click("asset.relink"),
    edit("import.source", replacement), click("modal.save"), ready, click("import.review.row.image"),
    "assert\timport.review.images.before\tvalue\t1 × 1", "assert\timport.review.images.after\tvalue\t16 × 8",
    edit("import.review.search", "compression"), "assert-missing\timport.review.row.image.mips",
    click("import.review.row.image.compression"), "snapshot\tImage policy", accept,
    wait("status.message", "label-prefix", "Reimported Normal.png"),
])
updated = documents()["Swatch"]
assert updated["id"] == swatch["id"] and updated["payload"]["extent"] == [16, 8]
for key in ("color_space", "generate_mips", "compression_override", "compression"):
    assert updated["payload"][key] == swatch["payload"][key], key
assert catalog.object_bytes(project, updated["payload"]["image"]["sha256"]) == replacement.read_bytes()

project = root / "Project" / "Study.tproject"
project_command("--init-project", "Review")
before = saved_files()
proposal = execute("cancel", [
    *inspect(source), ready, wait("import.review.summary", "label-prefix", "Building.gltf"),
    "assert\timport.review.entries\trole\ttree", "perform\timport.review.split\tincrement",
    "assert\timport.review.row.node:0\tlabel\tNode · Left panel",
    "perform\timport.review.row.scene\tcollapse", "assert-missing\timport.review.row.node:0",
    "perform\timport.review.row.scene\texpand", "assert\timport.review.row.node:1\tlabel\tNode · Right panel",
    edit("import.review.search", "Painted metal"), "assert-missing\timport.review.row.node:0",
    click("import.review.row.map:material:name:Painted metal"), click("import.review.details"), "snapshot\tProposal", cancel,
    "assert\tstatus.save\tlabel\tSaved", click("status.save"), "assert\tcommand.669.menu\tenabled\tfalse",
])["Proposal"]
for expected in ("Painted metal", "base_color_texture", "UV0", "normal_texture"):
    assert expected in proposal["import.review.detail"], proposal["import.review.detail"]
assert saved_files() == before, "Review or cancellation published files"

blocked = wait("import.review.accept", "enabled", "false")
# Only the first triangle's Winter variant lacks its requested chart.
invalid = copy.deepcopy(model)
invalid["materials"][1]["pbrMetallicRoughness"]["baseColorTexture"]["texCoord"] = 1
invalid["meshes"][0]["primitives"][1]["attributes"]["TEXCOORD_1"] = 2
source.write_text(json.dumps(invalid))
invalid["meshes"][0]["primitives"][0]["attributes"]["TEXCOORD_1"] = 2
uv = execute("chart", [
    *inspect(source), blocked, "snapshot\tReviewed", f"wait-file\t{root / 'chart.changed'}",
    click("import.review.retry"), ready, cancel,
], on_review=lambda: source.write_text(json.dumps(invalid)))["Reviewed"]
for part in ("Facade", "Winter", "base_color_texture", "UV1"):
    assert part in uv["import.review.detail"], uv["import.review.detail"]
assert saved_files() == before
source.write_text(json.dumps(model))

normal = source.with_name("Normal.png")
original = normal.read_bytes()
execute("stale", [*inspect(source), ready, "snapshot\tReviewed", f"wait-file\t{root / 'stale.changed'}",
                  accept, wait("status.message", "label-prefix", "Import source changed"),
                  "assert\tstatus.save\tlabel\tSaved"], on_review=lambda: normal.write_bytes(mask))
assert saved_files() == before, "A stale approval wrote the changed dependency"
normal.write_bytes(original)

existing = {record["id"] for _, record in catalog.documents(project)}
history = execute("place", [
    *inspect(source, place=True), ready, edit("import.review.search", "compression"),
    "perform\timport.review.check.compression:map:texture:name:Normal pattern\ttoggle",
    "perform\timport.review.check.compression:map:texture:name:Base color and cutout\ttoggle",
    "assert\timport.review.choice.automatic\tlabel\tAuto (per texture)",
    click("import.review.choice.none"), ready, accept,
    wait("status.message", "label-prefix", "Imported Building.gltf and placed linked instance"),
    "assert\tstatus.save\tlabel\tUnsaved (1)",
    *menu(671), "snapshot\tUndo import", edit("history.review.search", "Painted marks"),
    "assert\thistory.apply\tenabled\ttrue", "key\tEscape", *menu(669),
    *menu(671), "snapshot\tRedo import", "key\tEscape", *menu(670),
    *menu(659), wait("status.save", "label", "Saved"),
])
initial = documents()
# A menu hint can be abbreviated. The full action must name the placement
# host and every newly published document on both sides of the history.
affected = sorted(record["name"] for _, record in catalog.documents(project)
                  if record["id"] not in existing or record["id"] == initial["Main"]["id"])
for action in ("Undo import", "Redo import"):
    displayed = history[action]["history.review.detail"].splitlines()
    assert sorted(displayed) == affected, (action, displayed, affected)
for name in ("Normal pattern", "Base color and cutout"):
    assert initial[name]["payload"]["compression_override"] and initial[name]["payload"]["compression"] == "none"
assert not initial["Painted marks"]["payload"]["compression_override"]
scene_id = check_graph(initial, "Building")
placement = check_placement(initial, scene_id)
assert initial["Building"]["source"]["options"]["source_mode"] == "standalone"
check_inputs(initial["Building"], source)
metal = initial["Painted metal"]["id"]
assert initial["Painted metal"]["payload"]["parameters"]["emissive_texture"]["texture"] == initial["Painted marks"]["id"]
project_command("--set-asset-property", metal, "metallic", "0.125", "--clear-material-texture", metal, "emissive_texture")
# Seed an authored assignment on just the first triangle via the Development fixture writer.
mesh_path, mesh = next((p, r) for p, r in catalog.documents(project) if r["kind"] == "static_mesh")
slot = mesh["payload"]["material_slots"][0]
assert slot["material"] == metal
slot["material"] = initial["Glass"]["id"]
catalog.seed(mesh_path, json.dumps(mesh))
folder = project.parent / "Content" / "Exterior"
folder.mkdir(parents=True)
execute("move", [click("command.126"), edit("content.asset_search", "Facade"),
                 f"click\tcontent.asset.{mesh['id']}\tright", click("asset.move"),
                 edit("modal.asset_value", "Exterior"), click("modal.apply"),
                 *menu(659), wait("status.save", "label", "Saved")])
moved = folder / mesh_path.name
assert json.loads(catalog.read(moved))["id"] == mesh["id"]

source = source.parent.rename(root / "Relocated") / source.name
environment["TAJSENGINE_DERIVED_DATA"] = str(root / "Cold")
main = project.parent / "Content" / "Scenes" / "Main.tscene"
report = root / "report.json"
subprocess.run([ENGINE, "--open", main, "--capture-dir", root / "Capture", "--capture-report", report,
                "--output", "base-color", "--technique", "filtered", "--size", "320x180"],
               env=environment, timeout=90, check=True)
capture = json.loads(report.read_bytes())
assert capture["status"] == "success"
rendered, = capture["scenes"]
assert [(m["name"], m["triangles"]) for m in rendered["mesh_payloads"]] == [("Facade", 1)] * 2
prepared, = [t for t in rendered["texture_payloads"] if (t["width"], t["height"]) == (1, 1)]
assert prepared["dxgi_format"] == 29 and prepared["payload_bytes"] == 4  # R8G8B8A8_UNORM_SRGB
assert sum(t["width"] == 16 and t["height"] == 8 and t["dxgi_format"] == 28
           for t in rendered["texture_payloads"]) == 2  # linear normal and packed masks
# The cold cache contains only this capture's products. Compare the raw single-pixel payload.
assert any(path.read_bytes().endswith(TEXEL) for path in (root / "Cold").rglob("*.product"))
assert any((root / "Capture").glob("*.png"))
before = saved_files()
execute("offline", [*refresh("reimport"), "assert\tmodal.title\tlabel\tReimport from File…",
                    wait("modal.error", "label-prefix", "Original unavailable"),
                    "assert-missing\timport.replay", "assert\timport.source.browse\tenabled\ttrue", "key\tEscape"])
assert saved_files() == before
assert check_placement(documents(), scene_id) == placement

model["meshes"][0]["primitives"].reverse()
model["materials"][0]["pbrMetallicRoughness"].update(roughnessFactor=0.75, metallicFactor=0.625)
del model["materials"][0]["emissiveTexture"]
model["images"].pop()
model["textures"].pop()
source.write_text(json.dumps(model))
normal = source.with_name("Normal.png")
missing = normal.rename(root / "Normal.png")
relink = [*refresh("relink"), edit("import.source", source), click("modal.save")]
before = saved_files()
missing_image = wait("import.review.title", "label", "Missing external image")
problem = execute("missing", [*relink, blocked, missing_image, "snapshot\tMissing normal", cancel])
assert "Normal.png" in problem["Missing normal"]["import.review.detail"]
assert saved_files() == before
conflict = execute("repair", [
    *relink, blocked, missing_image, "snapshot\tReviewed", f"wait-file\t{root / 'repair.changed'}",
    click("import.review.retry"), wait("import.review.title", "label-prefix", "Conflict"),
    "assert\timport.review.accept\tenabled\tfalse", "snapshot\tConflict",
    click("import.review.choice.local"), ready, accept,
    wait("status.message", "label-prefix", "Reimported Building.gltf"),
], on_review=lambda: missing.rename(normal))["Conflict"]
assert "Painted metal:metallic" in conflict["import.review.title"]
assert conflict["import.review.detail"] == "Previous 0.5, local 0.125, source 0.625"
assert any("Removed" in title for title in conflict.values())
final = documents()
assert check_graph(final, "Building") == scene_id
check_inputs(final["Building"], source)
assert check_placement(final, scene_id) == placement
assert final["Painted metal"]["id"] == metal
params = final["Painted metal"]["payload"]["parameters"]
assert (params["roughness"], params["metallic"]) == (0.75, 0.125)
assert not params.get("emissive_texture")
saved = json.loads(catalog.read(moved))
assert saved["id"] == mesh["id"]
assert saved["payload"]["sections"][1]["slot"] == slot["id"]
assert {"slot": slot["id"], "material": slot["material"]} in saved["payload"]["material_variants"][0]["materials"]
assert any(s["id"] == slot["id"] and s["material"] == slot["material"] for s in saved["payload"]["material_slots"])
execute("reopen", [*refresh("reimport"), click("modal.save"), ready, cancel])

# A fresh project with a real GLB BIN chunk exercises the alternative container.
project = root / "Control" / "Binary.tproject"
project_command("--init-project", "Control")
binary = root / "Binary" / "Control.glb"
control = building(binary)[0]
buffer = base64.b64decode(control["buffers"][0].pop("uri").split(",")[1])


def write_control():
    header = json.dumps(control).encode()
    header += b" " * (-len(header) % 4)
    binary.write_bytes(struct.pack("<4sIII4s", b"glTF", 2, 28 + len(header) + len(buffer), len(header), b"JSON")
                       + header + struct.pack("<I4s", len(buffer), b"BIN\0") + buffer)


write_control()
execute("binary", [*inspect(binary), ready, accept, wait("status.message", "label-prefix", "Imported Control.glb")])
check_graph(documents(), "Control")

# Fail persistence after approval. Keep the whole working transaction available for Undo and Redo.
project = root / "Failure" / "Failure.tproject"
project_command("--init-project", "Failure")
baseline = documents()
collision = project.parent / "Content/Control/Control.tscene"
collision.mkdir(parents=True)
failed_save = execute("failure", [
    *inspect(binary), ready, accept, wait("status.message", "label-prefix", "Imported Control.glb"),
    "snapshot\tFailed", *menu(669), "assert\tstatus.save\tlabel\tSaved",
    *menu(670), "assert\tstatus.save\tlabel\tUnsaved (1)",
])["Failed"]
assert "Save failed" in failed_save["status.message"], failed_save["status.message"]
assert failed_save["status.save"] == "Unsaved (1)"
assert documents() == baseline

# Accept a tracked import while a writer holds the project lock. Only the queued Scene edit may persist.
queued_import(ENGINE, root / "Queue", [659], reviewed_source=binary)
project = root / "Queue" / "Queue.tproject"
reference = documents()
assert reference["Control"]["source"]["options"]["source_mode"] == "standalone"
check_inputs(reference["Control"], binary)
# A local roughness edit and incoming metallic change share one material.
control["materials"][0]["pbrMetallicRoughness"]["metallicFactor"] = 0.875
write_control()
before = saved_files()
dirty = execute("dirty", [
    click("command.126"), edit("content.asset_search", "Painted metal"),
    click("content.asset." + reference["Painted metal"]["id"]), edit("asset_inspector.material.roughness", "0.375"),
    click("document.tab.1"), edit("content.asset_search", "Control"),
    f"click\tcontent.level.{reference['Control']['id']}\tright", click("browser.scene_reimport"),
    click("modal.save"), ready, "snapshot\tDeferred", accept,
    wait("status.message", "label-prefix", "Reimported Control.glb"), "snapshot\tAccepted",
    click("document.tab.2"), "assert\tasset_inspector.material.roughness\tvalue\t0.375",
    "assert\tasset_inspector.material.metallic\tvalue\t0.875",
])
assert "Save deferred" in dirty["Deferred"]["import.review.row.dirty"]
assert "Unsaved" in dirty["Accepted"]["status.save"]
assert saved_files() == before, "Approval silently persisted pre-existing dirty edits"
binary = binary.parent.rename(root / "Moved") / binary.name
subprocess.run([ENGINE, "--storage", "verify-meshes", project], check=True, timeout=60,
               env=dict(environment, TAJSENGINE_DERIVED_DATA=str(root / "ColdBinary")))
before = saved_files()
failed = subprocess.run([ENGINE, "--project", project, "--reimport-asset", reference["Control"]["id"]],
                        env=environment, capture_output=True, timeout=60)
assert failed.returncode and saved_files() == before, "Track original must not silently fall back to a snapshot"

# Cancelling a replacement must leave the original locator, material and native IDs alone.
control_id = reference["Control"]["id"]
control_menu = [click("command.126"), edit("content.asset_search", "Control"),
                f"click\tcontent.level.{control_id}\tright"]
refresh_control = [*control_menu, click("browser.scene_reimport")]
accept_control = [click("modal.save"), ready, accept, wait("status.message", "label-prefix", "Reimported Control.glb")]


def verify_control(metallic):
    records = documents()
    assert records["Control"]["id"] == control_id
    material = records["Painted metal"]
    assert material["id"] == reference["Painted metal"]["id"]
    assert material["payload"]["parameters"]["metallic"] == metallic
    check_inputs(records["Control"], binary)


execute("member-cancel", [
    click("command.126"), edit("content.asset_search", "Painted metal"),
    f"click\tcontent.asset.{reference['Painted metal']['id']}\tright", click("asset.reimport"),
    "assert\tmodal.title\tlabel\tReimport from File…", edit("import.source", binary),
    click("modal.save"), ready, cancel,
])
assert saved_files() == before
execute("reconnect", [*refresh_control, edit("import.source", binary), *accept_control])
verify_control(0.875)
control["materials"][0]["pbrMetallicRoughness"]["metallicFactor"] = 0.25
write_control()
execute("refresh", [*refresh_control, *accept_control])
verify_control(0.25)

# Picking a hierarchy policy must keep the review open and leave publication to Apply.
before = saved_files()
control["nodes"][1]["name"] = "Replacement panel"
write_control()
layout = [*refresh_control, click("modal.save"), wait("import.review.title", "label", "Hierarchy changed"),
          "assert\timport.review.accept\tenabled\tfalse", click("import.review.choice.replace"),
          "assert\tmodal.title\tlabel\tReview reimport", "assert\timport.review.accept\tenabled\ttrue",
          "assert\timport.review.accept\tlabel\tApply changes",
          "assert\timport.review.layout\tlabel\tLayout will be replaced when you apply changes."]
execute("layout-cancel", [*layout, click("import.review.choice.preserve"),
                          "assert\timport.review.layout\tlabel\tCurrent layout will be kept.", cancel])
assert saved_files() == before
execute("layout-replace", [*layout, accept, wait("status.message", "label-prefix", "Reimported Control.glb")])
assert any(entity["name"] == "Replacement panel" for entity in documents()["Control"]["payload"]["graph"]["entities"])
execute("layout-stable", [*refresh_control, click("modal.save"), ready,
                          "assert\timport.review.title\tlabel\tReimport summary", cancel])

# Moving loose originals must keep every saved member refreshable after reopening.
project = root / "Moves" / "Moves.tproject"
project_command("--init-project", "Moves")
folder = project.parent / "Content/Source"
target = folder / "glTF"
target.mkdir(parents=True)
control["images"][2]["uri"] = "data:image/png;base64," + base64.b64encode(binary.with_name("Normal.png").read_bytes()).decode()
binary = folder / "Control.glb"
write_control()
second = folder / "Other.glb"
second.write_bytes(binary.read_bytes())
execute("move-import", [click("command.126"), f"drop-file\tcontent.entries\t{binary}\t{second}",
                        wait("modal.title", "label", "Import assets"), click("modal.save"),
                        wait("status.message", "label-prefix", "Imported 2 of 2 files")])
originals = documents()
execute("move-originals", [click("command.126"), edit("content.asset_search", ".glb"),
                           f"perform\tcontent.path.{binary.as_posix()}\tselect",
                           f"perform\tcontent.path.{second.as_posix()}\tadd-to-selection",
                           click("content.actions"), click("browser.move"), edit("modal.asset_value", target), click("modal.apply")])
for path in (binary, second):
    assert not path.exists() and (target / path.name).exists()
    record = documents()[path.stem]
    assert record["id"] == originals[path.stem]["id"]
    assert record["source"]["path"] == f"Content/Source/glTF/{path.name}"
    project_command("--reimport-asset", record["id"])


def rename_original(path, name):
    execute("rename-" + name, [click("command.126"), edit("content.asset_search", path.name),
                               f"click\tcontent.path.{path.as_posix()}\tright", click("browser.rename"),
                               edit("modal.asset_value", name), click("modal.apply")])


# A filename change must preserve the input digest and allow normal refresh.
rename_original(target / binary.name, "Renamed.glb")
renamed = target / "Renamed.glb"
assert renamed.exists()
accepted = documents()["Control"]
assert accepted["source"]["inputs"][0]["sha256"] == originals["Control"]["source"]["inputs"][0]["sha256"]
assert Path(accepted["source"]["original_path"]) == renamed
project_command("--reimport-asset", accepted["id"])

# Explicit directory repair validates every candidate before publishing any changes.
external = target.rename(folder / "External")
repair = [ENGINE, "--storage", "repair-sources", project, target, external]
changed = external / second.name
good = changed.read_bytes()
changed.write_bytes(good[:-1] + bytes([good[-1] ^ 1]))
before = saved_files()
failed = subprocess.run(repair, env=environment, capture_output=True, timeout=60)
assert failed.returncode and b"fingerprint" in failed.stderr and saved_files() == before
changed.write_bytes(good)
subprocess.run(repair, env=environment, check=True, timeout=60)
for _, member in catalog.documents(project):
    locator = member.get("source", {})
    if "group" in locator:
        assert Path(locator["original_path"]).parent == external
        assert locator["path"].startswith("Content/Source/External/")
for name in ("Control", "Other"):
    project_command("--reimport-asset", originals[name]["id"])
subprocess.run([ENGINE, "--storage", "verify", project], env=environment, check=True, timeout=60)

# Moving one texture would strand the glTF. Moving the containing folder keeps the reference valid.
source = folder / "FacadeInputs/Facade.gltf"
building(source)
execute("dependency-import", [*inspect(source), ready, accept, wait("status.message", "label-prefix", "Imported Facade.gltf")])
normal = source.with_name("Normal.png")
before = saved_files()
rename_original(normal, "Disconnected.png")
assert normal.exists() and saved_files() == before
rename_original(source.parent, "CompleteInputs")
facade, = [record for path, record in catalog.documents(project) if path.name == "Facade.tscene"]
assert facade["source"]["path"] == "Content/Source/CompleteInputs/Facade.gltf"
project_command("--relink-source", facade["id"], folder / "CompleteInputs/Facade.gltf")
