"""Read-only import triage. Matching source and placement counts do not certify rendered output."""
import argparse
from collections import Counter
import hashlib
import io
import json
import math
from pathlib import Path
import struct

import project_catalog


def affine(node, normalize=True):
    # glTF column-major storage gives native row-vector order before reflecting Z.
    if "matrix" in node:
        matrix = node["matrix"]
    else:
        x, y, z, w = node.get("rotation", (0, 0, 0, 1))
        k = 2 / (x*x + y*y + z*z + w*w) if normalize else 2
        sx, sy, sz = node.get("scale", (1, 1, 1))
        matrix = [
            sx*(1-k*(y*y+z*z)), sx*k*(x*y+w*z), sx*k*(x*z-w*y), 0,
            sy*k*(x*y-w*z), sy*(1-k*(x*x+z*z)), sy*k*(y*z+w*x), 0,
            sz*k*(x*z+w*y), sz*k*(y*z-w*x), sz*(1-k*(x*x+y*y)), 0,
            *node.get("translation", (0, 0, 0)), 1,
        ]
    signs = (1, 1, -1, 1)
    return [v * signs[i//4] * signs[i%4] for i, v in enumerate(matrix)]


def compose(local, parent):
    return [sum(local[r*4+k] * parent[k*4+c] for k in range(4)) for r in range(4) for c in range(4)]


def instance_transforms(gltf, attributes, stream):
    channels = {}
    for key in ("TRANSLATION", "ROTATION", "SCALE"):
        if key not in attributes:
            continue
        accessor = gltf["accessors"][attributes[key]]
        view = gltf["bufferViews"][accessor["bufferView"]]
        fmt = struct.Struct("<4f" if key == "ROTATION" else "<3f")
        if (view["buffer"] != 0 or accessor["componentType"] != 5126 or "sparse" in accessor
                or accessor["type"] != ("VEC4" if key == "ROTATION" else "VEC3")):
            raise ValueError("Only dense embedded float instance transforms are supported")
        offset = accessor.get("byteOffset", 0)
        stride = view.get("byteStride", fmt.size)
        values = []
        for i in range(accessor["count"]):
            address = offset + i * stride
            if address < 0 or address + fmt.size > view["byteLength"]:
                raise ValueError("Out-of-range instance transform")
            stream.seek(view.get("byteOffset", 0) + address)
            values.append(fmt.unpack(stream.read(fmt.size)))
        channels[key.lower()] = values
    count = gltf["accessors"][next(iter(attributes.values()))]["count"]
    for i in range(count):
        yield affine({key: values[i] for key, values in channels.items()})


def compare_transforms(gltf, entities, stream, normalize=True, bindings=None):
    # Match the importer's depth-first expansion, checking parent links, names
    # and mesh presence before treating an ordinal as correspondence.
    identity = affine({})
    entries = [(None, identity, None, None)]
    pending = [(index, 0) for index in reversed(gltf["scenes"][gltf.get("scene", 0)].get("nodes", []))]
    while pending:
        index, parent = pending.pop()
        node = gltf["nodes"][index]
        current = len(entries)
        instancing = node.get("extensions", {}).get("EXT_mesh_gpu_instancing")
        entries.append((parent, affine(node, normalize), None if instancing else node.get("mesh"), node.get("name")))
        if instancing:
            for local in instance_transforms(gltf, instancing["attributes"], stream):
                entries.append((current, local, node["mesh"], None))
        pending.extend((child, current) for child in reversed(node.get("children", [])))
    if len(entries) != len(entities):
        return {"hierarchy_error": "node count mismatch"}
    source_world, native_world = [], {}
    differences = []
    maxima = dict(local_basis=0., local_translation=0., world_basis=0., world_translation=0.)
    for i, ((parent, local, mesh, name), entity) in enumerate(zip(entries, entities, strict=True)):
        parent_id = entity.get("parent")
        if (parent_id != (entities[parent]["id"] if parent is not None else None)
                or (mesh is not None) != ("static_mesh" in entity.get("components", {}))
                or (name and name.replace(":", "_") != entity["name"])):
            return {"hierarchy_error": f"unexpected node correspondence at {i}"}
        if mesh is not None and bindings is not None:
            bindings.append((mesh, entity))
        basis = entity.get("basis", [[1, 0, 0], [0, 1, 0], [0, 0, 1]])
        native = [v for axis in basis for v in (*axis, 0)] + [*entity["position"], 1]
        source_world.append(compose(local, source_world[parent] if parent is not None else identity))
        world = compose(native, native_world[parent_id] if parent_id is not None else identity)
        native_world[entity["id"]] = world
        for space, expected, actual in (("local", local, native), ("world", source_world[i], world)):
            for part, start, end in (("basis", 0, 12), ("translation", 12, 15)):
                key = f"{space}_{part}"
                errors = [abs(expected[j] - actual[j]) for j in range(start, end)]
                error = max(errors)
                if not all(map(math.isfinite, errors)):
                    raise ValueError("Nonfinite transform")
                maxima[key] = max(maxima[key], error)
                if any(abs(expected[j] - actual[j]) > 1e-5 * max(1, abs(expected[j])) for j in range(start, end)):
                    differences.append(dict(entity=entity["name"], id=entity["id"], field=key, error=error))
    return dict(transforms_checked=len(entries), transform_differences=differences, max_abs_error=maxima)



def source_keys(objects):
    names = [obj.get("name", "") for obj in objects]
    counts = Counter(names)
    return ["name:" + name if name and counts[name] == 1 and all(ord(c) >= 32 for c in name)
            else f"index:{i}" for i, name in enumerate(names)]


def compare_bindings(gltf, placements, assets, group):
    # Check default bindings only. A matching provenance key does not establish
    # that the referenced material parameters or geometry are correct.
    mesh_keys = source_keys(gltf.get("meshes", []))
    materials = source_keys(gltf.get("materials", []))
    differences = []
    checked = 0
    for index, entity in placements:
        component = entity["components"]["static_mesh"]
        key = "mesh:" + mesh_keys[index]
        mesh = assets.get(component["mesh"])
        if not mesh or mesh[:2] != (group, key) or set(component) != {"mesh"}:
            differences.append(dict(entity=entity["id"], expected=key, reason="mesh mismatch or overrides"))
            continue
        sections, slots = mesh[2:]
        primitives = gltf["meshes"][index]["primitives"]
        if len(sections) != len(primitives) or len({slot["id"] for slot in slots}) != len(slots):
            differences.append(dict(entity=entity["id"], reason="section count or ambiguous slots"))
            continue
        by_id = {slot["id"]: slot for slot in slots}
        for ordinal, (primitive, section) in enumerate(zip(primitives, sections, strict=True)):
            expected = materials[primitive["material"]] if "material" in primitive else "default"
            slot = by_id.get(section["slot"], {})
            target = assets.get(slot.get("material"))
            checked += 1
            variants = primitive.get("extensions", {}).get("KHR_materials_variants", {})
            slot_key = f"{expected}/primitive:{ordinal}" if variants.get("mappings") else expected
            if slot.get("source_key") != slot_key or target != (group, "material:" + expected):
                differences.append(dict(entity=entity["id"], section=ordinal, expected=expected,
                                        slot=slot.get("source_key"), target=target[1] if target else None))
    return dict(default_bindings_checked=checked, binding_differences=differences)


def material_factors(source):
    """Expected glTF core factors, including defaults for the implicit material."""
    pbr = source.get("pbrMetallicRoughness", {})
    color = pbr.get("baseColorFactor", [1, 1, 1, 1])
    extensions = source.get("extensions", {})
    mode = source.get("alphaMode", "OPAQUE")
    power = extensions.get("KHR_materials_emissive_strength", {}).get("emissiveStrength", 1)
    factors = dict(color=color[:3], opacity=color[3], metallic=pbr.get("metallicFactor", 1),
                roughness=pbr.get("roughnessFactor", 1), double_sided=source.get("doubleSided", False),
                alpha_blend=mode == "BLEND", alpha_cutoff=source.get("alphaCutoff", .5) if mode == "MASK" else 0,
                normal_scale=source.get("normalTexture", {}).get("scale", 1),
                occlusion_strength=source.get("occlusionTexture", {}).get("strength", 1),
                emission=[v * power for v in source.get("emissiveFactor", [0, 0, 0])],
                unlit="KHR_materials_unlit" in extensions,
                ior=extensions.get("KHR_materials_ior", {}).get("ior", 1.5),
                transmission=extensions.get("KHR_materials_transmission", {}).get("transmissionFactor", 0))
    specular = extensions.get("KHR_materials_specular", {})
    coat = extensions.get("KHR_materials_clearcoat", {})
    sheen = extensions.get("KHR_materials_sheen", {})
    legacy = extensions.get("KHR_materials_pbrSpecularGlossiness")
    factors.update(specular_glossiness=legacy is not None, specular=specular.get("specularFactor", 1),
                   specular_color=specular.get("specularColorFactor", [1, 1, 1]),
                   coat=coat.get("clearcoatFactor", 0), coat_roughness=coat.get("clearcoatRoughnessFactor", 0),
                   coat_normal_scale=coat.get("clearcoatNormalTexture", {}).get("scale", 1),
                   sheen_color=sheen.get("sheenColorFactor", [0, 0, 0]),
                   sheen_roughness=sheen.get("sheenRoughnessFactor", 0))
    volume = extensions.get("KHR_materials_volume", {})
    film = extensions.get("KHR_materials_iridescence", {})
    scatter = extensions.get("KHR_materials_scatter", {})
    diffuse = extensions.get("KHR_materials_diffuse_transmission", {})
    anisotropy = extensions.get("KHR_materials_anisotropy", {})
    factors.update(
        thickness_m=volume.get("thicknessFactor", 0),
        attenuation_color=volume.get("attenuationColor", [1, 1, 1]),
        attenuation_distance_m=volume.get("attenuationDistance", 0),
        dispersion=extensions.get("KHR_materials_dispersion", {}).get("dispersion", 0),
        iridescence=film.get("iridescenceFactor", 0),
        iridescence_ior=film.get("iridescenceIor", 1.3),
        iridescence_thickness_min_nm=film.get("iridescenceThicknessMinimum", 100),
        iridescence_thickness_max_nm=film.get("iridescenceThicknessMaximum", 400),
        anisotropy=anisotropy.get("anisotropyStrength", 0),
        anisotropy_rotation=anisotropy.get("anisotropyRotation", 0),
        diffuse_transmission=diffuse.get("diffuseTransmissionFactor", 0),
        diffuse_transmission_color=diffuse.get("diffuseTransmissionColorFactor", [1, 1, 1]),
        scatter=scatter.get("scatterStrengthFactor", 0),
        scatter_anisotropy=scatter.get("scatterAnisotropy", 0),
        multiscatter_color=scatter.get("multiscatterColorFactor", [1, 1, 1]),
        retroreflection=extensions.get("KHR_materials_retroreflection", {}).get("retroreflectionFactor", 0))
    if legacy is not None:
        diffuse = legacy.get("diffuseFactor", [1, 1, 1, 1])
        gloss = legacy.get("glossinessFactor", 1)
        factors.update(color=diffuse[:3], opacity=diffuse[3], metallic=0, roughness=1-gloss, glossiness=gloss,
                       specular_color=legacy.get("specularFactor", [1, 1, 1]))
    return factors


def compare_materials(gltf, records):
    sources = gltf.get("materials", [])
    lookup = dict(zip(source_keys(sources), sources, strict=True))
    lookup["default"] = {}
    differences = []
    checked = 0

    def matches(expected, actual):
        if isinstance(expected, list):
            return (isinstance(actual, list) and len(expected) == len(actual)
                    and all(matches(a, b) for a, b in zip(expected, actual, strict=True)))
        if isinstance(expected, bool):
            return actual is expected
        return type(actual) in (float, int) and math.isclose(expected, actual, rel_tol=2e-6, abs_tol=1e-7)

    for key, asset, params in records:
        source = lookup.get(key.removeprefix("material:"))
        if source is None or not key.startswith("material:"):
            differences.append(dict(asset=asset, key=key, reason="unmapped material"))
            continue
        checked += 1
        for field, expected in material_factors(source).items():
            actual = params.get(field)
            if field == "emission" and isinstance(actual, list):
                actual = [v * params.get("emission_strength", 1) for v in actual]
            if not matches(expected, actual):
                differences.append(dict(asset=asset, key=key, field=field, expected=expected, actual=actual))
    return dict(materials_checked=checked, material_differences=differences)


def glb_summary(path, entities, assets, group, materials):
    with path.open("rb") as stream:
        magic, version, size, length, kind = struct.unpack("<4sIII4s", stream.read(20))
        if (magic, version, size, kind) != (b"glTF", 2, path.stat().st_size, b"JSON") or length > size - 20:
            raise ValueError(f"Invalid GLB header in {path}")
        gltf = json.loads(stream.read(length))
    nodes = gltf.get("nodes", [])
    pending = list(gltf["scenes"][gltf.get("scene", 0)].get("nodes", []))
    visited = set()
    placed = []
    while pending:
        index = pending.pop()
        if index in visited or not 0 <= index < len(nodes):
            raise ValueError(f"Invalid node hierarchy in {path}")
        visited.add(index)
        node = nodes[index]
        pending.extend(node.get("children", []))
        if "mesh" in node:
            placed.append(node)
    instances = 0
    for node in placed:
        instancing = node.get("extensions", {}).get("EXT_mesh_gpu_instancing")
        if instancing is None:
            instances += 1
            continue
        indices = instancing["attributes"].values()
        counts = {gltf["accessors"][index]["count"] for index in indices}
        if len(counts) != 1 or min(counts) <= 0:
            raise ValueError(f"Inconsistent instance accessors in {path}")
        instances += counts.pop()
    binary = io.BytesIO()
    if "EXT_mesh_gpu_instancing" in gltf.get("extensionsUsed", []):
        with path.open("rb") as stream:
            stream.seek(20 + length)
            size, chunk = struct.unpack("<I4s", stream.read(8))
            if chunk != b"BIN\0" or size > path.stat().st_size - stream.tell():
                raise ValueError("Invalid binary chunk")
            binary = io.BytesIO(stream.read(size))
    placements = []
    transforms = compare_transforms(gltf, entities, binary, bindings=placements)
    transforms.update(compare_materials(gltf, materials))
    if "hierarchy_error" not in transforms:
        transforms.update(compare_bindings(gltf, placements, assets, group))
    if transforms.get("transform_differences"):
        # cgltf_node_transform_local consumes authored quaternion coefficients
        # directly. Keep the normalized comparison authoritative and isolate
        # the effect of non-unit authored rotations without relaxing tolerance.
        direct = compare_transforms(gltf, entities, binary, normalize=False)
        transforms["unnormalized_node_comparison"] = direct
    imported = [e for e in entities if "static_mesh" in e.get("components", {})]
    names = Counter(n.get("name") for n in placed)
    occurrences = Counter(e.get("name") for e in imported)
    unique = {e["name"]: e for e in imported if e.get("name") and occurrences[e["name"]] == 1}
    checked = 0
    mismatches = []
    for node in placed:
        name = node.get("name")
        if names[name] != 1 or name not in unique or "EXT_mesh_gpu_instancing" in node.get("extensions", {}):
            continue
        x, y, z = node["matrix"][12:15] if "matrix" in node else node.get("translation", [0, 0, 0])
        position = unique[name]["position"]
        checked += 1
        if any(abs(a - b) > 1e-5 * max(1, abs(a)) for a, b in zip((x, y, -z), position, strict=True)):
            mismatches.append(name)
    return dict(**transforms, default_scene_mesh_nodes=len(placed), expected_instances=instances,
                count_matches=instances == len(imported), named_positions_checked=checked,
                local_position_differences=mismatches, animation_clips=len(gltf.get("animations", [])),
                instancing_extension="EXT_mesh_gpu_instancing" in gltf.get("extensionsUsed", []))


def audit(project, root, exe):
    # Only open user-selected files beneath the source root, never absolute provenance paths.
    if not root.is_dir():
        raise NotADirectoryError(root)
    candidates = {}
    for file in root.rglob("*"):
        if file.is_file() and file.resolve().is_relative_to(root):
            candidates.setdefault(file.name, []).append(file.resolve())
    # Scenes can precede their dependencies. Keep only the GLB graphs and
    # binding metadata from the same storage snapshot.
    assets, pending, records, materials = {}, [], [], {}
    for path, doc in project_catalog.documents(project, exe):
        source = doc.get("source") or {}
        if source.get("importer") == "gltf" and doc["kind"] in ("material", "static_mesh"):
            identity = (source["group"], source["object"])
            if doc["kind"] == "static_mesh":
                identity += (doc["payload"]["sections"], doc["payload"]["material_slots"])
            else:
                materials.setdefault(source["group"], []).append(
                    (source["object"], doc["id"], doc["payload"]["parameters"]))
            assets[doc["id"]] = identity
        if path.suffix.lower() != ".tscene" or not doc.get("source"):
            continue
        source = doc["source"]
        entities = doc["payload"]["graph"]["entities"]
        meshes = [e["components"]["static_mesh"]["mesh"] for e in entities if "static_mesh" in e.get("components", {})]
        record = dict(scene=path.relative_to(project.parent).as_posix(), importer=source["importer"],
                      native_mesh_nodes=len(meshes), native_mesh_assets=len(set(meshes)),
                      fingerprint=source["fingerprint"], recorded_path=source["path"])
        original = (project.parent / source["path"]).resolve()
        files = candidates.get(original.name, [])
        if original in files:
            files = [original]
        if len(files) != 1:
            records.append(dict(record, status="ambiguous" if files else "missing"))
            continue
        file = files[0]
        with file.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        record.update(candidate=file.relative_to(root).as_posix(), sha256=digest)
        # Native import hashes a sorted dependency manifest. Only the single-file case is tested.
        name = file.name.encode()
        manifest = str(len(name)).encode() + b" " + name + b" " + digest.encode() + b"\n"
        record["status"] = "single-file-match" if hashlib.sha256(manifest).hexdigest() == source["fingerprint"] else "unverified"
        if source["importer"] == "gltf" and file.suffix.lower() == ".glb":
            pending.append((record, file, entities, source["group"]))
        records.append(record)
    for record, file, entities, group in pending:
        record.update(glb_summary(file, entities, assets, group, materials.get(group, [])))
    yield from records


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("source_root", type=Path)
    parser.add_argument("--exe", type=Path)
    args = parser.parse_args()
    print(json.dumps(list(audit(args.project.resolve(strict=True), args.source_root.resolve(strict=True), args.exe)), indent=2))
