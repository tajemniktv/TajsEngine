"""Build the import subject, then measure its Normal Map nodes independently in Cycles."""
import json
from pathlib import Path
import sys

import bpy
import numpy as np


def build(folder):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    inputs = json.loads((folder / "inputs.json").read_text())
    width = len(inputs)
    scene.render.resolution_x = 32 * width
    scene.render.resolution_y = 32
    scene.render.resolution_percentage = 100
    bpy.ops.object.camera_add(location=(0, 0, 4))
    scene.camera = bpy.context.object
    scene.camera.data.type = "ORTHO"
    scene.camera.data.ortho_scale = 2 * width
    taps = []
    for i, name in enumerate(inputs):
        bpy.ops.mesh.primitive_plane_add(location=(2 * i + 1 - width, 0, 0))
        obj = bpy.context.object
        obj.name = name
        if name == "negative-scale":
            obj.scale.x = -1
        mesh = obj.data
        uv = mesh.uv_layers[0]
        uv.name = "Primary"
        second = mesh.uv_layers.new(name="Rotated")
        for loop in mesh.loops:
            x, y, _ = mesh.vertices[loop.vertex_index].co
            u, v = (1 + x) / 2, (1 + y) / 2
            uv.data[loop.index].uv = (1 - u if name == "mirror-u" else u, 1 - v if name == "mirror-v" else v)
            second.data[loop.index].uv = (v, 1 - u)
        uv.active_render = True
        mesh.uv_layers.active = uv
        mat = bpy.data.materials.new(name)
        if not mat.node_tree:
            mat.use_nodes = True
        mesh.materials.append(mat)
        tree = mat.node_tree
        texture = tree.nodes.new("ShaderNodeTexImage")
        texture.image = bpy.data.images.load(str(folder / inputs[name]), check_existing=True)
        texture.image.colorspace_settings.name = "Non-Color"
        texture.interpolation = "Closest"
        chart = tree.nodes.new("ShaderNodeUVMap")
        chart.uv_map = "Rotated" if name == "uv1" else "Primary"
        vector = chart.outputs["UV"]
        if name == "mapping":
            mapping = tree.nodes.new("ShaderNodeMapping")
            mapping.inputs["Scale"].default_value = (.5, .5, 1)
            mapping.inputs["Rotation"].default_value[2] = np.pi / 2
            mapping.inputs["Location"].default_value = (1, .5, 0)
            tree.links.new(vector, mapping.inputs["Vector"])
            vector = mapping.outputs["Vector"]
        tree.links.new(vector, texture.inputs["Vector"])
        normal = tree.nodes.new("ShaderNodeNormalMap")
        normal.uv_map = "Rotated" if name in ("uv1", "split-charts") else "Primary"
        if name == "world-bake":
            normal.space = "WORLD"
        if name == "strength":
            normal.inputs["Strength"].default_value = .5
        tree.links.new(texture.outputs["Color"], normal.inputs["Color"])
        tree.links.new(normal.outputs["Normal"], tree.nodes["Principled BSDF"].inputs["Normal"])
        taps.append((tree, normal))
    bpy.ops.wm.save_as_mainfile(filepath=str(folder / "subject.blend"))

    # Only the in-memory copy changes. Emit world-space normal components into
    # a float EXR, bypassing lighting, BSDF evaluation and display encoding.
    for tree, normal in taps:
        encode = tree.nodes.new("ShaderNodeVectorMath")
        encode.operation = "MULTIPLY_ADD"
        encode.inputs[1].default_value = (.5,) * 3
        encode.inputs[2].default_value = (.5,) * 3
        emission = tree.nodes.new("ShaderNodeEmission")
        tree.links.new(normal.outputs["Normal"], encode.inputs[0])
        tree.links.new(encode.outputs[0], emission.inputs[0])
        tree.links.new(emission.outputs[0], tree.nodes["Material Output"].inputs["Surface"])
    scene.render.engine = "CYCLES"
    scene.cycles.samples = 2
    scene.cycles.use_denoising = False
    scene.render.image_settings.file_format = "OPEN_EXR"
    scene.render.image_settings.color_depth = "32"
    scene.render.filepath = str(folder / "source.exr")
    bpy.ops.render.render(write_still=True)
    image = bpy.data.images.load(scene.render.filepath)
    rgba = np.empty((32, width * 32, 4), dtype=np.float32)
    image.pixels.foreach_get(rgba.ravel())
    samples = {}
    for i, name in enumerate(inputs):
        tile = rgba[:, 32 * i:32 * (i + 1), :3]
        samples[name] = (2 * tile[8::16, 8::16] - 1).reshape(4, 3).tolist()
    (folder / "cycles.json").write_text(json.dumps(samples, indent=2))


build(Path(sys.argv[-1]))
