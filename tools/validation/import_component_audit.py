"""Audit default GLB scene components, asset provenance and alternate material slots."""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
import math
from pathlib import Path
import struct

import project_catalog
from import_scene_audit import source_keys


def require(condition, label):
    if not condition:
        raise ValueError(label)


def fields(actual, expected, label):
    for key, value in expected.items():
        native = actual.get(key)
        if isinstance(value, str):
            require(native == value, f"{label} {key}")
            continue
        if not isinstance(value, list):
            value, native = [value], [native]
        require(isinstance(native, list) and len(native) == len(value) and all(
            type(a) in (int, float) and math.isclose(a, b, rel_tol=2e-6, abs_tol=1e-7)
            for a, b in zip(native, value, strict=True)), f"{label} {key}")


def camera_fields(camera):
    kind = camera["type"]
    optics = camera[kind]
    expected = dict(projection=kind, near_m=optics["znear"], far_m=optics.get("zfar", 0))
    if kind == "perspective":
        expected.update(vertical_fov_degrees=math.degrees(optics["yfov"]), aspect_ratio=optics.get("aspectRatio", 0))
    elif kind == "orthographic":
        expected.update(orthographic_width_m=2*optics["xmag"], orthographic_height_m=2*optics["ymag"])
    else:
        raise ValueError(f"unknown camera {kind}")
    return expected


def light_fields(light):
    color = light.get("color", [1., 1., 1.])
    # The native intensity stores luminance. Light evaluation divides the
    # chromaticity by that same luminance to reproduce source RGB intensity.
    luminance = sum(c*w for c, w in zip(color, (.2126, .7152, .0722), strict=True))
    expected = dict(kind=light["type"], color=color, intensity=luminance*light.get("intensity", 1),
                    range_m=light.get("range", 0))
    if light["type"] == "spot":
        spot = light.get("spot", {})
        expected.update(inner_degrees=math.degrees(spot.get("innerConeAngle", 0)),
                        outer_degrees=math.degrees(spot.get("outerConeAngle", math.pi/4)))
    return expected


def compare_components(doc, entities):
    # Native import adds a synthetic scene root and one child per GPU instance.
    root, *rows = entities
    stats = Counter()
    require(not {"visibility", "light", "camera"} & root.get("components", {}).keys(), "unexpected root component")
    queue = [(i, root["id"]) for i in reversed(doc["scenes"][doc.get("scene", 0)].get("nodes", []))]
    lights = doc.get("extensions", {}).get("KHR_lights_punctual", {}).get("lights", [])
    visited = set()
    for row in rows:
        require(queue, "extra scene row")
        index, parent = queue.pop()
        require(row.get("parent") == parent, f"node {index} parent")
        node = {}
        if index is not None:
            require(index not in visited and 0 <= index < len(doc["nodes"]), "invalid source hierarchy")
            visited.add(index)
            node = doc["nodes"][index]
            require(not node.get("name") or row["name"] == node["name"].replace(":", "_"), f"node {index} name")
            queue.extend((child, row["id"]) for child in reversed(node.get("children", [])))
            instance = node.get("extensions", {}).get("EXT_mesh_gpu_instancing")
            if instance:
                counts = {doc["accessors"][a]["count"] for a in instance["attributes"].values()}
                require(len(counts) == 1, "inconsistent instance count")
                queue.extend([(None, row["id"])] * counts.pop())
        components = row.get("components", {})
        extensions = node.get("extensions", {})
        visible = extensions.get("KHR_node_visibility", {}).get("visible", True)
        require(components.get("visibility", {}).get("visible") is visible, f"node {index} visibility")
        stats["visibility"] += 1
        stats["hidden"] += int(not visible)
        require(("camera" in components) == ("camera" in node), f"node {index} camera binding")
        if "camera" in node:
            camera = {"projection": "perspective", "aspect_ratio": 0, **components["camera"]}
            require(not camera.get("inherit_clipping"), f"node {index} inherited clipping")
            fields(camera, camera_fields(doc["cameras"][node["camera"]]), f"node {index} camera")
            stats["cameras"] += 1
        light = extensions.get("KHR_lights_punctual")
        require(("light" in components) == (light is not None), f"node {index} light binding")
        if light is not None:
            fields(components["light"], light_fields(lights[light["light"]]), f"node {index} light")
            stats["lights"] += 1
    require(not queue, "missing scene rows")
    return stats


def compare_variants(variants, mesh, payload, materials):
    expected = [dict() for _ in variants]
    slots = {slot["id"] for slot in payload["material_slots"]}
    for primitive, section in zip(mesh["primitives"], payload["sections"], strict=True):
        mappings = primitive.get("extensions", {}).get("KHR_materials_variants", {}).get("mappings", [])
        slot = section["slot"]
        require(slot in slots, "missing slot")
        for mapping in mappings:
            for index in mapping["variants"]:
                require(0 <= index < len(expected) and slot not in expected[index], "duplicate or invalid source mapping")
                expected[index][slot] = materials[mapping["material"]]
    for key, variant, native, mapping in zip(source_keys(variants), variants, payload.get("material_variants", []),
                                              expected, strict=True):
        require(key == native["key"] and (not variant.get("name") or variant["name"] == native["name"]), "variant identity")
        actual = native["materials"]
        require(len(actual) == len(mapping) and {r["slot"]: r["material"] for r in actual} == mapping, "variant slot mapping")
    return sum(map(len, expected))


def verify_group(doc, records):
    assets = defaultdict(dict)
    for record in records:
        key = record["source"]["object"]
        kind = record["kind"]
        require(key not in assets[kind], f"duplicate provenance {key}")
        assets[kind][key] = record
    scene, = assets["scene"].values()
    stats = compare_components(doc, scene["payload"]["graph"]["entities"])
    variants = doc.get("extensions", {}).get("KHR_materials_variants", {}).get("variants", [])
    stats["variants"] = len(variants)
    keys = source_keys(doc.get("materials", []))
    materials = {i: assets["material"]["material:" + key]["id"] for i, key in enumerate(keys)
                 if "material:" + key in assets["material"]}
    expected = {"material:" + key for key in keys}
    missing = sorted(expected - assets["material"].keys())
    extra = assets["material"].keys() - expected
    require(extra <= {"material:default"}, "unexpected material provenance")
    meshes = doc.get("meshes", [])
    mesh_keys = ["mesh:" + key for key in source_keys(meshes)]
    require(assets["static_mesh"].keys() == set(mesh_keys), "mesh inventory")
    for key, mesh in zip(mesh_keys, meshes, strict=True):
        payload = assets["static_mesh"][key]["payload"]
        for primitive in mesh["primitives"]:
            if "material" in primitive:
                require(primitive["material"] in materials, "missing default material")
            else:
                require("material:default" in extra, "missing implicit material")
            for attr in primitive["attributes"]:
                if attr.startswith("TEXCOORD_") and attr not in ("TEXCOORD_0", "TEXCOORD_1"):
                    stats[attr] += 1
        stats["variant_mappings"] += compare_variants(variants, mesh, payload, materials)
    return dict(checked=dict(stats), omitted_material_keys=missing, implicit_material=bool(extra),
                material_ids=sorted(assets["material"][key]["id"] for key in assets["material"]))


def audit(project, root, exe):
    groups = defaultdict(list)
    for _, record in project_catalog.documents(project, exe):
        source = record.get("source") or {}
        if source.get("importer") == "gltf" and record["kind"] in {"scene", "material", "static_mesh"}:
            groups[source["group"]].append(record)
    for group, records in groups.items():
        result = dict(group=group)
        try:
            origins = {(r["source"]["path"], r["source"]["fingerprint"]) for r in records}
            (original, fingerprint), = origins
            name = Path(original).name
            result.update(source=name, fingerprint=fingerprint)
            source = (root / name).resolve(strict=True)
            require(source.is_relative_to(root), "source outside audit directory")
            with source.open("rb") as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
                manifest = f"{len(name.encode())} {name} {digest}\n".encode()
                require(hashlib.sha256(manifest).hexdigest() == fingerprint, "source fingerprint")
                stream.seek(0)
                magic, version, size, length, kind = struct.unpack("<4sIII4s", stream.read(20))
                require((magic, version, size, kind) == (b"glTF", 2, source.stat().st_size, b"JSON")
                        and length <= size-20, "invalid GLB header")
                result.update(verify_group(json.loads(stream.read(length)), records))
        except (ValueError, KeyError, TypeError, IndexError, OSError, struct.error) as error:
            result["error"] = f"{type(error).__name__}: {error}"
        yield result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--exe", type=Path)
    args = parser.parse_args()
    reports = list(audit(args.project.resolve(strict=True), args.root.resolve(strict=True), args.exe))
    print(json.dumps(reports, indent=2, allow_nan=False))
    if not reports or any("error" in row for row in reports):
        raise SystemExit(1)
