"""Import-time Blender evaluator. Never writes the source .blend or user settings.

The engine invokes this script with --factory-startup --disable-autoexec. It
exports a temporary GLB and a dependency manifest; native assets are the durable
result. Geometry comes from the saved frame. A bounded scene range can
add one sampled object-transform clip to that snapshot.
"""
from __future__ import annotations

import argparse
from array import array
from collections import Counter
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import sys
import traceback

import bpy
from mathutils import Matrix


def filesystem_path(path):
    """Blender's host executable need not opt into Windows long-path support."""
    value = os.path.abspath(str(path))
    if os.name == "nt" and not value.startswith("\\\\?\\"):
        value = "\\\\?\\UNC\\" + value[2:] if value.startswith("\\\\") else "\\\\?\\" + value
    return Path(value)


def plain_path(path):
    value = str(path)
    if value[:8].upper() == "\\\\?\\UNC\\":
        return "\\\\" + value[8:]
    return value[4:] if value.startswith("\\\\?\\") else value


def arguments():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--allow-missing-textures", action="store_true")
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    for name in ("source", "output", "report", "manifest"):
        if getattr(args, name) is not None:
            setattr(args, name, filesystem_path(getattr(args, name)))
    return args


def canonical(path):
    return os.path.normcase(os.path.abspath(plain_path(path)))


def unique_diagnostic(report, message):
    if message not in report["diagnostics"]:
        report["diagnostics"].append(message)


def read_manifest(args):
    if not args.manifest or not args.manifest.is_file():
        return {}
    data = json.loads(args.manifest.read_text(encoding="utf-8"))
    if data.get("format") != "tajs.blend.source" or data.get("version") != 1:
        raise ValueError("Unsupported TajsEngine Blender source manifest.")
    for item in data.get("dependencies", []):
        path = Path(item["snapshot"])
        if path.anchor or ".." in path.parts:
            raise ValueError("Blender source manifest dependency escapes its snapshot.")
    return data


def remap_libraries(args, manifest):
    """Relocate explicitly recorded libraries, including nested linked libraries."""
    entries = [item for item in manifest.get("dependencies", []) if item["kind"] == "library"]
    done = set()
    for _ in range(64):
        changed = False
        for library in list(bpy.data.libraries):
            if library.name in done:
                continue
            matches = [item for item in entries if item.get("library_name") == library.name]
            if len(matches) > 1:
                raise ValueError(f"Ambiguous managed Blender library name: {library.name}")
            if not matches:
                continue
            target = (args.source.parent / matches[0]["snapshot"]).resolve()
            if not target.is_file():
                raise FileNotFoundError(f"Managed Blender library is missing: {target}")
            name = library.name
            status = bpy.ops.wm.lib_relocate(library=name, filepath=str(target), directory=str(target.parent),
                                            filename=target.name, relative_path=False)
            if "FINISHED" not in status:
                raise RuntimeError(f"Could not relocate managed Blender library: {name}")
            done.add(name)
            changed = True
            break  # relocation can invalidate every Library RNA object
        if not changed:
            return
    raise ValueError("Blender linked library graph exceeds the import depth limit.")


def library_original(library, args, manifest):
    if library is None:
        return ""
    current = canonical(bpy.path.abspath(library.filepath, library=library.parent))
    for entry in manifest.get("dependencies", []):
        if entry["kind"] == "library" and (entry.get("library_name") == library.name or
                                               canonical(args.source.parent / entry["snapshot"]) == current):
            return entry["original"]
    return current


def block_key(block, args, manifest):
    return library_original(block.library, args, manifest) + "::" + block.name


def remap_images(args, manifest):
    entries = {entry.get("block_key"): entry for entry in manifest.get("dependencies", []) if entry["kind"] == "image"}
    for image in bpy.data.images:
        entry = entries.get(block_key(image, args, manifest))
        if not entry or image.packed_file or image.source in {"GENERATED", "VIEWER"}:
            continue
        target = (args.source.parent / entry["snapshot"]).resolve()
        if not target.is_file():
            raise FileNotFoundError(f"Managed Blender image is missing: {target}")
        image.filepath = str(target)
        image.reload()


def remap_evaluation_files(args, manifest):
    paths = {canonical(entry["original"]): args.source.parent / entry["snapshot"]
             for entry in manifest.get("dependencies", []) if entry["kind"] == "evaluation"}
    for collection in ("fonts", "sounds", "movieclips", "cache_files", "volumes"):
        for block in getattr(bpy.data, collection, ()):
            if not getattr(block, "filepath", ""):
                continue
            if block.filepath.startswith("//"):
                # Opening a managed copy changes Blender's current main/library
                # directories. Resolve authored relative locators in their
                # historical owner before matching the preserved manifest.
                owner = library_original(block.library, args, manifest) if block.library else manifest.get(
                    "original_source", plain_path(args.source))
                original = canonical(Path(owner).parent / block.filepath[2:])
            else:
                original = canonical(bpy.path.abspath(block.filepath, library=block.library))
            if original in paths:
                block.filepath = str(paths[original].resolve())


def collect_dependencies(args, manifest, report):
    previous = {entry.get("block_key", entry["original"]): entry for entry in manifest.get("dependencies", [])}
    dependencies = []

    def add(path, kind, key, **metadata):
        actual = filesystem_path(path).resolve()
        old = previous.get(key)
        original = old["original"] if old else canonical(actual)
        digest = hashlib.sha256(original.encode("utf-8")).hexdigest()[:24]
        snapshot = old["snapshot"] if old else f".tajs-blend-dependencies/{digest}/{actual.name}"
        entry = {"kind": kind, "original": original, "snapshot": snapshot, **metadata}
        if key:
            entry["block_key"] = key
        if not actual.is_file():
            if kind == "image":
                report["missing_images"].append(str(actual))
                return False
            raise FileNotFoundError(f"Blender {kind} dependency is missing: {actual}")
        dependencies.append({**entry, "source": plain_path(actual)})
        return True

    for library in bpy.data.libraries:
        if library.packed_file:
            continue
        key = library_original(library, args, manifest)
        previous_name = previous.get(key, {}).get("library_name", library.name)
        add(bpy.path.abspath(library.filepath, library=library.parent), "library", key, library_name=previous_name)
    missing = set()
    for image in bpy.data.images:
        if image.packed_file or image.source in {"GENERATED", "VIEWER"}:
            continue
        if image.source != "FILE":
            raise ValueError(f"Image '{image.name}' is {image.source}; bake its current frame/tile atlas to a file image before import.")
        if not image.filepath:
            continue
        key = block_key(image, args, manifest)
        path = bpy.path.abspath(image.filepath, library=image.library)
        actual = filesystem_path(path)
        if not actual.is_file() and actual.parent.name.casefold() == "textures":
            # Some distributed scenes flatten multiple resource folders into
            # one textures directory. Only repair the in-memory Blender copy.
            candidate = args.source.parent / "textures" / actual.name
            if candidate.is_file():
                path = plain_path(candidate)
                image.filepath = path
                image.reload()
                unique_diagnostic(report, f"Resolved missing Blender image '{plain_path(actual)}' from '{path}'.")
        # Blender's exporter groups images by their literal path. Resolve the
        # first import just like a managed reimport, including shared images.
        if not manifest and actual.is_file():
            path = plain_path(actual.resolve())
            image.filepath = path
            image.reload()
        if not add(path, "image", key):
            missing.add(image)
    # Fonts and simulation caches affect evaluated geometry. Include them in the
    # source fingerprint even though they are absent from the intermediate GLB.
    represented = {canonical(entry["source"]) for entry in dependencies}
    evaluation = {canonical(args.source.parent / entry["snapshot"]): entry
                  for entry in manifest.get("dependencies", []) if entry["kind"] == "evaluation"}
    # blend_paths also lists append provenance. Subtract only those occurrences
    # so a real dependency sharing a weak reference's path still gets checked.
    provenance = Counter(canonical(bpy.path.abspath(ref.filepath))
                         for block in bpy.data.user_map()
                         if (ref := getattr(block, "library_weak_reference", None)))
    represented.update(map(canonical, report["missing_images"]))
    for path in bpy.utils.blend_paths(absolute=True, packed=False, local=False):
        actual = filesystem_path(path)
        locator = canonical(actual)
        if provenance[locator]:
            provenance[locator] -= 1
            continue
        if locator in represented:
            continue
        if actual.is_file():
            previous_entry = evaluation.get(canonical(actual))
            key = previous_entry.get("block_key", previous_entry["original"]) if previous_entry else canonical(actual)
            add(actual, "evaluation", key)
        elif str(actual):
            raise FileNotFoundError(f"Blender evaluation dependency is missing: {actual}")
    if missing and args.allow_missing_textures:
        for material in bpy.data.materials:
            if material.use_nodes:
                for node in material.node_tree.nodes:
                    if getattr(node, "image", None) in missing:
                        node.image = None
        unique_diagnostic(report, "Missing Blender images were omitted under the selected recovery policy; repair their native material bindings.")
    report["dependencies"] = dependencies
    return not missing or args.allow_missing_textures


def audit_materials(report):
    supported = {"OUTPUT_MATERIAL", "BSDF_PRINCIPLED", "TEX_IMAGE", "NORMAL_MAP", "MAPPING", "TEX_COORD", "UV_MAP",
                 "RGB", "VALUE", "SEPRGB", "COMBRGB", "SEPARATE_COLOR", "COMBINE_COLOR", "MATH", "MIX_RGB",
                 "REROUTE", "FRAME", "GROUP", "VERTEX_COLOR", "ATTRIBUTE"}
    for material in bpy.data.materials:
        if not material.use_nodes:
            continue
        unsupported = sorted({node.type for node in material.node_tree.nodes if node.type not in supported})
        if unsupported:
            unique_diagnostic(report, f"Blender material '{material.name}' contains nodes outside the glTF material model ({', '.join(unsupported)}); native PBR uses the exporter's supported sockets. Bake procedural shading to image maps for matching appearance.")
    if bpy.data.armatures or bpy.data.shape_keys:
        unique_diagnostic(report, "Blender skinning and shape keys use saved-frame geometry. Bone poses and animated vertex deformation are not imported.")
    if any(getattr(data, "animation_data", None) for group in (bpy.data.materials, bpy.data.cameras, bpy.data.lights, bpy.data.worlds)
           for data in group):
        unique_diagnostic(report, "Animated material, camera, light and environment parameters use saved-frame values.")


def bake_transforms(scene, destination, copies, report):
    """Sample evaluated parent-relative transforms, including constraints and NLA."""
    if not any(obj.animation_data or obj.constraints or obj.rigid_body for obj in copies):
        return
    start, end = scene.frame_start, scene.frame_end
    count = end - start + 1
    if not 2 <= count <= 600 or count * len(copies) > 65536:
        unique_diagnostic(report, "Using saved-frame transforms. Blender clips require 2–600 frames and at most 65,536 object samples.")
        return
    if any(obj.modifiers for obj in copies):
        unique_diagnostic(report, "Modifier geometry is baked at the saved frame. Animated modifier output is not sampled.")
    if any(obj.instance_type != "NONE" for obj in copies):
        unique_diagnostic(report, "Generated instances retain their saved-frame transforms.")
    samples = {obj: [] for obj in copies}
    saved = scene.frame_current
    try:
        for frame in range(start, end + 1):
            scene.frame_set(frame)
            graph = bpy.context.evaluated_depsgraph_get()
            transforms = {obj: obj.evaluated_get(graph).matrix_world.copy() for obj in copies}
            for obj in list(samples):
                matrix = transforms[obj]
                try:
                    if obj.parent in transforms:
                        matrix = transforms[obj.parent].inverted() @ matrix
                    location, rotation, scale = matrix.decompose()
                    composed = Matrix.LocRotScale(location, rotation, scale)
                    if any(not math.isfinite(a) or not math.isclose(a, b, rel_tol=1e-5, abs_tol=1e-5)
                           for row, rebuilt in zip(matrix, composed) for a, b in zip(row, rebuilt)):
                        raise ValueError("shear")
                except ValueError:
                    unique_diagnostic(report, f"Object '{obj.name}' retains its saved transform. Frame {frame} has shear or a singular parent.")
                    del samples[obj]
                    continue
                poses = samples[obj]
                if poses and rotation.dot(poses[-1][1]) < 0:
                    rotation.negate()
                poses.append((location, rotation, scale))
    finally:
        scene.frame_set(saved)
    animated = 0
    for obj, poses in samples.items():
        if not any(abs(a - b) > 1e-6 for pose in poses[1:] for initial, current in zip(poses[0], pose)
                   for a, b in zip(initial, current)):
            continue
        copied = copies[obj]
        copied.rotation_mode = "QUATERNION"
        copied.matrix_parent_inverse = Matrix.Identity(4)
        for index, (location, rotation, scale) in enumerate(poses):
            copied.location, copied.rotation_quaternion, copied.scale = location, rotation, scale
            for prop in ("location", "rotation_quaternion", "scale"):
                if not copied.keyframe_insert(data_path=prop, frame=index):
                    raise ValueError(f"Unable to bake {obj.name} {prop} at frame {start + index}.")
        animated += 1
    if not animated:
        unique_diagnostic(report, "No changing object transforms in the Blender scene range. Other animation uses the saved frame.")
        return
    destination.frame_start, destination.frame_end = 0, count - 1
    # Export whole frame indices. glTF add-on versions differ in how they
    # apply fractional fps_base. Convert to seconds exactly once below.
    destination.render.fps = 1
    destination.render.fps_base = 1
    destination.frame_set(0)
    report["clip"] = {"start": start, "end": end, "objects": animated,
                      "fps": scene.render.fps / scene.render.fps_base}
    unique_diagnostic(report, f"Sampled {animated} Blender object transforms at frames {start}–{end}. Geometry, material, visibility, camera and light parameters use the saved frame.")


def evaluated_scene(args, manifest, report):
    source_scene = bpy.context.scene
    source_scene.frame_set(source_scene.frame_current)
    graph = bpy.context.evaluated_depsgraph_get()
    graph.update()
    destination = bpy.data.scenes.new("TajsEngine Import Evaluation")
    copies = {}
    mesh_cache = {}
    conversion_types = {"MESH", "CURVE", "SURFACE", "FONT", "META"}

    def geometry(original, evaluated):
        deforming = bool(original.modifiers) or bool(getattr(original.data, "shape_keys", None))
        key = original.as_pointer() if deforming else original.data.as_pointer()
        if key not in mesh_cache:
            mesh = bpy.data.meshes.new_from_object(evaluated, preserve_all_data_layers=True, depsgraph=graph)
            mesh.name = original.data.name if original.data else original.name + " Mesh"
            mesh["tajs_source_name"] = original.data.name + (" / " + original.name if deforming else "")
            mesh_cache[key] = mesh
        return mesh_cache[key]

    for original in source_scene.objects:
        evaluated = original.evaluated_get(graph)
        if original.type in conversion_types:
            data = geometry(original, evaluated)
            copied = bpy.data.objects.new(original.name, data)
        elif original.type in {"CAMERA", "LIGHT"}:
            if original.type == "LIGHT" and original.data.type == "AREA":
                unique_diagnostic(report, f"Blender area light '{original.name}' is not exported by glTF; recreate it as an emissive mesh in the source or native scene.")
                copied = bpy.data.objects.new(original.name, None)
            else:
                copied = bpy.data.objects.new(original.name, evaluated.data.copy())
        else:
            copied = bpy.data.objects.new(original.name, None)
            if original.type not in {"EMPTY", "ARMATURE"}:
                unique_diagnostic(report, f"Blender object '{original.name}' ({original.type}) retains its transform; its specialized data has no native import representation.")
        # Originals can be linked read-only IDs. Recover authoring names from
        # extras in the intermediate GLB instead of renaming the source IDs.
        library = Path(library_original(original.library, args, manifest)).stem if original.library else ""
        copied["tajs_source_name"] = (library + " / " if library else "") + original.name
        copied.matrix_world = evaluated.matrix_world.copy()
        copied["tajs_source_visible"] = not original.hide_render
        destination.collection.objects.link(copied)
        copies[original] = copied
    for original, copied in copies.items():
        if original.parent in copies:
            world = copied.matrix_world.copy()
            copied.parent = copies[original.parent]
            copied.matrix_world = world
    for instance in graph.object_instances:
        if not instance.is_instance or not instance.object or instance.object.type not in conversion_types:
            continue
        original = instance.object.original
        data = geometry(original, instance.object)
        instance_id = ".".join(str(value) for value in instance.persistent_id if value != 2147483647)
        name = original.name + " Instance " + instance_id
        copied = bpy.data.objects.new(name, data)
        copied["tajs_source_name"] = name
        copied.matrix_world = instance.matrix_world.copy()
        destination.collection.objects.link(copied)
        copied["tajs_source_visible"] = not original.hide_render
    if source_scene.camera in copies:
        destination.camera = copies[source_scene.camera]
    report["scene"] = source_scene.name
    report["frame"] = source_scene.frame_current
    bake_transforms(source_scene, destination, copies, report)
    return source_scene, destination


def clip_seconds(data, source, binary_offset, binary_size, clip):
    animations = data.get("animations", [])
    if len(animations) != 1 or not animations[0].get("channels") or not binary_size:
        raise ValueError("Blender exporter did not preserve the evaluated scene clip.")
    animation = animations[0]
    if any(channel["target"]["path"] not in {"translation", "rotation", "scale"} for channel in animation["channels"]):
        raise ValueError("Unexpected non-transform data in evaluated Blender animation.")
    grids = bytearray()
    for index in sorted({sampler["input"] for sampler in animation["samplers"]}):
        accessor = data["accessors"][index]
        view = data["bufferViews"][accessor["bufferView"]]
        if (accessor["type"] != "SCALAR" or accessor["componentType"] != 5126 or
                view.get("byteStride", 4) != 4 or view["buffer"] != 0):
            raise ValueError("Unexpected Blender animation time encoding.")
        offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        count = accessor["count"]
        if (count < 1 or count > clip["end"] - clip["start"] + 1 or offset < 0 or offset % 4 or
                offset + count * 4 > binary_size or accessor.get("byteOffset", 0) + count * 4 > view["byteLength"]):
            raise ValueError("Invalid Blender animation time range.")
        source.seek(binary_offset + offset)
        frames = struct.unpack(f"<{count}f", source.read(count * 4))
        if frames[0] != 0 or frames[-1] != clip["end"] - clip["start"]:
            raise ValueError("Blender exporter changed the evaluated clip range.")
        seconds = [frame / clip["fps"] for frame in frames]
        # A GLB exporter can share a byte range between accessors. Keep
        # original animation outputs untouched when replacing the time grid.
        accessor.update(bufferView=len(data["bufferViews"]), byteOffset=0, min=[seconds[0]], max=[seconds[-1]])
        data["bufferViews"].append({"buffer": 0, "byteOffset": binary_size + len(grids), "byteLength": len(seconds) * 4})
        grids.extend(struct.pack(f"<{len(seconds)}f", *seconds))
    data["buffers"][0]["byteLength"] = binary_size + len(grids)
    return grids


def stabilize_glb(path, report):
    """Remove temporary Blender copy suffixes and retain authored visibility."""
    temporary = path.with_suffix(".rewrite")
    try:
        with path.open("rb") as source, temporary.open("xb") as target:
            rewrite_glb(source, target, report)
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def rewrite_glb(source, target, report):
    magic, version, length, size, kind = struct.unpack("<5I", source.read(20))
    if magic != 0x46546C67 or version != 2 or length != os.fstat(source.fileno()).st_size:
        raise ValueError("Blender exporter produced an invalid GLB header.")
    if kind != 0x4E4F534A or size % 4 or size > min(length - 20, 256 << 20):
        raise ValueError("Invalid or oversized Blender GLB JSON chunk.")
    data = json.loads(source.read(size))
    binary_size = 0
    binary_offset = source.tell()
    has_binary = binary_offset != length
    if has_binary:
        binary_size, kind = struct.unpack("<II", source.read(8))
        binary_offset = source.tell()
        if kind != 0x004E4942 or binary_size % 4 or binary_offset + binary_size != length:
            raise ValueError("Invalid Blender GLB binary chunk.")
    grids = b""
    if "clip" in report:
        grids = clip_seconds(data, source, binary_offset, binary_size, report["clip"])
        data["animations"][0]["name"] = report["scene"]
    hidden = False
    for category in ("nodes", "meshes"):
        for item in data.get(category, []):
            extras = item.get("extras", {})
            if "tajs_source_name" in extras:
                item["name"] = extras.pop("tajs_source_name")
            if category == "nodes" and not extras.pop("tajs_source_visible", True):
                item.setdefault("extensions", {})["KHR_node_visibility"] = {"visible": False}
                hidden = True
    if hidden:
        data.setdefault("extensionsUsed", []).append("KHR_node_visibility")
    encoded = json.dumps(data, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    encoded += b" " * ((-len(encoded)) % 4)
    total = 20 + len(encoded) + (8 if has_binary else 0) + binary_size + len(grids)
    if total > 0xFFFFFFFF:
        raise ValueError("Evaluated Blender scene exceeds the GLB 32-bit file size limit.")
    target.write(struct.pack("<5I", magic, version, total, len(encoded), 0x4E4F534A))
    target.write(encoded)
    if has_binary:
        target.write(struct.pack("<II", binary_size + len(grids), 0x004E4942))
        source.seek(binary_offset)
        remaining = binary_size
        while remaining:
            block = source.read(min(remaining, 4 << 20))
            if not block:
                raise ValueError("Truncated Blender GLB binary chunk.")
            target.write(block)
            remaining -= len(block)
        target.write(grids)


def write_hdr(path, width, height, pixels):
    with path.open("wb") as file:
        file.write(f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii"))
        # Blender's Image.pixels is bottom-up; the native payload is top-down.
        for y in reversed(range(height)):
            row = []
            for x in range(width):
                # Blender uses u=.5-atan2(Y,X)/(2*pi), with Z up. The GLB
                # conversion maps Blender (X,Y,Z) to native (X,Z,Y). Native
                # environment u=.5+atan2(X,-Z)/(2*pi), hence u_blender=.25-u.
                sample_x = width * .25 - x - 1
                left = math.floor(sample_x)
                fraction = sample_x - left
                a = (y * width + left % width) * 4
                b = (y * width + (left + 1) % width) * 4
                rgb = [pixels[a + channel] * (1 - fraction) + pixels[b + channel] * fraction for channel in range(3)]
                if any(not math.isfinite(v) or v < 0 for v in rgb):
                    raise ValueError("Blender environment has non-finite or negative radiance.")
                maximum = max(rgb)
                if maximum < 1e-32:
                    row.append((0, 0, 0, 0))
                else:
                    fraction, exponent = math.frexp(maximum)
                    if exponent + 128 > 255:
                        raise ValueError("Blender environment exceeds RGBE radiance range.")
                    factor = fraction * 256 / maximum
                    row.append((*[min(255, int(v * factor)) for v in rgb], exponent + 128))
            if 8 <= width <= 32767:
                file.write(bytes((2, 2, width >> 8, width & 255)))
                for channel in range(4):
                    for start in range(0, width, 128):
                        values = row[start:start + 128]
                        file.write(bytes((len(values),)))
                        file.write(bytes(value[channel] for value in values))
            else:
                for value in row:
                    file.write(bytes(value))


def world_environment(scene, output, report):
    world = scene.world
    if not world or not world.use_nodes:
        return
    nodes = world.node_tree.nodes
    active_outputs = [node for node in nodes if node.type == "OUTPUT_WORLD" and node.is_active_output]
    if len(active_outputs) != 1 or not active_outputs[0].inputs["Surface"].is_linked:
        return
    background = active_outputs[0].inputs["Surface"].links[0].from_node
    if background.type != "BACKGROUND" or background.inputs["Strength"].is_linked:
        unique_diagnostic(report, "Blender World uses a shader graph outside the native environment model; no environment was imported.")
        return
    strength = float(background.inputs["Strength"].default_value)
    color = background.inputs["Color"]
    rotation = Matrix.Identity(4)
    if color.is_linked:
        node = color.links[0].from_node
        if node.type != "TEX_ENVIRONMENT" or not node.image or node.projection != "EQUIRECTANGULAR":
            unique_diagnostic(report, "Blender World color is not a direct equirectangular environment image; bake it before import.")
            return
        if node.inputs["Vector"].is_linked:
            unique_diagnostic(report, "Blender World vector mapping is not imported; rotate the native environment after import.")
        image = node.image
        width, height = image.size
        if not width or not height or width * height > 32 * 1024 * 1024:
            raise ValueError("Blender environment image is empty or exceeds 32 megapixels.")
        pixels = array("f", [0]) * (width * height * 4)
        image.pixels.foreach_get(pixels)
    else:
        width, height = 1, 1
        pixels = list(color.default_value)
    filename = output.with_name("environment.hdr")
    write_hdr(filename, width, height, pixels)
    report["environment"] = {"file": filename.name, "name": world.name, "strength": strength,
                             "transform": [float(value) for row in rotation for value in row]}


def main():
    args = arguments()
    report = {"version": 1, "diagnostics": [], "missing_images": [], "dependencies": []}
    try:
        manifest = read_manifest(args)
        # Blender can traverse above the drive root when resolving deeply relative paths under a Windows extended prefix.
        source_path = args.source.resolve()
        filename = plain_path(source_path)
        if os.name == "nt" and len(filename) >= 260:
            filename = str(source_path)
        bpy.ops.wm.open_mainfile(filepath=filename, load_ui=False, use_scripts=False)
        remap_libraries(args, manifest)
        remap_images(args, manifest)
        remap_evaluation_files(args, manifest)
        if not collect_dependencies(args, manifest, report):
            report["error"] = "Blender source has missing image dependencies."
            return 2
        audit_materials(report)
        source, evaluated = evaluated_scene(args, manifest, report)
        world_environment(source, args.output, report)
        bpy.context.window.scene = evaluated
        # The exporter appends POSIX separators internally, which Windows does
        # not normalize under an extended prefix. C++ supplies a private short
        # output path; retain extended spelling only for our filesystem IO.
        settings = dict(filepath=plain_path(args.output), export_format="GLB", check_existing=False,
                        use_active_scene=True, use_selection=False, export_apply=False,
                        export_animations=False, export_skins=False, export_morph=False,
                        export_cameras=True, export_lights=True, export_extras=True,
                        export_texcoords=True, export_normals=True, export_tangents=True,
                        export_materials="EXPORT", export_image_format="AUTO",
                        export_yup=True, export_import_convert_lighting_mode="SPEC")
        available = {prop.identifier for prop in bpy.ops.export_scene.gltf.get_rna_type().properties}
        required = {"export_format", "use_active_scene", "export_cameras", "export_lights", "export_extras"}
        if "clip" in report:
            required.update({"export_animations", "export_animation_mode", "export_frame_range", "export_force_sampling"})
            settings.update(export_animations=True, export_animation_mode="SCENE", export_anim_scene_split_object=False, export_frame_range=True,
                            export_force_sampling=True, export_frame_step=1, export_optimize_animation_size=True,
                            export_optimize_animation_keep_anim_object=False)
        if not required.issubset(available):
            raise RuntimeError("Installed Blender glTF exporter lacks required scene capabilities.")
        status = bpy.ops.export_scene.gltf(**{key: value for key, value in settings.items() if key in available})
        if "FINISHED" not in status or not args.output.is_file():
            raise RuntimeError("Blender glTF exporter did not produce a scene.")
        stabilize_glb(args.output, report)
        report["manifest"] = {"format": "tajs.blend.source", "version": 1, "bridge_version": 1,
                              "blender_version": bpy.app.version_string,
                              "original_source": manifest.get("original_source", plain_path(args.source.resolve())),
                              "dependencies": [{key: value for key, value in item.items() if key != "source"}
                                               for item in report["dependencies"]]}
        report["success"] = True
        unique_diagnostic(report, f"Blender scene '{report['scene']}' imported as evaluated native assets at frame {report['frame']}; saved native assets do not require Blender.")
        return 0
    except Exception as error:
        report["error"] = str(error)
        report["traceback"] = traceback.format_exc()
        return 1
    finally:
        args.report.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
