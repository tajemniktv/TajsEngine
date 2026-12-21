"""Write a TajsEngine scene index and bounded, little-endian geometry chunks.

Object and material records use the same coordinate basis and PBR vocabulary
as the engine's model decoder. No Blender exporter, GLB or base64 payloads.
"""
import json
import time
import math

import bpy
import numpy as np
from mathutils import Matrix

from blender_shading import box_scale

BASIS = Matrix(((1, 0, 0, 0), (0, 0, 1, 0), (0, -1, 0, 0), (0, 0, 0, 1)))
GEOMETRY = {"MESH", "CURVE", "SURFACE", "FONT", "META"}
CHUNK_SIZE = 64 << 20
TRIANGLE_BATCH = 131072


def converted(obj, matrix):
    # Cameras and lights look down local -Z already. Mesh data is Y-up.
    return BASIS @ matrix if obj.type in {"CAMERA", "LIGHT"} else BASIS @ matrix @ BASIS.transposed()


def transform(matrix):
    t, r, s = matrix.decompose()
    composed = Matrix.LocRotScale(t, r, s)
    if any(not math.isclose(a, b, rel_tol=1e-5, abs_tol=1e-5)
           for row, rebuilt in zip(matrix, composed) for a, b in zip(row, rebuilt)):
        return {"matrix": [v for col in matrix.col for v in col]}
    return dict(translation=list(t), rotation=[r.x, r.y, r.z, r.w], scale=list(s))


def column(collection, field, width, dtype=np.float32):
    data = np.empty(len(collection) * width, dtype=dtype)
    if data.size:
        collection.foreach_get(field, data)
    return data.reshape(-1, width)


def y_up(points):
    values = points[:, (0, 2, 1)].copy(order="C")
    values[:, 2] *= -1
    return values


def box_uv(positions, vertices, triangles, world, scale):
    # Select one projection per triangle so smooth normals never interpolate
    # across unrelated axes. Work in Blender world coordinates before Y-up.
    matrix = np.asarray(world, dtype=np.float32)
    points = positions @ matrix[:3, :3].T + matrix[:3, 3]
    faces = points[vertices[triangles, 0]]
    normals = np.cross(faces[:, 1] - faces[:, 0], faces[:, 2] - faces[:, 0])
    axis = np.argmax(np.abs(normals), axis=1)
    sign = normals[np.arange(len(axis)), axis] < 0
    coords = np.empty((len(vertices), 2), dtype=np.float32)
    for dim, (u, v) in enumerate(((1, 2), (0, 2), (0, 1))):
        mask = axis == dim
        loops = triangles[mask]
        coords[loops, 0] = faces[mask, :, u] * np.where(sign[mask, None] ^ (dim == 1), -scale, scale)
        coords[loops, 1] = faces[mask, :, v] * scale
    return coords


class SceneStream:
    def __init__(self, path, report):
        self.path, self.report = path, report
        self.chunks, self.streams, self.objects = [], [], []
        self.meshes, self.cameras, self.lights = [], [], []
        self.roots, self.materials, self.animations = [], {}, []
        self.geometry = {}
        self.projections = {}
        self.file = None
        self.last_update = 0

    def progress(self, stage):
        self.report["stage"] = stage
        now = time.monotonic()
        if now - self.last_update > 5:
            print("Evaluating", stage, flush=True)
            self.last_update = now

    def close(self):
        if self.file:
            self.file.close()
            self.file = None

    def stream(self, data, indices=False):
        data = np.ascontiguousarray(data, dtype="<u4" if indices else "<f4")
        if not data.size or data.nbytes > CHUNK_SIZE:
            raise ValueError(f"Invalid attribute stream length {data.nbytes}.")
        if not self.file or self.file.tell() + data.nbytes > CHUNK_SIZE:
            self.close()
            self.file = (self.path.parent / f"geometry-{len(self.chunks)}.tbc").open("xb")
            self.chunks.append(0)
        self.streams.append([len(self.chunks) - 1, self.file.tell(), len(data),
                             1 if data.ndim == 1 else data.shape[1], indices])
        self.file.write(memoryview(data).cast("B"))
        self.chunks[-1] = self.file.tell()
        return len(self.streams) - 1

    def material(self, mat, names):
        key = (mat, names)
        if key not in self.materials:
            self.materials[key] = len(self.materials)
        return self.materials[key]

    def primitive(self, positions, vertices, normal, uv, loops, mat, names):
        # Split only at discontinuities in corner normals or UVs. Batching
        # keeps the temporary sort independent of total scene/mesh size.
        corners = loops.ravel()
        attrs = [vertices[corners].view(np.float32), normal[corners]]
        attrs.extend(layer[corners] for layer in uv)
        records = np.concatenate(attrs, axis=1)
        packed = records.view(np.dtype((np.void, records.strides[0]))).ravel()
        _, first, indices = np.unique(packed, return_index=True, return_inverse=True)
        selected = corners[first]
        points = positions[vertices[selected, 0]]
        attributes = dict(POSITION=self.stream(y_up(points)), NORMAL=self.stream(y_up(normal[selected])))
        for i, layer in enumerate(uv):
            values = layer[selected]
            values[:, 1] = 1 - values[:, 1]
            attributes[f"TEXCOORD_{i}"] = self.stream(values)
        result = dict(attributes=attributes, indices=self.stream(indices.ravel(), True))
        if mat:
            result["material"] = self.material(mat, names)
        return result

    def mesh(self, obj, evaluated, graph, world):
        deforming = obj.type != "MESH" or obj.modifiers or getattr(obj.data, "shape_keys", None)
        bindings = tuple(slot.material for slot in evaluated.material_slots)
        # Geometry Nodes can supply many distinct evaluated meshes under
        # one original object. Re-evaluating that object for each instance
        # can return just the empty instancer, losing the generated geometry.
        borrowed = evaluated.type == "MESH"
        key = (evaluated.data.as_pointer() if borrowed else obj, bindings)
        for mat in bindings:
            if mat not in self.projections:
                self.projections[mat] = box_scale(mat)
        if any(self.projections[mat] for mat in bindings):
            key += (tuple(value for row in world for value in row),)
        if key in self.geometry:
            return self.geometry[key]
        mesh = evaluated.data if borrowed else evaluated.to_mesh(preserve_all_data_layers=True, depsgraph=graph)
        try:
            if mesh is None or not mesh.vertices:
                self.geometry[key] = None
                return None
            name = (mesh.name if borrowed else obj.data.name) + (" / " + obj.name if deforming else "")
            positions = column(mesh.vertices, "co", 3)
            primitives = []
            if not mesh.polygons:
                if mesh.edges:
                    edges = column(mesh.edges, "vertices", 2, np.int32)
                    for begin in range(0, len(edges), TRIANGLE_BATCH):
                        pts, idx = np.unique(edges[begin:begin + TRIANGLE_BATCH].ravel(), return_inverse=True)
                        primitives.append(dict(mode=1, attributes=dict(POSITION=self.stream(y_up(positions[pts]))),
                                               indices=self.stream(idx.ravel(), True)))
                else:
                    for begin in range(0, len(positions), TRIANGLE_BATCH):
                        primitives.append(dict(mode=0, attributes=dict(POSITION=self.stream(y_up(positions[begin:begin + TRIANGLE_BATCH])))))
            else:
                mesh.calc_loop_triangles()
                triangles = column(mesh.loop_triangles, "loops", 3, np.int32)
                slots = column(mesh.loop_triangles, "material_index", 1, np.int32).ravel()
                vertices = column(mesh.loops, "vertex_index", 1, np.int32)
                normals = column(mesh.corner_normals, "vector", 3)
                layers = sorted(mesh.uv_layers, key=lambda layer: not layer.active_render)[:2]
                uv = [column(layer.data, "uv", 2) for layer in layers]
                names = tuple(layer.name for layer in layers)
                # Geometry Nodes can leave texture coordinates as named point
                # vectors instead of face-corner UV layers. Expand point data
                # through the loop indices, preserving seams on corner data.
                if not layers:
                    for attr in mesh.attributes:
                        if not attr.name.lower().startswith("uv") or attr.domain not in {"POINT", "CORNER"}:
                            continue
                        if attr.data_type not in {"FLOAT_VECTOR", "FLOAT2"}:
                            continue
                        coords = column(attr.data, "vector", 3 if attr.data_type == "FLOAT_VECTOR" else 2)[:, :2]
                        uv.append(coords[vertices[:, 0]] if attr.domain == "POINT" else coords)
                        names += (attr.name,)
                        if len(uv) == 2:
                            break
                for slot in np.unique(slots):
                    subset = triangles[slots == slot]
                    mat = bindings[slot] if 0 <= slot < len(bindings) else None
                    maps, labels = uv, names
                    scale = self.projections.get(mat)
                    if scale and len(uv) < 2:
                        maps = uv + [box_uv(positions, vertices, subset, world, scale)]
                        labels = names + (None,)
                    for begin in range(0, len(subset), TRIANGLE_BATCH):
                        primitives.append(self.primitive(positions, vertices, normals, maps, subset[begin:begin + TRIANGLE_BATCH], mat, labels))
            if not primitives:
                return None
            self.geometry[key] = len(self.meshes)
            self.meshes.append(dict(name=name, primitives=primitives))
            return self.geometry[key]
        finally:
            if not borrowed:
                evaluated.to_mesh_clear()

    def light(self, obj):
        data = obj.data
        power = data.energy * (2 ** getattr(data, "exposure", 0)) * 683.0
        if not getattr(data, "normalize", True):
            power *= data.area(matrix_world=obj.matrix_world)
        kind = data.type
        intensity = power if kind == "SUN" else power / (math.pi if kind == "AREA" else 4 * math.pi)
        record = dict(name=data.name, kind=kind, intensity=max(0, intensity), color=list(data.color),
                      shadows=data.use_shadow)
        if kind == "AREA":
            record.update(width=data.size, height=data.size_y if data.shape in {"RECTANGLE", "ELLIPSE"} else data.size,
                          ellipse=data.shape in {"DISK", "ELLIPSE"})
            half = min(getattr(data, "spread", math.pi), math.pi) * .5
            if half < math.radians(.5):
                half = math.radians(.5)
                self.report["diagnostics"].append(f"Area light '{obj.name}' uses the minimum supported spread of 1 degree.")
            # Integrate cos(theta) - sin(theta) / tan(half) over the emission cone.
            # The engine stores peak candela, while Blender supplies total power.
            record.update(outer=half, intensity=record["intensity"] / (1 - half / math.tan(half)))
        if kind == "SPOT":
            outer = min(data.spot_size / 2, math.pi / 2)
            record.update(inner=outer * (1 - max(data.spot_blend, 1e-5)), outer=outer)
        self.lights.append(record)
        return len(self.lights) - 1

    def camera(self, scene, camera):
        render = scene.render
        aspect = (render.resolution_x * render.pixel_aspect_x) / (render.resolution_y * render.pixel_aspect_y)
        frame = camera.view_frame(scene=scene)
        height = max(p.y for p in frame) - min(p.y for p in frame)
        if camera.type == "ORTHO":
            data = dict(type="orthographic", orthographic=dict(xmag=height * aspect / 2, ymag=height / 2,
                        znear=camera.clip_start, zfar=camera.clip_end))
        else:
            if camera.type != "PERSP":
                self.report["diagnostics"].append(f"Camera '{camera.name}' uses a perspective approximation.")
            data = dict(type="perspective", perspective=dict(aspectRatio=aspect, yfov=2 * math.atan2(height / 2, abs(frame[0].z)),
                        znear=camera.clip_start, zfar=camera.clip_end))
        self.cameras.append(dict(name=camera.name, **data))
        return len(self.cameras) - 1

    def collect(self, scene, library_name):
        scene.frame_set(scene.frame_current)
        graph = bpy.context.evaluated_depsgraph_get()
        graph.update()
        ids = {obj: i for i, obj in enumerate(scene.objects)}
        worlds = {obj: converted(obj, obj.evaluated_get(graph).matrix_world) for obj in ids}
        for obj, index in ids.items():
            self.progress(f"object '{obj.name}'")
            evaluated = obj.evaluated_get(graph)
            matrix = worlds[obj]
            parent = ids.get(obj.parent)
            if parent is not None:
                matrix = worlds[obj.parent].inverted_safe() @ matrix
            else:
                self.roots.append(index)
            node = dict(name=library_name(obj) + obj.name, **transform(matrix))
            if obj.hide_render:
                node["extensions"] = {"KHR_node_visibility": {"visible": False}}
            if obj.type in GEOMETRY:
                mesh = self.mesh(obj, evaluated, graph, evaluated.matrix_world)
                if mesh is not None:
                    node["mesh"] = mesh
            elif obj.type == "LIGHT":
                node["light"] = self.light(evaluated)
            elif obj.type == "CAMERA":
                node["camera"] = self.camera(scene, evaluated.data)
            elif obj.type not in {"EMPTY", "ARMATURE"}:
                self.report["diagnostics"].append(f"Imported only the transform for '{obj.name}' ({obj.type}).")
            self.objects.append(node)
        for obj, index in ids.items():
            if obj.parent in ids:
                self.objects[ids[obj.parent]].setdefault("children", []).append(index)
        for instance in graph.object_instances:
            if not instance.is_instance or not instance.object or instance.object.type not in GEOMETRY:
                continue
            obj = instance.object.original
            self.progress(f"generated instance '{obj.name}'")
            mesh = self.mesh(obj, instance.object, graph, instance.matrix_world)
            if mesh is None:
                continue
            self.roots.append(len(self.objects))
            suffix = ".".join(str(i) for i in instance.persistent_id if i != 2147483647)
            node = dict(name=f"{obj.name} Instance {suffix}", mesh=mesh, **transform(converted(obj, instance.matrix_world)))
            if obj.hide_render:
                node["extensions"] = {"KHR_node_visibility": {"visible": False}}
            self.objects.append(node)
        return ids

    def animate(self, scene, tracks, fps):
        samplers, channels = [], []
        time = None
        for index, poses in tracks:
            if time is None:
                time = self.stream(np.arange(len(poses), dtype=np.float32) / fps)
            for prop, values in zip(("translation", "rotation", "scale"), zip(*poses)):
                output = self.stream(np.array([(v.x, v.y, v.z, v.w) if prop == "rotation" else tuple(v) for v in values]))
                channels.append(dict(sampler=len(samplers), target=dict(node=index, path=prop)))
                samplers.append(dict(input=time, output=output))
        if channels:
            self.animations.append(dict(name=scene.name, samplers=samplers, channels=channels))

    def finish(self, shading):
        self.close()
        self.report["stage"] = "World illumination"
        shading.world()
        materials = []
        for mat, uv_names in self.materials:
            self.progress(f"material '{mat.name}'")
            data = shading.material(mat, uv_names)
            if mat.original.name_full in self.report.get("incomplete_materials", ()):
                shading.omitted_bindings.add("*")
            if shading.omitted_bindings:
                data["tajsOmittedBindings"] = sorted(shading.omitted_bindings)
            materials.append(data)
        index = dict(format="tajs.blender.stream", version=1, chunks=self.chunks, streams=self.streams,
                     objects=self.objects, roots=self.roots, meshes=self.meshes, lights=self.lights, cameras=self.cameras,
                     animations=self.animations, materials=materials, images=shading.images, textures=shading.textures,
                     samplers=shading.samplers)
        self.report["stage"] = "writing scene index"
        with self.path.open("x", encoding="utf-8") as file:
            json.dump(index, file, allow_nan=False, separators=(",", ":"), ensure_ascii=False)
        self.report.pop("stage", None)
