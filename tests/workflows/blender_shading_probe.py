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
