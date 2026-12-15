"""Exercise terrain stroke capture, one-step history, LOD controls and sky settings in the Windows editor.

Creates an isolated native project. UI events cross presented frames and use the
same tree capture/keyboard dispatch as native input. The report proves authoring
and persistence; it does not claim visual agreement with a reference renderer.
"""

import argparse
import hashlib
import json
import math
import os
import project_catalog as fixture_io
from pathlib import Path
import struct
import subprocess
import tempfile
import time


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [str(value)]))


def menu(action):
    return [perform("status.save"), perform(f"command.{action}.menu")]


def pointer(action, u=.5, v=.5, widget="asset_inspector.terrain.map"):
    return f"pointer\t{action}\t{widget}\t{u}\t{v}"


def value(widget, expected):
    return f"assert\t{widget}\tvalue\t{expected}"


def label(widget, expected):
    return f"assert\t{widget}\tlabel\t{expected}"


def read(path):
    return json.loads(fixture_io.read(path))


def sha256(path):
    if path.suffix.lower() in (".tasset", ".tscene", ".tproject"):
        return hashlib.sha256(fixture_io.read(path)).hexdigest()
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda path: Path(path).resolve(strict=True))
    parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated project, UI scripts and traces.")
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-procedural-ui-"))
    if args.artifacts:
        run.mkdir(parents=True)
    project = run / "Project" / "Procedural.tproject"
    phases = []
    print(f"Artifacts: {run}", flush=True)

    def cli(*arguments):
        command = [str(args.exe), *map(str, arguments)]
        completed = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", timeout=80,
                                   env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")))
        if completed.returncode:
            raise RuntimeError(completed.stdout + completed.stderr)
        return completed.stdout

    def execute(name, steps):
        script = run / f"{name}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        output = run / f"{name}.jsonl"
        command = [str(args.exe), "--open", str(project), "--ui-script", str(script)]
        start = time.monotonic()
        with output.open("wb") as log:
            completed = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=240,
                                       env=dict(os.environ, LOCALAPPDATA=str(run / f"profile-{name}")))
        lines = output.read_text(encoding="utf-8", errors="replace").splitlines()
        if completed.returncode:
            print("\n".join(line for line in lines if not line.startswith('{"op":"snapshot"'))[-9000:], flush=True)
            completed.check_returncode()
        events = [json.loads(line) for line in lines if line.startswith('{"op":')]
        assert any(event["op"] == "complete" for event in events), output
        phases.append({"name": name, "command": command, "seconds": time.monotonic() - start,
                       "script_sha256": sha256(script), "trace_sha256": sha256(output), "events": len(events)})
        return {event["label"]: event for event in events if event["op"] == "snapshot"}

    cli("--project", project, "--init-project", "Procedural editor regression")
    # These diagnostics exercise editing rather than path accumulation or probes.
    for key, setting in [("lighting_transport", "composable"), ("ao_enabled", "false"),
                         ("diffuse_indirect", "environment"), ("reconstruction_enabled", "false")]:
        cli("--project", project, "--set-render-setting", key, setting)
    execute("create-native-assets", [
        perform("command.126"), perform("content.asset_search", "set-value", "__empty_for_create__"),
        "click\tcontent.entries\tright", perform("content.asset_new.terrain"),
        perform("modal.asset_value", "set-value", "Terrain"), perform("modal.apply"), *menu(659),
        "click\tcontent.entries\tright", perform("content.asset_new.sky"),
        perform("modal.asset_value", "set-value", "Sky"), perform("modal.apply"), *menu(659),
        "snapshot\tNative terrain and sky created",
    ])
    records = [(path, read(path)) for path in fixture_io.paths(project.parent, "*.tasset")]
    terrain_path, terrain = next((path, item) for path, item in records if "terrain" in item["payload"])
    placed = execute("place-shared-terrain", [
        perform("command.126"), perform("content.asset_search", "set-value", "Terrain"),
        f"click\tcontent.asset.{terrain['id']}\tright", perform("asset.place"), *menu(101),
        "snapshot\tShared terrain placed",
    ])
    terrain_row = next(node["id"] for node in placed["Shared terrain placed"]["nodes"]
                       if node["id"].startswith("outliner.entity.") and node["label"] == "Terrain")
    sky_path, sky = next((path, item) for path, item in records if "sky" in item["payload"])
    assert terrain["payload"]["terrain"]["version"] == 2 and sky["payload"]["sky"]["version"] == 2
    # Native recipe values round-trip through float32. Allow one micro-unit
    # of serialization error, well below an inspector edit.
    assert math.isclose(sky["payload"]["sky"]["ozone_density"], 1, abs_tol=1e-6)
    assert sky["payload"]["sky"]["multiple_scattering"] is True
    level_path = project.parent / "Content" / "Scenes" / "Main.tscene"
    level_before = fixture_io.read(level_path)
    unrelated = {path: fixture_io.read(path) for path, item in records if path not in (terrain_path, sky_path)}

    def open_asset(item, show_content=False):
        return [*([perform("command.126")] if show_content else []),
                perform("content.asset_search", "set-value", item["name"]), perform(f"content.asset.{item['id']}")]

    terrain_tab = "document.tab.2"
    snapshots = execute("stroke-and-sky-controls", [
        *open_asset(terrain, show_content=True),
        *[perform(f"asset_inspector.procedural.{key}", "set-value", setting) for key, setting in [
            ("columns", 33), ("rows", 25), ("width_m", "32"), ("depth_m", "24"),
            ("chunk_cells", 8), ("lod_error_pixels", 1.25)]],
        label("asset_inspector.terrain.chunks", "12"),
        perform("asset_inspector.terrain.brush.radius", "set-value", "3"),
        perform("asset_inspector.terrain.brush.strength", "set-value", "0.2"),
        "key\tS\tctrl", label(terrain_tab, terrain["name"]),
        # The editor's inspector uses its explicit scrollbar rather than the
        # generic Tree ScrollView layout, so keyboard focus alone does not scroll.
        perform("asset_inspector.scroll", "set-value", 600), perform("asset_inspector.terrain.map", "focus"),
        "snapshot\tHeightfield scrolled into view",
        pointer("down", .48, .58), pointer("move", .53, .52), pointer("move", .58, .47),
        label(terrain_tab, terrain["name"]), "snapshot\tCaptured stroke remains transient",
        # A target outside the map must still route to its captured handler.
        pointer("move", 1.05, .4), pointer("move", .6, .44), pointer("up", .61, .43),
        label(terrain_tab, terrain["name"] + " *"), "snapshot\tReleased whole stroke",
        perform("command.109"), label(terrain_tab, terrain["name"]),
        "snapshot\tOne undo restores clean terrain",
        perform("command.110"), label(terrain_tab, terrain["name"] + " *"),
        "key\tS\tctrl", label(terrain_tab, terrain["name"]),
        perform("asset_inspector.scroll", "set-value", 600), perform("asset_inspector.terrain.map", "focus"),
        pointer("down", .5, .5), pointer("move", .55, .55), "key\tEscape\t\thandled",
        label(terrain_tab, terrain["name"]),
        pointer("down", .5, .5), pointer("move", .45, .55), pointer("cancel"),
        label(terrain_tab, terrain["name"]), "key\tS\tctrl",
        "snapshot\tEscape and pointer cancel preserve saved terrain",
        *open_asset(sky),
        value("asset_inspector.procedural.ozone_density", "1"), value("asset_inspector.sky.multiple_scattering", "On"),
        perform("asset_inspector.procedural.cloud_coverage", "set-value", .625),
        perform("asset_inspector.procedural.cloud_drift_mps", "set-value", -6),
        perform("asset_inspector.procedural.ozone_density", "set-value", 2.25),
        perform("asset_inspector.sky.multiple_scattering"), value("asset_inspector.sky.multiple_scattering", "Off"),
        perform("command.109"), value("asset_inspector.sky.multiple_scattering", "On"),
        value("asset_inspector.procedural.ozone_density", "2.25"),
        perform("command.110"), value("asset_inspector.sky.multiple_scattering", "Off"),
        "key\tS\tctrl", "snapshot\tSky recipe edited and saved",
    ])
    terrain_saved = read(terrain_path)
    source = terrain_saved["payload"]["terrain"]
    assert (source["columns"], source["rows"], source["chunk_cells"]) == (33, 25, 8), source
    assert math.isclose(source["lod_error_pixels"], 1.25, abs_tol=1e-6)
    # The 12 render chunks are derived on reopen from the authored heightfield.
    assert terrain_saved["kind"] == "terrain" and "sections" not in terrain_saved["payload"], terrain_saved
    bulk = fixture_io.object_bytes(project, source["heights_f32le"]["sha256"])
    assert hashlib.sha256(bulk).hexdigest() == source["heights_f32le"]["sha256"] and len(bulk) == 33 * 25 * 4
    heights = struct.unpack("<" + "f" * (33 * 25), bulk)
    assert all(math.isfinite(height) and height >= 0 for height in heights) and sum(height > 0 for height in heights) > 20
    # The captured preview must span separate presented frames, not just an
    # atomic click/drag helper that could hide lost capture after tree rebuilds.
    assert snapshots["Released whole stroke"]["presented"] > snapshots["Captured stroke remains transient"]["presented"]
    sky_saved = read(sky_path)["payload"]["sky"]
    for key, expected in [("ozone_density", 2.25), ("cloud_coverage", .625), ("cloud_drift_mps", -6)]:
        assert math.isclose(sky_saved[key], expected, abs_tol=1e-6), (key, sky_saved[key])
    assert sky_saved["multiple_scattering"] is False
    assert "image" not in read(sky_path)["payload"]
    saved_bytes = {terrain_path: fixture_io.read(terrain_path), sky_path: fixture_io.read(sky_path)}
    execute("reopen-procedural-controls", [
        *open_asset(terrain_saved, show_content=True),
        value("asset_inspector.procedural.columns", "33"), value("asset_inspector.procedural.rows", "25"),
        value("asset_inspector.procedural.chunk_cells", "8"), value("asset_inspector.procedural.lod_error_pixels", "1.25"),
        label("asset_inspector.terrain.chunks", "12"), label("document.tab.2", terrain_saved["name"]),
        "wait-for\tasset_document.preview\tvalue\tReady",
        # Exercise the live preview's orbit path after native chunks reopen.
        pointer("down", .45, .45, "asset_document.preview"),
        pointer("move", .55, .48, "asset_document.preview"),
        pointer("up", .55, .48, "asset_document.preview"),
        label("document.tab.2", terrain_saved["name"]),
        *open_asset(read(sky_path)), value("asset_inspector.procedural.ozone_density", "2.25"),
        value("asset_inspector.sky.multiple_scattering", "Off"),
        value("asset_inspector.procedural.cloud_coverage", "0.625"), value("asset_inspector.procedural.cloud_drift_mps", "-6"),
        "snapshot\tReopened terrain and sky controls",
    ])
    assert all(fixture_io.read(path) == expected for path, expected in saved_bytes.items()), "Reopening or orbiting rewrote authored assets"
    assert fixture_io.read(level_path) == level_before, "Asset editing unexpectedly rewrote the placement Scene"
    viewport = "viewport.image"
    scene_tab = "document.tab.1"

    def terrain_component():
        entities = read(level_path)["payload"]["graph"]["entities"]
        return next(entity["components"]["terrain"] for entity in entities
                    if f"outliner.entity.{entity['id']}" == terrain_row)

    assert terrain_component() == {"mesh": terrain["id"]}

    def local_surface():
        # A viewport edit makes the placement local. The shared source remains
        # reusable by other Scenes, even while its own asset tab is open.
        assert fixture_io.read(terrain_path) == saved_bytes[terrain_path]
        component = terrain_component()
        assert "mesh" not in component
        return component["data"]

    def commit_stroke(*, from_shared=False):
        local = label("details.terrain.local", "Terrain data · Local")
        original = label("details.mesh_component.open", "Shared · " + terrain_saved["name"]) if from_shared else local
        return [label(scene_tab, "Main *"), local, perform("command.109"), label(scene_tab, "Main"), original,
                perform("command.110"), label(scene_tab, "Main *"), local, "key\tS\tctrl", label(scene_tab, "Main")]

    def sculpt_view():
        return [f"click\t{terrain_row}\tright", perform("outliner.context.frame"),
                perform("viewport.mode"), perform("mode.terrain"), label("viewport.terrain", "Terrain tools")]

    execute("viewport-sculpt", [
        *open_asset(terrain_saved, show_content=True), perform("document.tab.1"), *sculpt_view(),
        perform("viewport.terrain.radius", "set-value", "2"),
        perform("viewport.terrain.strength", "set-value", "0.5"),
        "wait-state\tscene_frames\tge\t1", "remember\tbefore_stroke\tscene_frames",
        pointer("down", .43, .5, viewport), pointer("move", .48, .5, viewport),
        "wait-state\tterrain_preview\teq\t1", "wait-state\tscene_frames\tgt\t$before_stroke",
        label(scene_tab, "Main"), label(terrain_tab, terrain_saved["name"]),
        "snapshot\tPreview renders while the Scene and shared asset stay clean",
        "key\tS\tctrl\thandled", "assert-state\tterrain_preview\teq\t1",
        label(terrain_tab, terrain_saved["name"]),
        pointer("move", 1.05, .5, viewport), pointer("move", .57, .5, viewport), pointer("up", .58, .5, viewport),
        *commit_stroke(from_shared=True), label(terrain_tab, terrain_saved["name"]),
        pointer("down", .45, .5, viewport), pointer("move", .47, .5, viewport),
        "wait-state\tterrain_preview\teq\t1", "key\tEscape\t\thandled",
        "wait-state\tterrain_preview\teq\t0", label(scene_tab, "Main"), label(terrain_tab, terrain_saved["name"]),
        pointer("down", .55, .5, viewport), pointer("move", .53, .5, viewport),
        "wait-state\tterrain_preview\teq\t1", pointer("cancel", widget=viewport),
        "wait-state\tterrain_preview\teq\t0", label(scene_tab, "Main"), label(terrain_tab, terrain_saved["name"]),
        "snapshot\tViewport release contributes one Undo step and cancellations leave it clean",
    ])
    viewport_source = local_surface()["terrain"]
    viewport_bulk = fixture_io.object_bytes(project, viewport_source["heights_f32le"]["sha256"])
    assert hashlib.sha256(viewport_bulk).hexdigest() == viewport_source["heights_f32le"]["sha256"]
    viewport_heights = struct.unpack("<" + "f" * (33 * 25), viewport_bulk)
    assert all(after >= before for before, after in zip(heights, viewport_heights))
    changed = sum(after > before for before, after in zip(heights, viewport_heights))
    assert changed >= 10, "Expected the viewport stroke to raise multiple authored samples"
    reopened = fixture_io.read(level_path)
    execute("reopen-viewport-sculpt", [
        *sculpt_view(), label("details.terrain.local", "Terrain data · Local"), "wait-state\tscene_frames\tge\t1",
        *open_asset(read(terrain_path), show_content=True),
        label(terrain_tab, terrain_saved["name"]), "snapshot\tSculpted terrain and placement reopen",
    ])
    assert fixture_io.read(level_path) == reopened and local_surface()["terrain"] == viewport_source
    execute("cut-viewport-terrain", [
        *open_asset(read(terrain_path), show_content=True), perform("document.tab.1"), *sculpt_view(),
        perform("viewport.terrain.mode.4"), value("viewport.terrain.mode.4", "On"),
        perform("viewport.terrain.radius", "set-value", "3"),
        pointer("down", .5, .5, viewport), "wait-state\tterrain_preview\teq\t1", pointer("up", .5, .5, viewport),
        *commit_stroke(), label(terrain_tab, terrain_saved["name"]),
        perform("details.terrain.bake"),
        perform("modal.asset_value", "set-value", "Cave terrain mesh"), perform("modal.apply"), *menu(659),
    ])
    cutout_source = local_surface()["terrain"]
    cutout_bulk = fixture_io.object_bytes(project, cutout_source["cutout_cells_u8"]["sha256"])
    assert cutout_source["version"] == 3 and cutout_source["heights_f32le"] == viewport_source["heights_f32le"]
    assert hashlib.sha256(cutout_bulk).hexdigest() == cutout_source["cutout_cells_u8"]["sha256"]
    cutouts = cutout_bulk
    assert len(cutouts) == 32 * 24 and 10 < sum(cutouts) < len(cutouts) and set(cutouts) == {0, 1}
    baked_path, baked = next((path, item) for path in fixture_io.paths(project.parent, "*.tasset") if (item := read(path))["name"] == "Cave terrain mesh")
    baked_bytes = fixture_io.read(baked_path)
    assert "terrain" not in baked["payload"] and baked["id"] != terrain_saved["id"]
    assert baked["payload"]["geometry"]["bytes"] > 0 and "geometry" not in local_surface()
    execute("fill-reopened-cutout", [
        *open_asset(read(terrain_path), show_content=True), perform("document.tab.1"), *sculpt_view(),
        perform("viewport.terrain.mode.5"), value("viewport.terrain.mode.5", "On"),
        perform("viewport.terrain.radius", "set-value", "5"),
        pointer("down", .5, .5, viewport), "wait-state\tterrain_preview\teq\t1", pointer("up", .5, .5, viewport),
        *commit_stroke(), label(terrain_tab, terrain_saved["name"]),
    ])
    assert local_surface()["terrain"] == viewport_source, "Fill must restore the surface without modifying heights"
    assert fixture_io.read(baked_path) == baked_bytes, "Later terrain editing must preserve the baked Static Mesh"
    execute("grade-viewport-terrain", [
        *open_asset(read(terrain_path), show_content=True), perform("document.tab.1"), *sculpt_view(),
        perform("viewport.terrain.mode.6"), value("viewport.terrain.mode.6", "On"),
        perform("viewport.terrain.radius", "set-value", "3"), perform("viewport.terrain.strength", "set-value", "3"),
        pointer("down", .43, .5, viewport), "assert-state\tterrain_preview\teq\t0",
        pointer("move", .56, .5, viewport), "wait-state\tterrain_preview\teq\t1", pointer("up", .58, .5, viewport),
        *commit_stroke(), label(terrain_tab, terrain_saved["name"]),
    ])
    sloped = local_surface()["terrain"]
    assert sloped["heights_f32le"] != viewport_source["heights_f32le"] and sloped["version"] == 2
    execute("create-paint-material", [
        perform("command.126"), perform("content.asset_search", "set-value", "__empty_for_create__"),
        "click\tcontent.entries\tright", perform("content.asset_new.material"),
        perform("modal.asset_value", "set-value", "Moss"), perform("modal.apply"), *menu(659),
    ])
    paint_material = next(item for path in fixture_io.paths(project.parent, "*.tasset") if (item := read(path))["name"] == "Moss")
    cli("--project", project, "--set-asset-property", paint_material["id"], "color", "0.12,0.44,0.16")
    first_layer, second_layer = (f"details.terrain.paint_material.{index}" for index in range(2))
    execute("paint-viewport-terrain", [
        *sculpt_view(), perform(first_layer), perform(f"asset.choice.{paint_material['id']}"),
        value(first_layer, paint_material["name"]), *menu(101),
        perform("viewport.terrain.mode.7"), value("viewport.terrain.mode.7", "On"),
        perform("viewport.terrain.radius", "set-value", "3"), perform("viewport.terrain.paint_strength", "set-value", "0.5"),
        pointer("down", .43, .5, viewport), pointer("move", .56, .5, viewport),
        "wait-state\tterrain_preview\teq\t1", pointer("up", .58, .5, viewport),
        *commit_stroke(),
    ])
    painted = local_surface()
    paint = painted["paint"]
    weight_bulk = fixture_io.object_bytes(project, paint["weights_u8"]["sha256"])
    assert paint["material"] == paint_material["id"] and (paint["columns"], paint["rows"]) == (33, 25)
    assert hashlib.sha256(weight_bulk).hexdigest() == paint["weights_u8"]["sha256"] and sum(bool(weight) for weight in weight_bulk) > 10
    assert painted["terrain"] == sloped and fixture_io.read(baked_path) == baked_bytes
    second = {"id": painted["material_slots"][0]["material"], "name": "Default Surface"}
    assert not list(fixture_io.paths(project.parent, "Default Surface.tasset"))
    execute("blend-and-reorder", [
        perform(terrain_row), value(first_layer, paint_material["name"]),
        perform(second_layer), perform(f"asset.choice.{second['id']}"), value(second_layer, second["name"]),
        perform(second_layer + ".slope"), label(second_layer + ".slope", "Slope blend · On"),
        perform("details.terrain.paint_swap"), value(first_layer, second["name"]),
        perform("command.109"), value(first_layer, paint_material["name"]),
        perform("command.110"), value(second_layer, paint_material["name"]), "key\tS\tctrl",
    ])
    painted = local_surface()
    assert painted["paint_layers"] == [paint] and "slope" in painted["paint"]
    painted_bytes = fixture_io.read(level_path)
    execute("reopen-painted-terrain", [
        perform(terrain_row), value(second_layer, paint_material["name"]),
        value(first_layer, second["name"]), label(first_layer + ".slope", "Slope blend · On"),
        *sculpt_view(), "wait-state\tscene_frames\tge\t1",
    ])
    assert fixture_io.read(level_path) == painted_bytes and local_surface() == painted
    assert all(fixture_io.read(path) == expected for path, expected in unrelated.items()), "Procedural editing rewrote an unrelated native asset"
    plant_obj = run / "Plant.obj"
    plant_obj.write_text("o Plant\nv -0.3 0 0\nv 0.3 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8")
    cli("--project", project, "--import-asset", plant_obj)
    plant = next(item for path in fixture_io.paths(project.parent, "*.tasset")
                 if (item := read(path))["name"] == "Plant" and "geometry" in item["payload"])
    foliage_brush = [
        *sculpt_view(), perform("viewport.terrain.mode.8"), value("viewport.terrain.mode.8", "On"),
        perform("viewport.terrain.foliage_mesh"), perform(f"asset.choice.{plant['id']}"),
        value("viewport.terrain.foliage_mesh", plant["name"]),
        perform("viewport.terrain.radius", "set-value", "3"), perform("viewport.terrain.foliage_spacing", "set-value", "2"),
    ]
    execute("place-level-foliage", [
        *foliage_brush, pointer("down", .43, .5, viewport), pointer("move", .55, .5, viewport),
        "wait-state\tterrain_preview\teq\t1", label("document.tab.1", "Main"),
        pointer("up", .58, .5, viewport), label("document.tab.1", "Main *"),
        perform("command.109"), label("document.tab.1", "Main"),
        perform("command.110"), label("document.tab.1", "Main *"), "key\tS\tctrl", label("document.tab.1", "Main"),
    ])
    foliage_bytes = fixture_io.read(level_path)
    foliage = read(level_path)["payload"]["settings"]["foliage"]
    assert len(foliage) > 5 and len({placement["id"] for placement in foliage}) == len(foliage)
    assert all(placement["mesh"] == plant["id"] for placement in foliage)
    execute("reopen-level-foliage", [
        *foliage_brush, "wait-state\tscene_frames\tge\t1",
        pointer("down", .43, .5, viewport), pointer("move", .55, .5, viewport), pointer("up", .58, .5, viewport),
        label("document.tab.1", "Main"), "snapshot\tRepainting does not duplicate existing foliage",
    ])
    assert fixture_io.read(level_path) == foliage_bytes and local_surface() == painted
    blank_source = run / "BlankBrush.tga"
    blank_source.write_bytes(struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, 2, 2, 32, 0x28) + b"\x00\x00\x00\xff" * 4)
    cli("--project", project, "--import-asset", blank_source)
    blank = next(item for path in fixture_io.paths(project.parent, "*.tasset") if (item := read(path))["name"] == "BlankBrush")
    execute("sculpt-with-brush-mask", [
        *sculpt_view(),
        value("viewport.terrain.brush_mask", "Round brush"), perform("viewport.terrain.brush_mask"),
        perform(f"asset.choice.{blank['id']}"), value("viewport.terrain.brush_mask", blank["name"]),
        pointer("down", .5, .5, viewport), pointer("move", .55, .5, viewport), pointer("up", .55, .5, viewport),
        label(scene_tab, "Main"), perform("viewport.terrain.brush_mask"), perform("asset.choice.round_brush"),
        value("viewport.terrain.brush_mask", "Round brush"), pointer("down", .5, .5, viewport),
        "wait-state\tterrain_preview\teq\t1", pointer("up", .5, .5, viewport), label(scene_tab, "Main *"),
        perform("command.109"), label(scene_tab, "Main"),
    ])
    assert fixture_io.read(level_path) == foliage_bytes and local_surface() == painted
    assert all(fixture_io.read(path) == expected for path, expected in saved_bytes.items()), "Scene edits rewrote shared assets"
    assert fixture_io.read(baked_path) == baked_bytes
    report = {"passed": True, "scope": "native editor authoring, capture, history and persistence; no reference-image agreement claim",
              "exe": str(args.exe), "exe_sha256": sha256(args.exe), "hardware": True,
              "project": str(project), "phases": phases,
              "terrain": {"id": terrain_saved["id"], "chunks": 12, "source": source,
                          "changed_samples": sum(height > 0 for height in heights), "height_range": [min(heights), max(heights)],
                          "viewport_source": viewport_source, "viewport_changed_samples": changed, "cut_cells": sum(cutouts),
                          "slope_heights": sloped["heights_f32le"]["sha256"], "baked_mesh": baked["id"], "paint": paint},
              "sky": {"id": sky["id"], "source": sky_saved},
              "foliage": {"mesh": plant["id"], "instances": len(foliage), "level_owns_placements": True},
              "unrelated_assets_unchanged": len(unrelated), "placement_level_unchanged_by_asset_edits": True}
    (run / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print("PASS terrain: captured preview across frames, outside capture, one Undo/Redo, Escape/cancel, chunk/LOD edits, native reopen.", flush=True)
    print("PASS viewport terrain: live preview, gap capture, one Undo/Redo, Escape/cancel, Scene and asset reopen.", flush=True)
    print("PASS terrain cutouts: live preview, one Undo/Redo, native save and fill after reopen.", flush=True)
    print("PASS independent terrain bake from the Scene-local cutout.", flush=True)
    print("PASS slope: live preview between sampled heights, one Undo/Redo and native save.", flush=True)
    print("PASS material painting, slope blending, layer reorder, Undo/Redo and mask save/reopen.", flush=True)
    print("PASS Scene foliage: live preview, one Undo/Redo, durable placement and duplicate-free repaint.", flush=True)
    print("PASS brush masks: project texture blocks sculpting, and selecting the round brush restores sculpting.", flush=True)
    print("PASS sky editing, cloud cover, wind, ozone, multiple scattering, Undo/Redo and save/reopen.", flush=True)


if __name__ == "__main__":
    main()
