"""Import-time Blender evaluator. Never writes the source .blend or user settings.

The engine invokes this script with --factory-startup --disable-autoexec. It
writes temporary geometry streams and a dependency manifest; native assets are the durable
result. Geometry comes from the saved frame. A bounded scene range can
add one sampled object-transform clip to that snapshot.
"""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
import math
import os
from pathlib import Path
import sys
import traceback

import bpy
from mathutils import Matrix

sys.path.insert(0, str(Path(__file__).resolve().parent))
from blender_shading import Shading
from blender_stream import SceneStream, converted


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
        # Use identical absolute image lookups for initial and managed reads.
        if not manifest and actual.is_file():
            path = plain_path(actual.resolve())
            image.filepath = path
            image.reload()
        if not add(path, "image", key):
            missing.add(image)
    # Fonts and simulation caches affect evaluated geometry. Include them in the
    # source fingerprint even though they are absent from the scene index.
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
        # Inspect all users before disconnecting nodes in shared shader groups.
        affected, omitted = [], set()
        for material in bpy.data.materials:
            pending = [material.node_tree] if material.use_nodes and material.node_tree else []
            visited = set()
            while pending:
                tree = pending.pop()
                if tree in visited:
                    continue
                visited.add(tree)
                for node in tree.nodes:
                    if getattr(node, "image", None) in missing:
                        omitted.add(node)
                        affected.append(material.name_full)
                    if getattr(node, "node_tree", None):
                        pending.append(node.node_tree)
        report["incomplete_materials"] = sorted(set(affected))
        for node in omitted:
            node.image = None
        unique_diagnostic(report, "Missing Blender images were omitted under the selected recovery policy; repair their native material bindings.")
    report["dependencies"] = dependencies
    return not missing or args.allow_missing_textures


def audit_materials(report):
    if bpy.data.armatures or bpy.data.shape_keys:
        unique_diagnostic(report, "Blender skinning and shape keys use saved-frame geometry. Bone poses and animated vertex deformation are not imported.")
    if any(getattr(data, "animation_data", None) for group in (bpy.data.materials, bpy.data.cameras, bpy.data.lights, bpy.data.worlds)
           for data in group):
        unique_diagnostic(report, "Animated material, camera, light and environment parameters use saved-frame values.")


def bake_transforms(scene, stream, copies, report):
    """Sample evaluated parent-relative transforms, including constraints and NLA."""
    # Ordinary children inherit parent motion through the exported hierarchy.
    # Special parenting (bones, vertices, curve paths) can change local transforms too.
    samples = {
        obj: [] for obj in copies
        if obj.animation_data or obj.constraints or obj.rigid_body
        or (obj.parent and (obj.parent_type != "OBJECT" or obj.parent.type == "CURVE" or obj.parent not in copies))
    }
    if not samples:
        return
    start, end = scene.frame_start, scene.frame_end
    count = end - start + 1
    if not 2 <= count <= 4096 or count * len(samples) > 65536:
        unique_diagnostic(report, "Using saved-frame transforms. Blender clips require 2–4,096 frames and at most 65,536 candidate transform samples.")
        return
    if any(obj.modifiers for obj in copies):
        unique_diagnostic(report, "Modifier geometry is baked at the saved frame. Animated modifier output is not sampled.")
    if any(obj.instance_type != "NONE" for obj in copies):
        unique_diagnostic(report, "Generated instances retain their saved-frame transforms.")
    required = set(samples) | {obj.parent for obj in samples if obj.parent in copies}
    saved = scene.frame_current
    try:
        for frame in range(start, end + 1):
            scene.frame_set(frame)
            graph = bpy.context.evaluated_depsgraph_get()
            transforms = {obj: converted(obj, obj.evaluated_get(graph).matrix_world) for obj in required}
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
    tracks = []
    for obj, poses in samples.items():
        if not any(abs(a - b) > 1e-6 for pose in poses[1:] for initial, current in zip(poses[0], pose)
                   for a, b in zip(initial, current)):
            continue
        index = copies[obj]
        if "matrix" not in stream.objects[index]:
            tracks.append((index, poses))
    if tracks:
        fps = scene.render.fps / scene.render.fps_base
        stream.animate(scene, tracks, fps)
        report["clip"] = {"start": start, "end": end, "objects": len(tracks), "fps": fps}
        unique_diagnostic(report, f"Sampled {len(tracks)} Blender object transforms at frames {start}–{end}. Other properties use the saved frame.")


def write_hdr(path, width, height, pixels):
    with path.open("wb") as file:
        file.write(f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode("ascii"))
        # Blender's Image.pixels is bottom-up; the native payload is top-down.
        for y in reversed(range(height)):
            row = []
            for x in range(width):
                # Blender uses u=.5-atan2(Y,X)/(2*pi), with Z up. The stream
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
        scene = bpy.context.scene
        report.update(scene=scene.name, frame=scene.frame_current)
        stream = SceneStream(args.output, report)
        try:
            def library_name(obj):
                return Path(library_original(obj.library, args, manifest)).stem + " / " if obj.library else ""

            ids = stream.collect(scene, library_name)
            report["stage"] = "object transform animation"
            bake_transforms(scene, stream, ids, report)
            stream.finish(Shading(scene, args.output, report, write_hdr))
        finally:
            stream.close()
        report["manifest"] = {"format": "tajs.blend.source", "version": 1, "bridge_version": 2,
                              "blender_version": bpy.app.version_string,
                              "original_source": manifest.get("original_source", plain_path(args.source.resolve())),
                              "dependencies": [{key: value for key, value in item.items() if key != "source"}
                                               for item in report["dependencies"]]}
        report["success"] = True
        return 0
    except Exception as error:
        detail = str(error).strip().splitlines()
        reason = " ".join(detail[-2:]) if detail else "No additional detail"
        report["error"] = f"{report.get('stage', 'source evaluation')} — {type(error).__name__}: {reason}"
        report["traceback"] = traceback.format_exc()
        return 1
    finally:
        args.report.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
