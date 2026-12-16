"""Run in Blender background mode with factory settings and autoexec disabled."""
from pathlib import Path
import sys
import tempfile

import bpy
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "import"))
from blender_shading import Shading, pixels


def check_panorama(path, width, height, samples):
    # The bridge's RGBE writer consumes Blender's equirectangular convention.
    image = np.asarray(samples).reshape(height, width, 4)
    for row, col, expected in ((height // 2, width // 2, [1, .5, .5]),
                               (height // 2, width // 4, [.5, 1, .5]),
                               (height - 1, width // 2, [.5, .5, 1])):
        np.testing.assert_allclose(image[row, col, :3], expected, atol=.005)


def test_shading(folder):
    scene = bpy.context.scene
    report = {"diagnostics": []}
    shading = Shading(scene, folder / "output", report, check_panorama)
    tree = scene.world.node_tree
    coord = tree.nodes.new("ShaderNodeTexCoord")
    color = tree.nodes.new("ShaderNodeVectorMath")
    color.operation = "MULTIPLY_ADD"
    color.inputs[1].default_value = (.5, .5, .5)
    color.inputs[2].default_value = (.5, .5, .5)
    tree.links.new(coord.outputs["Generated"], color.inputs[0])
    tree.links.new(color.outputs[0], tree.nodes["Background"].inputs["Color"])
    shading.world()
    assert report["environment"]["strength"] == 1

    material = bpy.data.materials.new("Graph bake")
    material.use_nodes = True
    tree = material.node_tree
    shader = tree.nodes["Principled BSDF"]
    node = tree.nodes.new("ShaderNodeMath")
    node.operation = "MULTIPLY"
    node.inputs[0].default_value = .25
    node.inputs[1].default_value = .5
    tree.links.new(node.outputs[0], shader.inputs["Roughness"])
    packed = shading.material(material, ("UVMap",))["pbrMetallicRoughness"]
    image = shading.images[shading.textures[packed["metallicRoughnessTexture"]["index"]]["source"]]
    result = bpy.data.images.load(str(folder / image["uri"]))
    result.colorspace_settings.name = "Non-Color"
    np.testing.assert_allclose(pixels(result)[512, 512], [1, .125, 1, 1], atol=.005)
    bpy.data.images.remove(result)
    assert shader.inputs["Roughness"].links[0].from_node == node
    assert "metallicRoughnessTexture" not in shading.material(material, ())["pbrMetallicRoughness"]

    # A translated vertical wall needs horizontal distance and world height,
    # even when the authored UVs for other channels span just a tiny strip.
    from blender_stream import box_uv
    from blender_shading import box_scale
    from mathutils import Matrix
    position = tree.nodes.new("ShaderNodeNewGeometry")
    multiply = tree.nodes.new("ShaderNodeVectorMath")
    multiply.operation = "MULTIPLY"
    multiply.inputs[1].default_value = (.3, .3, .3)
    tree.links.new(position.outputs["Position"], multiply.inputs[0])
    brick = tree.nodes.new("ShaderNodeTexImage")
    brick.projection = "BOX"
    brick.image = bpy.data.images.new("Brick", 8, 8)
    tree.links.new(multiply.outputs[0], brick.inputs["Vector"])
    tree.links.new(brick.outputs[0], shader.inputs["Base Color"])
    uv = box_uv(np.array([[0, 0, 0], [1, 0, 0], [0, 0, 2]], dtype=np.float32),
                np.arange(3)[:, None], np.array([[0, 1, 2]]),
                Matrix.Translation((0, -12, 3)), box_scale(material))
    np.testing.assert_allclose(uv[:, 1], [.9, .9, 1.5], atol=1e-6)
    assert np.isclose(abs(uv[1, 0] - uv[0, 0]), .3)
    packed = shading.material(material, ("UVMap", None))["pbrMetallicRoughness"]
    assert packed["baseColorTexture"]["texCoord"] == 1
    assert packed["metallicRoughnessTexture"].get("texCoord", 0) == 0

    blocker = tree.nodes.new("ShaderNodeMixShader")
    transparent = tree.nodes.new("ShaderNodeBsdfTransparent")
    paths = tree.nodes.new("ShaderNodeLightPath")
    tree.links.new(paths.outputs["Is Camera Ray"], blocker.inputs[0])
    tree.links.new(shader.outputs[0], blocker.inputs[1])
    tree.links.new(transparent.outputs[0], blocker.inputs[2])
    tree.links.new(blocker.outputs[0], tree.nodes["Material Output"].inputs["Surface"])
    translated = shading.material(material, ("UVMap",))
    assert translated["alphaMode"] == "MASK"
    assert translated["pbrMetallicRoughness"]["baseColorFactor"][3] == 0

    cube = scene.objects["Cube"]
    cube.data.materials.clear()
    cube.data.materials.append(material)
    dark = tree.nodes.new("ShaderNodeEmission")
    dark.inputs["Strength"].default_value = 0
    half = tree.nodes.new("ShaderNodeValue")
    half.outputs[0].default_value = .5
    tree.links.new(half.outputs[0], blocker.inputs[0])
    tree.links.new(dark.outputs[0], blocker.inputs[2])
    color = tree.nodes.new("ShaderNodeRGB")
    color.outputs[0].default_value = (.5, .2, .1, 1)
    tree.links.new(color.outputs[0], shader.inputs["Base Color"])
    tree.links.new(color.outputs[0], shader.inputs["Emission Color"])
    shader.inputs["Emission Strength"].default_value = 8
    tree.links.new(position.outputs["Normal"], shader.inputs["Normal"])
    evaluated = cube.evaluated_get(bpy.context.evaluated_depsgraph_get())
    baked = shading.material(evaluated.material_slots[0].material, ("UVMap",))
    assert "normalTexture" in baked
    assert any("on 'Cube' UVs" in note for note in report["diagnostics"])
    peak = baked["extensions"]["KHR_materials_emissive_strength"]["emissiveStrength"]
    np.testing.assert_allclose(peak, 2, atol=.01)
    base = baked["pbrMetallicRoughness"]["baseColorTexture"]
    path = folder / shading.images[shading.textures[base["index"]]["source"]]["uri"]
    result = bpy.data.images.load(str(path))
    expected = 1.055 * np.array([.25, .1, .05]) ** (1 / 2.4) - .055
    result.colorspace_settings.name = "Non-Color"
    np.testing.assert_allclose(pixels(result)[:, :, :3].max(axis=(0, 1)), expected, atol=.005)
    result.colorspace_settings.name = "sRGB"

    # Packed data can have a stale file name or no accessible disk source.
    result.pack()
    result.filepath = "//missing.jpg"
    brick.projection = "FLAT"
    brick.image = result
    tree.links.remove(brick.inputs["Vector"].links[0])
    tree.links.new(brick.outputs[0], shader.inputs["Base Color"])
    tree.links.new(shader.outputs[0], tree.nodes["Material Output"].inputs["Surface"])
    raw = shading.material(material, ("UVMap",))["pbrMetallicRoughness"]["baseColorTexture"]
    copy = folder / shading.images[shading.textures[raw["index"]]["source"]]["uri"]
    assert copy.suffix == ".png" and copy.read_bytes() == path.read_bytes()

    # A glossy branch behind a transparent mix should not become an opaque wall.
    glossy = tree.nodes.new("ShaderNodeBsdfAnisotropic")
    glossy.inputs["Roughness"].default_value = .02
    tree.links.remove(blocker.inputs[0].links[0])
    blocker.inputs[0].default_value = .02
    tree.links.new(transparent.outputs[0], blocker.inputs[1])
    tree.links.new(glossy.outputs[0], blocker.inputs[2])
    tree.links.new(blocker.outputs[0], tree.nodes["Material Output"].inputs["Surface"])
    glass = shading.material(material, ("UVMap",))
    assert glass["alphaMode"] == "BLEND"
    assert np.isclose(glass["pbrMetallicRoughness"]["baseColorFactor"][3], .02)

    leaf = tree.nodes.new("ShaderNodeBsdfTranslucent")
    add = tree.nodes.new("ShaderNodeAddShader")
    tree.links.new(shader.outputs[0], add.inputs[0])
    tree.links.new(leaf.outputs[0], add.inputs[1])
    tree.links.new(add.outputs[0], blocker.inputs[2])
    material.use_backface_culling = True
    foliage = shading.material(material, ("UVMap",))
    assert foliage["doubleSided"] and foliage["alphaMode"] == "BLEND"
    assert "baseColorTexture" in foliage["pbrMetallicRoughness"]

    # Only the active nested shader contributes, despite the old Principled
    # node and texture links still existing outside the group.
    group = bpy.data.node_groups.new("Floor", "ShaderNodeTree")
    group.interface.new_socket(name="Surface", in_out="OUTPUT", socket_type="NodeSocketShader")
    terminal = group.nodes.new("NodeGroupOutput")
    floor = group.nodes.new("ShaderNodeBsdfPrincipled")
    floor.inputs["Base Color"].default_value = (.25, .1, .05, 1)
    floor.inputs["Roughness"].default_value = .625
    group.links.new(floor.outputs[0], terminal.inputs["Surface"])
    node = tree.nodes.new("ShaderNodeGroup")
    node.node_tree = group
    tree.links.new(node.outputs["Surface"], tree.nodes["Material Output"].inputs["Surface"])
    pbr = shading.material(material, ("UVMap",))["pbrMetallicRoughness"]
    for key, peak in (("baseColorTexture", expected), ("metallicRoughnessTexture", [1, .625, 1])):
        item = shading.images[shading.textures[pbr[key]["index"]]["source"]]
        result = bpy.data.images.load(str(folder / item["uri"]))
        result.colorspace_settings.name = "Non-Color"
        # Cycles diffuse color excludes the small Fresnel reflection component.
        np.testing.assert_allclose(pixels(result)[:, :, :3].max(axis=(0, 1)), peak, atol=.01)
        bpy.data.images.remove(result)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test_shading(Path(directory))
    print("Blender panorama orientation and material bake passed.")
