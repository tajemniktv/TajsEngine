"""Run in Blender background mode with factory settings and autoexec disabled."""
from pathlib import Path
import sys
import tempfile

import bpy
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "import"))
from blender_volume import sample_volume


def test_volume(directory):
    scene = bpy.context.scene
    cube = scene.objects["Cube"]
    cube.location = (10, 0, 0)
    material = bpy.data.materials.new("Volume probe")
    if not material.node_tree:
        material.use_nodes = True
    cube.data.materials.clear()
    cube.data.materials.append(material)
    tree = material.node_tree
    tree.nodes.clear()
    scatter = tree.nodes.new("ShaderNodeVolumeScatter")
    scatter.inputs["Anisotropy"].default_value = -.25
    output = tree.nodes.new("ShaderNodeOutputMaterial")
    tree.links.new(scatter.outputs[0], output.inputs["Volume"])
    position = tree.nodes.new("ShaderNodeNewGeometry")
    dot = tree.nodes.new("ShaderNodeVectorMath")
    dot.operation = "DOT_PRODUCT"
    dot.inputs[1].default_value = (1, 2, 4)
    tree.links.new(position.outputs["Position"], dot.inputs[0])
    tree.links.new(dot.outputs["Value"], scatter.inputs["Density"])

    # World X offset is 10, so this reference maps the cell centers to
    # (2 + local X, 1 + local Y, 1 + local Z). Its mean color exceeds one.
    reference = bpy.data.objects.new("Coordinate origin", None)
    scene.collection.objects.link(reference)
    reference.location = (8, -1, -1)
    coordinates = tree.nodes.new("ShaderNodeTexCoord")
    coordinates.object = reference
    tree.links.new(coordinates.outputs["Object"], scatter.inputs["Color"])

    material.keyframe_insert(data_path="diffuse_color", frame=1)
    graph = bpy.context.evaluated_depsgraph_get()
    evaluated = cube.evaluated_get(graph).material_slots[0].material
    assert evaluated.is_evaluated and evaluated.original == material
    report = {"diagnostics": []}
    field = sample_volume(evaluated, scene, directory, report)
    assert field, report
    assert field["anisotropy"] == -.25
    assert field["lower"] == [-1] * 3 and field["upper"] == [1] * 3
    y, z, x = (np.indices((32,) * 3) + .5) / 16 - 1
    density = 10 + x + 2 * y + 4 * z
    color = np.average(np.stack([2 + x, 1 + y, 1 + z], axis=-1).reshape(-1, 3), axis=0, weights=density.ravel())
    np.testing.assert_allclose(field["density"], density.ravel() * color.max(), rtol=1e-5)
    np.testing.assert_allclose(field["color"], color / color.max(), rtol=1e-5)
    assert output.inputs["Volume"].is_linked and not output.inputs["Surface"].is_linked
    assert not list(directory.iterdir())
    tree.links.remove(output.inputs["Volume"].links[0])
    assert sample_volume(material, scene, directory, report) is None


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        test_volume(Path(folder))
    print("Blender volume sampling passed.")
