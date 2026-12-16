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


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test_shading(Path(directory))
    print("Blender panorama orientation and material bake passed.")
