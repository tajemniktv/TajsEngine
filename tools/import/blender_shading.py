"""Translate Blender surface inputs and evaluate unrepresentable UV graphs in Cycles."""
import math
from pathlib import Path
import shutil
import struct
import zlib

import bpy
import numpy as np


def source(socket):
    visited = set()
    while socket and socket.is_linked:
        out = socket.links[0].from_socket
        if out.node in visited:
            break
        visited.add(out.node)
        if out.node.type != "REROUTE":
            return out
        socket = out.node.inputs[0]
    return None


def output(tree, kind):
    return next((n for n in tree.nodes if n.type == kind and n.is_active_output), None)


def position_scale(vector, group=None):
    """Recognize Position * uniform scalar, optionally inside a mapping group."""
    if not vector:
        return None
    node = vector.node
    if node.type == "GROUP" and group is None and node.node_tree:
        terminal = output(node.node_tree, "GROUP_OUTPUT")
        if terminal and vector.name in terminal.inputs:
            return position_scale(source(terminal.inputs[vector.name]), node)
    if node.type == "MAPPING" and node.vector_type == "POINT":
        # Translation is evaluated in the tile. Rotation or non-unit scaling
        # would change its period.
        rotation, scale = node.inputs[2:4]
        if not rotation.is_linked and not scale.is_linked and not any(rotation.default_value) and all(
                v == 1 for v in scale.default_value):
            vector = source(node.inputs[0])
            node = vector.node if vector else None
    if not node:
        return None
    if node.type == "NEW_GEOMETRY" and vector.name == "Position":
        return 1.0
    if node.type != "VECT_MATH" or node.operation != "MULTIPLY":
        return None
    a, b = node.inputs[:2]
    if not (source(a) and source(a).node.type == "NEW_GEOMETRY" and source(a).name == "Position"):
        a, b = b, a
        if not (source(a) and source(a).node.type == "NEW_GEOMETRY" and source(a).name == "Position"):
            return None
    values = []
    if not b.is_linked:
        values = list(b.default_value)
    elif source(b) and source(b).node.type == "COMBXYZ":
        for component in source(b).node.inputs[:3]:
            link = source(component)
            if link and link.node.type == "GROUP_INPUT" and group:
                component = group.inputs[link.name]
                link = source(component)
            if link and link.node.type != "VALUE":
                return None
            values.append((link or component).default_value)
    if values and min(values) == max(values) and 1e-4 <= values[0] <= 1e4:
        return values[0]
    return None


def upstream(socket):
    pending, visited = [socket], set()
    while pending:
        link = pending.pop()
        if not link or link.node in visited:
            continue
        node = link.node
        visited.add(node)
        yield node
        pending.extend(source(i) for i in node.inputs if i.is_linked)


def uses_box(socket):
    return any(n.type == "TEX_IMAGE" and n.projection == "BOX" for n in upstream(socket))


def box_scale(material):
    if not material or not material.node_tree:
        return None
    scales = [position_scale(source(n.inputs["Vector"])) for n in material.node_tree.nodes
              if n.type == "TEX_IMAGE" and n.image and n.projection == "BOX" and n.extension == "REPEAT"]
    # Preserve the dominant tile period for layered materials.
    return max(filter(None, scales), key=scales.count, default=None)


def pixels(image):
    width, height = image.size
    if not width or not height or width * height > 64 * 1024 * 1024:
        raise ValueError(f"Image '{image.name}' is empty or too large to repack ({width}x{height}).")
    result = np.empty((height, width, 4), dtype=np.float32)
    image.pixels.foreach_get(result.ravel())
    return result


def resize(data, width, height):
    h, w = data.shape[:2]
    if (w, h) == (width, height):
        return data
    x = ((np.arange(width) + 0.5) * w / width).astype(int)
    y = ((np.arange(height) + 0.5) * h / height).astype(int)
    return data[y[:, None], x]


def png(path, rgba, srgb):
    h, w = rgba.shape[:2]
    with path.open("wb") as stream:
        def chunk(tag, data):
            stream.write(struct.pack(">I", len(data)))
            stream.write(tag)
            stream.write(data)
            stream.write(struct.pack(">I", zlib.crc32(data, zlib.crc32(tag))))
        stream.write(b"\x89PNG\r\n\x1a\n")
        chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
        encoder = zlib.compressobj(2)
        for row in rgba[::-1]:
            row = np.clip(row, 0, 1)
            if srgb:
                rgb = row[:, :3]
                row[:, :3] = np.where(rgb <= 0.0031308, 12.92 * rgb, 1.055 * rgb ** (1 / 2.4) - 0.055)
            data = encoder.compress(b"\0" + (row * 255 + 0.5).astype(np.uint8).tobytes())
            if data:
                chunk(b"IDAT", data)
        chunk(b"IDAT", encoder.flush())
        chunk(b"IEND", b"")


class Shading:
    def __init__(self, scene, output_path, report, write_hdr):
        self.scene = scene
        self.directory = Path(output_path).parent
        self.report = report
        self.write_hdr = write_hdr
        self.images, self.textures, self.samplers = [], [], []
        self.cache = {}
        self.stage = None

    def note(self, message):
        if message not in self.report["diagnostics"]:
            self.report["diagnostics"].append(message)

    def evaluation_scene(self):
        # A separate scene excludes source geometry, lights, compositor and render settings.
        if self.stage is None:
            stage = self.stage = bpy.data.scenes.new("TajsEngine Shader Evaluation")
            stage.render.engine = "CYCLES"
            stage.cycles.samples = 1
            stage.cycles.use_denoising = False
            stage.cycles.device = "CPU"
            stage.render.resolution_percentage = 100
            stage.render.image_settings.file_format = "OPEN_EXR"
            stage.render.image_settings.color_depth = "32"
            stage.render.filter_size = 0.01
            stage.frame_set(self.scene.frame_current)
            camera = bpy.data.objects.new("Bake Camera", bpy.data.cameras.new("Bake Camera"))
            stage.collection.objects.link(camera)
            stage.camera = camera
            mesh = bpy.data.meshes.new("Bake UV Domain")
            mesh.from_pydata([(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)], [], [(0, 1, 2, 3)])
            uv = mesh.uv_layers.new()
            for item, coord in zip(uv.data, ((0, 0), (1, 0), (1, 1), (0, 1))):
                item.uv = coord
            self.plane = bpy.data.objects.new("Bake UV Domain", mesh)
            stage.collection.objects.link(self.plane)
        return self.stage

    def render(self, world=None, material=None, tile_scale=None):
        stage = self.evaluation_scene()
        stage.world = world
        camera = stage.camera
        self.plane.hide_render = world is not None
        self.plane.data.materials.clear()
        if world:
            camera.data.type = "PANO"
            camera.data.panorama_type = "EQUIRECTANGULAR"
            camera.rotation_euler = (math.pi / 2, 0, -math.pi / 2)
            camera.location = (0, 0, 0)
            stage.render.resolution_x, stage.render.resolution_y = 2048, 1024
        else:
            camera.data.type = "ORTHO"
            period = 1 / tile_scale if tile_scale else 2
            center = period / 2 if tile_scale else 0
            self.plane.scale = (period / 2, period / 2, 1)
            self.plane.location = (center, center, 0)
            camera.data.ortho_scale = period
            camera.rotation_euler = (0, 0, 0)
            camera.location = (center, center, 1)
            self.plane.data.materials.append(material)
            stage.render.resolution_x = stage.render.resolution_y = 1024
        path = self.directory / "shader-evaluation.exr"
        stage.render.filepath = str(path)
        try:
            if "FINISHED" not in bpy.ops.render.render(scene=stage.name, write_still=True):
                raise RuntimeError("Blender cancelled shader evaluation.")
            image = bpy.data.images.load(str(path), check_existing=False)
            try:
                return pixels(image)
            finally:
                bpy.data.images.remove(image)
        finally:
            path.unlink(missing_ok=True)
            self.plane.data.materials.clear()
            for item in bpy.data.images:
                if item.source == "FILE" and item.has_data and not item.is_dirty:
                    item.buffers_free()

    def world(self):
        world = self.scene.world
        if not world:
            return
        tree = world.node_tree
        root = output(tree, "OUTPUT_WORLD") if tree else None
        surface = source(root.inputs["Surface"]) if root else None
        strength = 1.0
        if not tree:
            data = np.array([[(*world.color, 1)]], dtype=np.float32)
        elif not surface:
            return
        elif (surface.node.type == "BACKGROUND" and not surface.node.inputs["Strength"].is_linked
              and not surface.node.inputs["Color"].is_linked):
            strength = surface.node.inputs["Strength"].default_value
            data = np.array([[surface.node.inputs["Color"].default_value[:]]], dtype=np.float32)
        else:
            data = self.render(world=world)
            self.note("Evaluated Blender World as a 2048×1024 HDR panorama. Ray-dependent shaders use the camera view.")
        path = self.directory / "environment.hdr"
        h, w = data.shape[:2]
        np.maximum(data, 0, out=data)
        self.write_hdr(path, w, h, memoryview(data.ravel()))
        self.report["environment"] = dict(file=path.name, name=world.name, strength=strength,
                                          transform=[float(i % 5 == 0) for i in range(16)])

    def mesh_bake(self, material, mode):
        # UV bakes need the authored vertex attributes and object coordinates.
        # Avoid baking unrelated topology into the same UV atlas.
        if not self.uv_names or self.uv_names[0] is None:
            return None
        name = self.uv_names[0]
        if self.reference is None:
            self.reference = max((o for o in self.scene.objects if o.type == "MESH" and
                                   len(o.material_slots) == 1 and o.material_slots[0].material == self.mat.original and
                                   name in o.data.uv_layers and len(o.data.loops) <= 1500000),
                                 key=lambda o: len(o.data.loops), default=False)
        obj = self.reference
        if not obj:
            return None
        stage = self.evaluation_scene()
        self.plane.hide_render = True
        stage.world = None
        mesh = obj.data.copy()
        temp = bpy.data.objects.new("Bake Subject", mesh)
        target = bpy.data.images.new("Bake Result", 1024, 1024, float_buffer=True, alpha=True)
        try:
            target.colorspace_settings.name = "Non-Color"
            stage.collection.objects.link(temp)
            temp.matrix_world = obj.matrix_world
            mesh.materials.clear()
            mesh.materials.append(material)
            nodes = material.node_tree.nodes
            sink = nodes.new("ShaderNodeTexImage")
            sink.image = target
            nodes.active = sink
            layer = stage.view_layers[0]
            layer.update()
            layer.objects.active = temp
            temp.select_set(True, view_layer=layer)
            with bpy.context.temp_override(scene=stage, view_layer=layer, active_object=temp,
                                           object=temp, selected_objects=[temp], selected_editable_objects=[temp]):
                options = {"pass_filter": {"COLOR"}} if mode == "DIFFUSE" else {}
                status = bpy.ops.object.bake(type=mode, uv_layer=name, margin=8, use_clear=True,
                                             normal_space="TANGENT", **options)
            if "FINISHED" not in status:
                return None
            data = pixels(target)
            if not np.any(data[:, :, 3]):
                return None
            self.note(f"Baked '{self.mat.name}' on '{obj.name}' UVs at 1024². Shared instances use this reference mesh.")
            return data
        except RuntimeError as error:
            self.note(f"Reference mesh bake unavailable for '{self.mat.name}': {error}")
            return None
        finally:
            bpy.data.objects.remove(temp, do_unlink=True)
            bpy.data.meshes.remove(mesh)
            bpy.data.images.remove(target)
            for image in bpy.data.images:
                if image.source == "FILE" and image.has_data and not image.is_dirty:
                    image.buffers_free()

    def bake_group(self, result, surface):
        group = surface.node.node_tree
        terminal = output(group, "GROUP_OUTPUT") if group else None
        closure = source(terminal.inputs.get(surface.name)) if terminal else None
        if not closure or closure.node.type != "BSDF_PRINCIPLED":
            return False
        inputs = closure.node.inputs
        # A diffuse color pass excludes metals, transmission and emission.
        if any(inputs[k].is_linked or inputs[k].default_value for k in
               ("Metallic", "Transmission Weight")):
            return False
        emission = inputs["Emission Color"]
        if (emission.is_linked or any(emission.default_value[:3])) and (
                inputs["Emission Strength"].is_linked or inputs["Emission Strength"].default_value):
            return False
        if inputs["Alpha"].is_linked or inputs["Alpha"].default_value != 1:
            return False
        pbr = result["pbrMetallicRoughness"]
        copy = self.mat.original.copy()
        try:
            for mode, label in (("DIFFUSE", "Base"), ("ROUGHNESS", "MetalRough"), ("NORMAL", "Normal")):
                if mode == "NORMAL" and not inputs["Normal"].is_linked:
                    continue
                data = self.mesh_bake(copy, mode)
                if data is None:
                    if mode == "DIFFUSE":
                        return False
                    self.omitted_bindings.add("normal_texture" if mode == "NORMAL" else "metallic_roughness_texture")
                    self.note(f"Material '{self.mat.name}' could not bake {label}.")
                    continue
                if mode == "ROUGHNESS":
                    data[:, :, 0] = data[:, :, 2] = 1
                data[:, :, 3] = 1
                path = self.directory / f"map-{len(self.images)}.png"
                png(path, data, mode == "DIFFUSE")
                view = dict(index=self.store(path, label))
                if mode == "DIFFUSE":
                    pbr.update(baseColorFactor=[1, 1, 1, 1], baseColorTexture=view,
                               metallicFactor=0, roughnessFactor=inputs["Roughness"].default_value)
                elif mode == "ROUGHNESS":
                    pbr.update(roughnessFactor=1, metallicRoughnessTexture=view)
                else:
                    result["normalTexture"] = view
                del data
            return True
        finally:
            bpy.data.materials.remove(copy)

    def bake(self, socket, tile_scale=None, label=None):
        # Evaluate the selected input in Blender without editing the source graph.
        copy = self.mat.original.copy()
        try:
            tree = copy.node_tree
            terminal = output(tree, "OUTPUT_MATERIAL")
            if socket.is_output:
                original = next(out for out in tree.nodes[socket.node.name].outputs if out.identifier == socket.identifier)
            else:
                original = tree.nodes.new("ShaderNodeRGB").outputs[0]
                original.default_value = socket.default_value
            mixed = self.mix and label in ("Base", "Emission")
            if not mixed or label != "Emission":
                if mixed:
                    # Black emission on the second branch attenuates the base.
                    blend = tree.nodes.new("ShaderNodeMixRGB")
                    tree.links.new(source(tree.nodes[self.mix.name].inputs[0]), blend.inputs[0])
                    tree.links.new(original, blend.inputs[1])
                    blend.inputs[2].default_value = (0, 0, 0, 1)
                    original = blend.outputs[0]
                emission = tree.nodes.new("ShaderNodeEmission")
                tree.links.new(original, emission.inputs["Color"])
                tree.links.new(emission.outputs[0], terminal.inputs["Surface"])
            if tile_scale:
                self.note("World-space box textures use projected face coordinates. Layer masks and blended edges are approximated.")
            elif mixed or any(n.type in {"GROUP", "ATTRIBUTE", "VERTEX_COLOR"} for n in upstream(socket)):
                data = self.mesh_bake(copy, "EMIT")
                if data is not None:
                    return data
            self.note(f"Baked '{self.mat.name}' in UV space at 1024². Geometry, view and instance inputs use a reference plane.")
            return self.render(material=copy, tile_scale=tile_scale)
        finally:
            bpy.data.materials.remove(copy)

    def store(self, path, label, sampler=None):
        texture = dict(source=len(self.images))
        if sampler is not None:
            texture["sampler"] = sampler
        self.images.append(dict(name=f"{self.mat.name} {label}", uri=path.name))
        self.textures.append(texture)
        return len(self.textures) - 1

    def direct(self, socket):
        if not socket or socket.node.type != "TEX_IMAGE" or not socket.node.image:
            return None
        node = socket.node
        if node.projection != "FLAT":
            return None
        vector = source(node.inputs["Vector"])
        transform = {}
        if vector and vector.node.type == "MAPPING":
            mapping = vector.node
            if mapping.vector_type != "POINT" or any(mapping.inputs[i].is_linked for i in (1, 2, 3)):
                return None
            x, y, _ = mapping.inputs[1].default_value
            rx, ry, angle = mapping.inputs[2].default_value
            sx, sy, _ = mapping.inputs[3].default_value
            if rx or ry:
                return None
            if x or y or angle or sx != 1 or sy != 1:
                transform = {"KHR_texture_transform": dict(scale=[sx, sy], rotation=-angle,
                             offset=[x - sy * math.sin(angle), 1 - y - sy * math.cos(angle)])}
            vector = source(mapping.inputs[0])
        info = {}
        if vector and vector.node.type == "ATTRIBUTE" and vector.name == "Vector":
            name = vector.node.attribute_name
            if name not in self.uv_names[:2] or vector.node.attribute_type != "GEOMETRY":
                return None
            info["texCoord"] = self.uv_names.index(name)
        elif vector and vector.node.type == "UVMAP":
            name = vector.node.uv_map
            if name:
                if name not in self.uv_names[:2]:
                    return None
                info["texCoord"] = self.uv_names.index(name)
        elif vector and (vector.node.type != "TEX_COORD" or vector.name != "UV"):
            return None
        if transform:
            info["extensions"] = transform
        wrap = {"REPEAT": 10497, "MIRROR": 33648}.get(node.extension, 33071)
        sampler = dict(wrapS=wrap, wrapT=wrap)
        if node.interpolation == "Closest":
            sampler.update(magFilter=9728, minFilter=9984)
        if sampler not in self.samplers:
            self.samplers.append(sampler)
        return node.image, info, self.samplers.index(sampler)

    def data(self, socket):
        direct = self.direct(socket)
        if not direct:
            return self.bake(socket)
        image = direct[0]
        if math.prod(image.size) > 2048 * 2048:
            raise ValueError("Oversized image requires bounded UV evaluation.")
        try:
            data = pixels(image)
        finally:
            if image.source == "FILE" and not image.is_dirty:
                image.buffers_free()
        if socket.name == "Alpha":
            data[:, :, :3] = data[:, :, 3:4]
        return data

    def texture(self, label, channels, srgb=False):
        if not any(channels):
            return None
        views = [self.direct(s) for s in channels if s]
        view = views[0]
        shared = view and all(v and v[1:] == view[1:] for v in views)
        if self.mix and label in ("Base", "Emission"):
            shared = False
        info, sampler = view[1:] if shared else ({}, None)
        key = (label, tuple((s.node.image.as_pointer(), s.name) if self.direct(s) else
                            s.as_pointer() if s else None for s in channels), shared, sampler)
        if key in self.cache:
            return dict(index=self.cache[key], **info)
        path = self.directory / f"map-{len(self.images)}.png"
        first = channels[0]
        # Preserve source bytes when the native channel layout matches.
        raw = shared and first and first.name == "Color" and (
            label == "Normal" or label == "Emission" or (label == "Base" and
            (not channels[1] or (channels[1].node == first.node and channels[1].name == "Alpha"))))
        copied = False
        if raw:
            image = view[0]
            filename = Path(bpy.path.abspath(image.filepath, library=image.library))
            if image.packed_file and (not srgb or image.colorspace_settings.name == "sRGB"):
                # File names can be stale or have a different suffix after packing.
                encoded = image.packed_file.data
                if encoded.startswith((b"\x89PNG\r\n\x1a\n", b"\xff\xd8\xff")):
                    path = path.with_suffix(".png" if encoded[0] == 137 else ".jpg")
                    path.write_bytes(encoded)
                    copied = True
                del encoded
            if (not image.packed_file and filename.suffix.lower() in (".png", ".jpg", ".jpeg")
                    and filename.is_file() and (not srgb or image.colorspace_settings.name == "sRGB")):
                path = path.with_suffix(filename.suffix.lower())
                shutil.copyfile(filename, path)
                copied = True
        if not copied:
            # Blender exposes Image.pixels as one whole float array. Evaluate
            # larger inputs on the reference plane instead of duplicating them.
            for v in views:
                if v and math.prod(v[0].size) > 2048 * 2048:
                    shared, info, sampler = False, {}, None
                    if v[0].source == "FILE" and not v[0].is_dirty:
                        v[0].buffers_free()
                    self.note(f"Material '{self.mat.name}' uses oversized packed inputs. Evaluated {label} at 1024².")
                    break
            tile = self.box_scale if not shared and self.box_scale and any(map(uses_box, channels)) else None
            arrays = [(self.data(s) if shared else self.bake(s, tile, label if i == 0 else None)) if s else None
                      for i, s in enumerate(channels)]
            if tile:
                info = {"texCoord": self.uv_names.index(None)}
            width = max(v.shape[1] for v in arrays if v is not None)
            height = max(v.shape[0] for v in arrays if v is not None)
            rgba = np.ones((height, width, 4), dtype=np.float32)
            for i, data in enumerate(arrays):
                if data is None:
                    continue
                data = resize(data, width, height)
                if label == "MetalRough":
                    rgba[:, :, i + 1] = data[:, :, 0]
                elif i == 1:
                    rgba[:, :, 3] = data[:, :, 0]
                else:
                    rgba[:, :, :3] = data[:, :, :3]
            if label == "Emission" and self.mix:
                self.emission_scale = max(1, float(rgba[:, :, :3].max()))
                rgba[:, :, :3] /= self.emission_scale
            png(path, rgba, srgb)
        index = self.store(path, label, sampler)
        if shared:
            self.cache[key] = index
        return dict(index=index, **info)

    def binding(self, socket):
        link = source(socket)
        if not link:
            if self.mix and self.uv_names and socket.name in ("Base Color", "Emission Color"):
                return socket
            return None
        if not self.uv_names:
            self.omitted_bindings.add("*")
            self.note(f"Material '{self.mat.name}' has linked inputs on a mesh without UVs. Imported its constant values.")
            return None
        if link.node.type == "TEX_IMAGE" and not link.node.image:
            return None
        return link

    def emission(self, result, color, strength):
        image = self.binding(color)
        if image:
            result["emissiveTexture"] = self.texture("Emission", (image,), True)
        rgb = [1, 1, 1] if image else list(color.default_value[:3])
        scale = max(1, *rgb)
        if self.mix and image:
            strength = self.emission_scale
        result["emissiveFactor"] = [v / scale for v in rgb]
        result.setdefault("extensions", {})["KHR_materials_emissive_strength"] = dict(emissiveStrength=scale * strength)

    def normal_texture(self, normal):
        # Blender chooses the tangent frame on the Normal Map node. Its image
        # vector only chooses where to read. A native binding uses one chart
        # for both, so a rotated or reflected lookup can change the frame.
        node = normal.node
        if node.type == "NORMAL_MAP" and node.space == "TANGENT":
            image = self.binding(node.inputs["Color"])
            direct = self.direct(image)
            strength = node.inputs["Strength"]
            # Cycles blends directions at fractional strength. Native scale
            # multiplies tangent XY, which generally gives a different tilt.
            if direct and not strength.is_linked and strength.default_value == 1 and image.name == "Color":
                source_image, info, _ = direct
                chart = self.uv_names[info.get("texCoord", 0)]
                frame = node.uv_map or self.uv_names[0]
                transform = info.get("extensions", {}).get("KHR_texture_transform", {})
                if (frame == chart and source_image.colorspace_settings.is_data
                        and not transform.get("rotation") and min(transform.get("scale", (1, 1))) > 0):
                    return self.texture("Normal", (image,))

        # Bake the evaluated normal, including its original frame and strength,
        # into the reference mesh's active UV frame. The stream decoder
        # converts +V once for both direct images and tangent-space bakes.
        copy = self.mat.original.copy()
        try:
            data = self.mesh_bake(copy, "NORMAL")
            if data is None:
                self.omitted_bindings.add("normal_texture")
                self.note(f"Material '{self.mat.name}' needs a reference mesh normal bake. Omitted its normal map.")
                return None
            path = self.directory / f"map-{len(self.images)}.png"
            png(path, data, False)
            # A new frame bake must not overwrite an image previously shared
            # by several materials on reimport.
            tangent = node.type == "NORMAL_MAP" and node.space == "TANGENT"
            return dict(index=self.store(path, "Normal Bake" if tangent else "Normal"))
        finally:
            bpy.data.materials.remove(copy)

    def material(self, mat, uv_names=()):
        self.mat, self.uv_names = mat, uv_names
        self.omitted_bindings = set()
        self.mix = self.reference = None
        self.box_scale = box_scale(mat) if None in uv_names else None
        pbr = dict(baseColorFactor=list(mat.diffuse_color), roughnessFactor=mat.roughness, metallicFactor=mat.metallic)
        result = dict(name=mat.name, doubleSided=not mat.use_backface_culling, pbrMetallicRoughness=pbr)
        tree = mat.node_tree
        terminal = output(tree, "OUTPUT_MATERIAL") if tree else None
        if not terminal:
            return result
        surface = source(terminal.inputs["Surface"])
        bsdf = surface.node if surface else None
        alpha = None
        opacity = None
        visited = set()
        while bsdf and bsdf.type == "MIX_SHADER" and bsdf not in visited:
            visited.add(bsdf)
            left, right = source(bsdf.inputs[1]), source(bsdf.inputs[2])
            factor = source(bsdf.inputs[0])
            if factor and factor.node.type == "LIGHT_PATH" and factor.name.startswith("Is "):
                # Native surface materials do not switch BSDFs by ray category.
                branch = right if factor.name == "Is Camera Ray" else left
                self.note(f"Material '{mat.name}' uses ray-dependent closures. Selected its camera branch.")
                bsdf = branch.node if branch else None
            elif (left and right and factor and left.node.type == "BSDF_PRINCIPLED" and right.node.type == "EMISSION"
                  and not right.node.inputs["Strength"].is_linked and right.node.inputs["Strength"].default_value == 0):
                self.mix = bsdf
                bsdf = left.node
            elif left and left.node.type == "BSDF_TRANSPARENT" and right:
                alpha = self.binding(bsdf.inputs[0])
                opacity = bsdf.inputs[0].default_value if not factor else 1
                bsdf = right.node
            else:
                break
        if not bsdf or bsdf.type == "BSDF_TRANSPARENT":
            # Never turn a volume boundary or a camera-invisible light blocker
            # into an opaque box around the imported scene.
            result.update(alphaMode="MASK", alphaCutoff=.5)
            pbr["baseColorFactor"] = [1, 1, 1, 0]
            if terminal.inputs["Volume"].is_linked:
                from blender_volume import sample_volume
                field = sample_volume(mat, self.scene, self.directory, self.report)
                if field:
                    result["tajsVolume"] = field
                else:
                    self.note(f"Volume-only material '{mat.name}' has a transparent boundary. Volume scattering was omitted.")
            return result
        if bsdf.type == "GROUP" and bsdf.inputs.get("Diffuse"):
            # Common foliage groups wrap a Principled shader and expose its
            # textures plus additional variation and translucency parameters.
            inputs = bsdf.inputs
            def channel(name):
                return self.binding(inputs[name]) if name in inputs else None
            color, alpha = channel("Diffuse"), channel("Alpha")
            rough, metal = channel("Rough"), channel("Metallic")
            if color or alpha:
                pbr["baseColorTexture"] = self.texture("Base", (color, alpha), True)
                pbr["baseColorFactor"] = [1, 1, 1, 1]
            if alpha:
                result["alphaMode"] = "BLEND"
            if rough or metal:
                pbr["metallicRoughnessTexture"] = self.texture("MetalRough", (rough, metal))
                if rough:
                    pbr["roughnessFactor"] = 1
                if metal:
                    pbr["metallicFactor"] = 1
            normal = channel("Normal")
            if normal and normal.node.type == "TEX_IMAGE":
                result["normalTexture"] = self.texture("Normal", (normal,))
            self.note(f"Material '{mat.name}' uses a shader group. Translated exposed PBR inputs and omitted internal closure effects.")
            return result
        if bsdf.type == "GROUP" and bsdf == surface.node and self.bake_group(result, surface):
            return result
        if bsdf.type == "BSDF_GLOSSY" and not bsdf.inputs["Color"].is_linked:
            pbr.update(baseColorFactor=list(bsdf.inputs["Color"].default_value[:3]) +
                       [opacity if opacity is not None else 1], metallicFactor=1,
                       roughnessFactor=bsdf.inputs["Roughness"].default_value)
            if alpha:
                pbr["baseColorTexture"] = self.texture("Base", (None, alpha), True)
            if alpha or pbr["baseColorFactor"][3] < 1:
                result["alphaMode"] = "BLEND"
            return result
        if bsdf.type in {"ADD_SHADER", "MIX_SHADER"}:
            branches = [source(i) for i in bsdf.inputs if i.type == "SHADER"]
            if {s.node.type for s in branches if s} == {"BSDF_PRINCIPLED", "BSDF_TRANSLUCENT"}:
                bsdf = next(s.node for s in branches if s.node.type == "BSDF_PRINCIPLED")
                result["doubleSided"] = True
                self.note(f"Material '{mat.name}' uses translucent foliage. Preserved the two-sided surface without backlighting.")
        if bsdf and bsdf.type == "EMISSION":
            pbr.update(baseColorFactor=[0, 0, 0, 1], metallicFactor=0, roughnessFactor=1)
            self.emission(result, bsdf.inputs["Color"], bsdf.inputs["Strength"].default_value)
            return result
        if not bsdf or bsdf.type != "BSDF_PRINCIPLED":
            self.note(f"Material '{mat.name}' uses a custom closure. Approximated by the first Principled shader or viewport color.")
            bsdf = next((node for node in tree.nodes if node.type == "BSDF_PRINCIPLED"), None)
            if not bsdf:
                return result
        inputs = bsdf.inputs
        color = self.binding(inputs["Base Color"])
        alpha = alpha or self.binding(inputs["Alpha"])
        rough = self.binding(inputs["Roughness"])
        metal = self.binding(inputs["Metallic"])
        pbr["baseColorFactor"] = ([1, 1, 1] if color else list(inputs["Base Color"].default_value[:3])) + [
            1 if alpha else opacity if opacity is not None else inputs["Alpha"].default_value]
        pbr["roughnessFactor"] = 1 if rough else inputs["Roughness"].default_value
        pbr["metallicFactor"] = 1 if metal else inputs["Metallic"].default_value
        if alpha or pbr["baseColorFactor"][3] < 1:
            result["alphaMode"] = "BLEND"
        if color or alpha:
            pbr["baseColorTexture"] = self.texture("Base", (color, alpha), True)
        if rough or metal:
            pbr["metallicRoughnessTexture"] = self.texture("MetalRough", (rough, metal))
        normal = self.binding(inputs["Normal"])
        if normal:
            view = self.normal_texture(normal)
            if view:
                result["normalTexture"] = view
        ext = {}
        for name, key, field, default in (("IOR", "ior", "ior", 1.5), ("Transmission Weight", "transmission", "transmissionFactor", 0),
                                         ("Coat Weight", "clearcoat", "clearcoatFactor", 0)):
            amount = inputs[name].default_value
            if amount != default:
                ext["KHR_materials_" + key] = {field: amount}
        if ext:
            result["extensions"] = ext
        strength = inputs["Emission Strength"].default_value
        if strength and (inputs["Emission Color"].is_linked or any(inputs["Emission Color"].default_value[:3])):
            self.emission(result, inputs["Emission Color"], strength)
        return result
