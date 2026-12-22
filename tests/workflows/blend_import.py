"""Blender bridge: evaluated geometry, managed dependencies, native save and offline reimport.

This optional integration gate requires an installed Blender. It only creates an
isolated fixture; existing authoring files and Blender preferences are untouched.
"""
from __future__ import annotations

import project_fixture as fixture_io
import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile


FIXTURE = r'''
import bpy
from pathlib import Path
import sys
import wave
root = Path(sys.argv[sys.argv.index("--") + 1]).resolve()
root.mkdir(parents=True, exist_ok=True)
bpy.ops.wm.read_factory_settings(use_empty=True)
with wave.open(str(root / "Tone.wav"), "wb") as audio:
    audio.setnchannels(1)
    audio.setsampwidth(2)
    audio.setframerate(8000)
    audio.writeframes(b"\0\0" * 64)
sound = bpy.data.sounds.load(str(root / "Tone.wav"))
sound.filepath = "//Tone.wav"
sound.use_fake_user = True
image = bpy.data.images.new("Paint", width=4, height=4)
image.pixels[:] = [0.5, 0.125, 0.025, 1.0] * 16
(root / "Resources" / "textures").mkdir(parents=True)
image.filepath_raw = str(root / "Resources" / "textures" / "AbsolutePaint.png")
image.file_format = "PNG"
image.save()
material = bpy.data.materials.new("Paint")
material.use_nodes = True
texture = material.node_tree.nodes.new("ShaderNodeTexImage")
texture.image = image
material.node_tree.links.new(texture.outputs["Color"], material.node_tree.nodes.get("Principled BSDF").inputs["Base Color"])
bpy.ops.mesh.primitive_cube_add(size=2, location=(0, 0, 1))
cube = bpy.context.object
cube.name = "EvaluatedCube"
cube.data.name = "CubeGeometry"
cube.data.materials.append(material)
bevel = cube.modifiers.new("Authored bevel", "BEVEL")
bevel.width = 0.1
bevel.segments = 3
parent = bpy.data.objects.new("HiddenParent", None)
bpy.context.scene.collection.objects.link(parent)
parent.hide_render = True
hidden = cube.copy()
hidden.data = cube.data
hidden.name = "HiddenChild"
hidden.parent = parent
hidden.location.x = 4
bpy.context.scene.collection.objects.link(hidden)
mesh = bpy.data.meshes.new("LibraryGeometry")
mesh.from_pydata([(0,0,0), (1,0,0), (0,1,0)], [], [(0,1,2)])
mesh.uv_layers.new()
obj = bpy.data.objects.new("LinkedTriangle", mesh)
obj.data.materials.append(material)
library = root / "LinkedGeometry.blend"
bpy.data.libraries.write(str(library), {obj}, fake_user=True)
bpy.data.objects.remove(obj)
with bpy.data.libraries.load(str(library), link=True) as (source, target):
    target.objects = ["LinkedTriangle"]
bpy.context.scene.collection.objects.link(target.objects[0])
# One empty instancer, two distinct evaluated meshes.
scatter = bpy.data.objects.new("Scatter", bpy.data.meshes.new("Scatter"))
bpy.context.scene.collection.objects.link(scatter)
group = bpy.data.node_groups.new("Scatter", "GeometryNodeTree")
group.interface.new_socket(name="Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")
output = group.nodes.new("NodeGroupOutput")
instances = group.nodes.new("GeometryNodeGeometryToInstance")
cube_node = group.nodes.new("GeometryNodeMeshCube")
sphere_node = group.nodes.new("GeometryNodeMeshIcoSphere")
for primitive in (cube_node, sphere_node):
    group.links.new(primitive.outputs["Mesh"], instances.inputs["Geometry"])
group.links.new(instances.outputs["Instances"], output.inputs["Geometry"])
scatter.modifiers.new("Scatter", "NODES").node_group = group
# Generated geometry may keep its UVs as a point attribute.
leaf = bpy.data.meshes.new("Leaf")
leaf.from_pydata([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [], [(0, 1, 2)])
coords = leaf.attributes.new("UV_map_01", "FLOAT_VECTOR", "POINT")
for i, v in enumerate(leaf.vertices):
    coords.data[i].vector = v.co
leaf_mat = material.copy()
leaf_mat.name = "LeafPaint"
attr = leaf_mat.node_tree.nodes.new("ShaderNodeAttribute")
attr.attribute_name = coords.name
tex = next(n for n in leaf_mat.node_tree.nodes if n.type == "TEX_IMAGE")
leaf_mat.node_tree.links.new(attr.outputs["Vector"], tex.inputs["Vector"])
leaf.materials.append(leaf_mat)
bpy.context.scene.collection.objects.link(bpy.data.objects.new("Leaf", leaf))
bpy.ops.mesh.primitive_cube_add(size=4)
fog = bpy.context.object
fog_material = bpy.data.materials.new("FogBoundary")
fog_material.use_nodes = True
fog.data.materials.append(fog_material)
tree = fog_material.node_tree
terminal = tree.nodes["Material Output"]
tree.links.remove(terminal.inputs["Surface"].links[0])
volume = tree.nodes.new("ShaderNodeVolumeScatter")
volume.inputs["Density"].default_value = .25
volume.inputs["Anisotropy"].default_value = .3
tree.links.new(volume.outputs[0], terminal.inputs["Volume"])
light = bpy.data.objects.new("KeyLight", bpy.data.lights.new("KeyLight", "POINT"))
light.data.energy = 100
light.location = (2, -2, 4)
bpy.context.scene.collection.objects.link(light)
panel = bpy.data.objects.new("Panel", bpy.data.lights.new("Panel", "AREA"))
panel.data.shape = "ELLIPSE"
panel.data.size, panel.data.size_y = 3, 1.5
panel.data.use_shadow = False
panel.data.spread = 1.57079632679
bpy.context.scene.collection.objects.link(panel)
camera = bpy.data.objects.new("Camera", bpy.data.cameras.new("Camera"))
camera.location = (0,-6,3)
bpy.context.scene.collection.objects.link(camera)
bpy.context.scene.camera = camera
world = bpy.data.worlds.new("StudioWorld")
world.use_nodes = True
world.node_tree.nodes.get("Background").inputs["Color"].default_value = (0.2,0.3,0.4,1)
bpy.context.scene.world = world
scene = bpy.context.scene
scene.frame_start, scene.frame_end = 11, 611
# More than 65,536 object-frames, but only three animated local transforms.
for i in range(110):
    scene.collection.objects.link(bpy.data.objects.new(f"Static{i}", None))
scene.render.fps = 24
scene.render.fps_base = 1.001
motion = bpy.data.objects.new("MotionRoot", None)
scene.collection.objects.link(motion)
cube.parent = motion
follower = bpy.data.objects.new("Follower", None)
scene.collection.objects.link(follower)
follower.constraints.new("COPY_LOCATION").target = motion
for frame, offset in ((11, 0), (611, 2)):
    motion.location.x = offset
    motion.keyframe_insert(data_path="location", frame=frame)
    cube.scale.y = 1 + offset * .5
    cube.keyframe_insert(data_path="scale", frame=frame)
    cube.rotation_euler.z = offset * .5
    cube.keyframe_insert(data_path="rotation_euler", frame=frame)
scene.frame_set(13)
origin = root / "Appended.blend"
paint = bpy.data.materials.new("AppendedPaint")
bpy.data.libraries.write(str(origin), {paint})
bpy.data.materials.remove(paint)
with bpy.data.libraries.load(str(origin), link=False) as (_, target):
    target.materials = ["AppendedPaint"]
target.materials[0].use_fake_user = True
assert target.materials[0].library_weak_reference
bpy.ops.wm.save_as_mainfile(filepath=str(root / "Workshop.blend"))
origin.unlink()
(root / "Resources" / "textures").rename(root / "textures")
'''


def run(command, *, environment, name, root):
    result = subprocess.run([str(value) for value in command], env=environment,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=330)
    text = result.stdout.decode("utf-8", errors="replace")
    (root / f"{name}.log").write_text(text, encoding="utf-8")
    if result.returncode:
        raise RuntimeError(f"{name} exited {result.returncode}:\n{text[-12000:]}")
    return text


def catalog(project):
    return {record["id"]: record for pattern in ("*.tasset", "*.tscene") for file in fixture_io.paths(project.parent, pattern)
            if (record := json.loads(fixture_io.read(file)))}


def animation_set(records):
    animations = [record for record in records.values() if record.get("source", {}).get("object") == "animation:set"]
    assert len(animations) == 1, animations
    animation = animations[0]["payload"]
    nodes = animation["nodes"]
    assert len(animation["clips"]) == 1
    clip = animation["clips"][0]
    assert math.isclose(clip["duration_seconds"], 600 * 1.001 / 24, abs_tol=3e-6)
    tracks = {(nodes[track["index"]]["name"], track["property"]): track for track in clip["tracks"]}
    moving = tracks["MotionRoot", "translation"]
    copied = tracks["Follower", "translation"]
    assert len(moving["times"]) == 601 and moving["times"][0] == 0
    assert all(math.isclose(a, i * 1.001 / 24, abs_tol=3e-6) for i, a in enumerate(moving["times"]))
    assert all(math.isclose(a, b, abs_tol=1e-5) for a, b in zip(moving["values"], copied["values"], strict=True))
    assert math.isclose(moving["values"][-3], 2, abs_tol=1e-5)
    scale = tracks["EvaluatedCube", "scale"]
    assert nodes[nodes[scale["index"]]["parent"]]["name"] == "MotionRoot"
    assert math.isclose(scale["values"][-1], 2, abs_tol=1e-5)
    rotation = tracks["EvaluatedCube", "rotation"]
    assert math.isclose(abs(rotation["values"][-1]), math.cos(.5), abs_tol=1e-5)
    return animation


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--blender", required=True, type=Path)
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    root = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-blend-test-"))
    root.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, TAJS_BLENDER_EXECUTABLE=str(args.blender.resolve()), LOCALAPPDATA=str(root / "Profile"))
    script = root / "create_fixture.py"
    script.write_text(FIXTURE, encoding="utf-8")
    source = root / "Source"
    run([args.blender, "--background", "--factory-startup", "--disable-autoexec", "--python-exit-code", "13",
         "--python", script, "--", source], environment=environment, name="fixture", root=root)
    # Snapshot packs can exceed MAX_PATH. Blender should only see the replay tree.
    project = root / ("Project-" + "Nested-" * 22) / "Workshop.tproject"
    run([args.exe, "--project", project, "--init-project", "Blender import"], environment=environment, name="init", root=root)
    before = catalog(project)
    preview = run([args.exe, "--project", project, "--import-asset", source / "Workshop.blend", "--project-source", "--inspect-import"],
                  environment=environment, name="inspect", root=root)
    assert "Generated manifest" in preview and "LeafPaint" in preview and "Blocked" not in preview
    assert catalog(project) == before and not (project.parent / "Sources" / "Imports").exists()
    run([args.exe, "--project", project, "--import-asset", source / "Workshop.blend", "--project-source"],
        environment=environment, name="import", root=root)
    initial = catalog(project)
    animation = animation_set(initial)
    imported = [record for record in initial.values() if record.get("source", {}).get("importer") == "blend"]
    compositions = [record for record in imported if record["source"]["object"] == "prefab"]
    assert len(compositions) == 1 and any(record["source"]["object"].startswith("environment:") for record in imported), imported
    composition = compositions[0]
    leaf = next(d["payload"] for d in imported if d["name"] == "LeafPaint" and "parameters" in d["payload"])
    assert leaf["parameters"]["base_color_texture"]["texture"]
    fog = next(d["payload"] for d in imported if d["name"] == "FogBoundary" and "parameters" in d["payload"])
    assert "inside_density" in fog and fog["parameters"]["null_interface"]
    assert math.isclose(fog["parameters"]["medium_inside_anisotropy"], .3, abs_tol=1e-5)
    entities = composition["payload"]["graph"]["entities"]
    generated = [e for e in entities if e["name"].startswith("Scatter Instance")]
    assert len(generated) == 2, generated
    assert len({e["components"]["static_mesh"]["mesh"] for e in generated}) == 2, generated
    panel = next(e for e in entities if e["name"] == "Panel")["components"]["light"]
    assert panel["kind"] == "area" and panel["ellipse"] and not panel["shadows"], panel
    assert (panel["width_m"], panel["height_m"]) == (3, 1.5), panel
    assert abs(panel["outer_degrees"] - 45) < .001, panel
    files = {f["path"]: f for f in composition["source"]["snapshot"]}
    assert not (project.parent / "Sources").exists()
    manifest = json.loads(fixture_io.object_bytes(project, files["Workshop.blend.tajs-source.json"]["sha256"], args.exe))
    assert {item["kind"] for item in manifest["dependencies"]} >= {"image", "library", "evaluation"}, manifest
    assert any(Path(item["original"]) == source / "textures" / "AbsolutePaint.png"
               for item in manifest["dependencies"] if item["kind"] == "image"), manifest
    for item in manifest["dependencies"]:
        key = Path(item["snapshot"]).as_posix()
        assert key in files, item
        assert len(fixture_io.object_bytes(project, files[key]["sha256"], args.exe)) == files[key]["bytes"]
    assert any(len(str(pack)) > 260 for pack in (project.parent / "Packs").glob("*.pack"))
    # All original .blend, library and image locators become unavailable together.
    source.rename(root / "SourceOffline")
    run([args.exe, "--project", project, "--reimport-asset", composition["id"], "--replay-snapshot"], environment=environment,
        name="offline-reimport", root=root)
    reopened = catalog(project)
    refreshed_fog = next(d["payload"] for d in reopened.values() if d["name"] == "FogBoundary" and "parameters" in d["payload"])
    assert refreshed_fog["inside_density"] == fog["inside_density"], "Reimport lost the medium density."
    assert refreshed_fog["parameters"]["medium_inside_anisotropy"] == fog["parameters"]["medium_inside_anisotropy"]
    assert animation_set(reopened) == animation, "Offline reimport changed evaluated clip timing, hierarchy or poses."
    assert set(initial) == set(reopened), "A stable Blender reimport changed native asset identities."
    assert initial[composition["id"]]["payload"] == reopened[composition["id"]]["payload"], "Offline reimport changed the scene hierarchy."
    assert {record["source"]["fingerprint"] for record in imported} == {
        record["source"]["fingerprint"] for record in reopened.values() if record.get("source", {}).get("importer") == "blend"
    }, "Moving a managed source must not change its snapshot fingerprint."
    # Catalog/native closure reads must not invoke Blender after import.
    offline = dict(environment, TAJS_BLENDER_EXECUTABLE=str(root / "NoBlender.exe"))
    run([args.exe, "--project", project, "--list-assets"], environment=offline, name="native-reopen", root=root)
    print(f"Blender evaluated geometry and clip, managed offline reimport, native IDs and reopen passed: {root}")


if __name__ == "__main__":
    main()
