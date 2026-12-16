"""Freeze Blender Volume Scatter graphs on a local-space voxel lattice."""
from contextlib import ExitStack
from pathlib import Path
import tempfile

import bpy
import numpy as np
from mathutils.bvhtree import BVHTree

from blender_shading import Shading, output, pixels, source

SIZE = 32


def lattice(obj):
    bounds = np.asarray(obj.bound_box)
    low, high = bounds.min(axis=0), bounds.max(axis=0)
    if not np.all(high > low):
        raise ValueError("Degenerate volume bounds.")
    # Native axes are Blender X, Z, Y. Flatten with native X changing fastest.
    grid = (np.indices((SIZE,) * 3).reshape(3, -1).T[:, (2, 0, 1)] + .5) / SIZE
    local = low + grid * (high - low)
    return low, high, grid, local


def interior(obj, local):
    # Scan each native Z column from outside the closed boundary. Alternating
    # crossings handle inward normals and hollow shells without filling corners.
    mesh = obj.data
    tree = BVHTree.FromPolygons([v.co for v in mesh.vertices], [p.vertices[:] for p in mesh.polygons])
    columns = local.reshape(SIZE, SIZE * SIZE, 3)
    mask = np.zeros(columns.shape[:2], dtype=bool)
    step = columns[1, 0, 1] - columns[0, 0, 1]
    for i, (x, y, z) in enumerate(columns[0]):
        origin = y - step
        for _ in range(128):
            point = tree.ray_cast((x, origin, z), (0, 1, 0))[0]
            if point is None or point.y > columns[-1, i, 1]:
                break
            mask[:, i] ^= columns[:, i, 1] >= point.y
            origin = point.y + step * 1e-4
        else:
            raise ValueError("Too many coincident volume boundary crossings.")
    return mask.ravel()


def coordinates(tree, obj, grid, local, cleanup):
    # Nearest filtering keeps every ray at a voxel center, independent of the
    # camera's subpixel sampling pattern. Float textures retain negative XYZ.
    cache = {}
    world = np.asarray(obj.matrix_world)
    for node in list(tree.nodes):
        if node.type not in {"NEW_GEOMETRY", "TEX_COORD"}:
            continue
        for socket in node.outputs:
            if not socket.is_linked:
                continue
            if socket.name == "Generated":
                data = grid
            elif socket.name == "Position":
                data = local @ world[:3, :3].T + world[:3, 3]
            elif socket.name == "Object":
                if node.object:
                    matrix = np.asarray(node.object.matrix_world.inverted()) @ world
                    data = local @ matrix[:3, :3].T + matrix[:3, 3]
                else:
                    data = local
            else:
                raise ValueError(f"Unsupported volume coordinates: {socket.name}")
            key = (socket.name, getattr(node, "object", None))
            if key not in cache:
                image = bpy.data.images.new("Volume coordinates", width=SIZE, height=SIZE * SIZE, float_buffer=True)
                cleanup.callback(bpy.data.images.remove, image)
                image.colorspace_settings.name = "Non-Color"
                rgba = np.ones((len(data), 4), dtype=np.float32)
                rgba[:, :3] = data
                image.pixels.foreach_set(rgba.ravel())
                image.update()
                texture = tree.nodes.new("ShaderNodeTexImage")
                texture.image = image
                texture.interpolation = "Closest"
                cache[key] = texture.outputs["Color"]
            for target in [link.to_socket for link in socket.links]:
                tree.links.new(cache[key], target)


def evaluate(scene, material, directory, report, cleanup):
    # Reuse the isolated shader evaluation plane. A 32 x 1024 atlas packs one
    # XY slice per 32 rows. EXR avoids display transforms and quantization.
    shading = Shading(scene, Path(directory) / "volume", report, None)
    stage = shading.evaluation_scene()
    camera, plane = stage.camera, shading.plane
    cleanup.callback(bpy.data.scenes.remove, stage)
    cleanup.callback(bpy.data.cameras.remove, camera.data)
    cleanup.callback(bpy.data.meshes.remove, plane.data)
    cleanup.callback(bpy.data.objects.remove, camera)
    cleanup.callback(bpy.data.objects.remove, plane)
    camera.data.type = "ORTHO"
    camera.data.ortho_scale = 2
    camera.location = (0, 0, 1)
    plane.scale.x = 1 / SIZE
    plane.data.materials.append(material)
    stage.render.resolution_x = SIZE
    stage.render.resolution_y = SIZE * SIZE
    with tempfile.TemporaryDirectory(dir=directory) as folder:
        path = str(Path(folder) / "volume.exr")
        stage.render.filepath = path
        if "FINISHED" not in bpy.ops.render.render(scene=stage.name, write_still=True):
            raise RuntimeError("Blender cancelled volume evaluation.")
        image = bpy.data.images.load(path, check_existing=False)
        try:
            data = pixels(image).reshape(-1, 4)[:, :3]
            if not np.isfinite(data).all():
                raise ValueError("Non-finite volume data.")
            return data
        finally:
            bpy.data.images.remove(image)


def sample_volume(mat, scene, directory, report):
    mat = mat.original
    terminal = output(mat.node_tree, "OUTPUT_MATERIAL") if mat.node_tree else None
    volume = source(terminal.inputs["Volume"]) if terminal else None
    if not volume or volume.node.type != "VOLUME_SCATTER" or volume.node.inputs["Anisotropy"].is_linked:
        return None
    obj = next((o for o in scene.objects if o.type == "MESH" and
                any(slot.material == mat for slot in o.material_slots)), None)
    if not obj:
        return None
    try:
        with ExitStack() as cleanup:
            copy = mat.copy()
            cleanup.callback(bpy.data.materials.remove, copy)
            tree = copy.node_tree
            terminal = tree.nodes[terminal.name]
            scatter = tree.nodes[volume.node.name]
            low, high, grid, local = lattice(obj)
            coordinates(tree, obj, grid, local, cleanup)
            for socket in terminal.inputs:
                for link in list(socket.links):
                    tree.links.remove(link)
            emission = tree.nodes.new("ShaderNodeEmission")
            tree.links.new(emission.outputs[0], terminal.inputs["Surface"])
            strength = emission.inputs["Strength"]
            density_input = scatter.inputs["Density"]
            if density_input.is_linked:
                tree.links.new(source(density_input), strength)
                density = evaluate(scene, copy, directory, report, cleanup)[:, 0].copy()
                tree.links.remove(strength.links[0])
            else:
                density = np.full(SIZE ** 3, density_input.default_value)
            density = np.maximum(0, density)
            density[~interior(obj, local)] = 0
            color_input = scatter.inputs["Color"]
            if color_input.is_linked:
                strength.default_value = 1
                tree.links.new(source(color_input), emission.inputs["Color"])
                colors = evaluate(scene, copy, directory, report, cleanup).astype(np.float64)
                color = np.average(np.maximum(0, colors), axis=0, weights=density if density.any() else None)
                report["diagnostics"].append(f"Volume '{mat.name}' uses density-weighted mean scattering color.")
            else:
                color = color_input.default_value[:3]
            # Cycles allows HDR scattering coefficients. Keep their integrated
            # magnitude in the scalar field without clipping the channel ratios.
            peak = max(1., max(color))
            density *= peak
            anisotropy = float(scatter.inputs["Anisotropy"].default_value)
            if not abs(anisotropy) < 1:
                raise ValueError("Anisotropy must lie strictly between -1 and 1.")
            return dict(density=density.tolist(), lower=low[[0, 2, 1]].tolist(), upper=high[[0, 2, 1]].tolist(),
                        color=np.clip(np.asarray(color) / peak, 0, 1).tolist(), anisotropy=anisotropy)
    except (ValueError, RuntimeError, TypeError) as error:
        report["diagnostics"].append(f"Could not sample volume '{mat.name}': {error}")
        return None
