"""Audit embedded glTF image objects and material texture semantics, read only."""
import argparse
import base64
from collections import defaultdict
import hashlib
import io
import json
import math
from pathlib import Path
import struct

from PIL import Image

from import_scene_audit import source_keys
import project_catalog

# glTF paths relative to a material, including extension-specific slots.
SLOTS = {
    "base_color": "pbrMetallicRoughness.baseColorTexture",
    "metallic_roughness": "pbrMetallicRoughness.metallicRoughnessTexture",
    "normal": "normalTexture", "emissive": "emissiveTexture", "occlusion": "occlusionTexture",
    "coat": "clearcoat.clearcoatTexture", "coat_normal": "clearcoat.clearcoatNormalTexture",
    "coat_roughness": "clearcoat.clearcoatRoughnessTexture", "thickness": "volume.thicknessTexture",
    "specular": "specular.specularTexture", "specular_color": "specular.specularColorTexture",
    "transmission": "transmission.transmissionTexture", "anisotropy": "anisotropy.anisotropyTexture",
    "sheen_color": "sheen.sheenColorTexture", "sheen_roughness": "sheen.sheenRoughnessTexture",
    "iridescence": "iridescence.iridescenceTexture",
    "iridescence_thickness": "iridescence.iridescenceThicknessTexture",
    "diffuse_transmission": "diffuse_transmission.diffuseTransmissionTexture",
    "diffuse_transmission_color": "diffuse_transmission.diffuseTransmissionColorTexture",
    "scatter": "scatter.scatterStrengthTexture",
    "multiscatter_color": "scatter.multiscatterColorTexture",
    "retroreflection": "retroreflection.retroreflectionTexture",
}
WRAP = {10497: "repeat", 33071: "clamp", 33648: "mirror"}
FILTER = {9728: ("nearest", "none"), 9729: ("linear", "none"),
          9984: ("nearest", "nearest"), 9985: ("linear", "nearest"),
          9986: ("nearest", "linear"), 9987: ("linear", "linear")}


def bindings(material):
    slots = SLOTS.copy()
    ext = material.get("extensions", {})
    if "KHR_materials_pbrSpecularGlossiness" in ext:
        del slots["metallic_roughness"]
        slots["base_color"] = "pbrSpecularGlossiness.diffuseTexture"
        slots["specular_glossiness"] = "pbrSpecularGlossiness.specularGlossinessTexture"
    result = {}
    for key, path in slots.items():
        parent, _, name = path.rpartition(".")
        scope = material
        if parent:
            scope = (material.get(parent, {}) if parent == "pbrMetallicRoughness"
                     else ext.get("KHR_materials_" + parent, {}))
        if name in scope:
            result[key + "_texture"] = scope[name]
    return result


def compare_binding(doc, info, native, image_keys, actual_key):
    texture = doc["textures"][info["index"]]
    ext = texture.get("extensions", {})
    image = ext.get("KHR_texture_basisu", ext.get("EXT_texture_webp", texture))["source"]
    sampler = doc["samplers"][texture["sampler"]] if "sampler" in texture else {}
    transform = info.get("extensions", {}).get("KHR_texture_transform", {})
    minimum, mip = FILTER[sampler.get("minFilter", 9987)]
    expected = dict(image="texture:" + image_keys[image],
                    texcoord=transform.get("texCoord", info.get("texCoord", 0)),
                    address_u=WRAP[sampler.get("wrapS", 10497)], address_v=WRAP[sampler.get("wrapT", 10497)],
                    minification=minimum, mipmaps=mip, magnification=FILTER[sampler.get("magFilter", 9729)][0])
    actual = dict(native, image=actual_key, minification="linear", magnification="linear", mipmaps="linear")
    actual.update(native.get("sampling", {}))
    errors = [key for key, value in expected.items() if actual.get(key) != value]
    for key, default in (("scale", [1, 1]), ("offset", [0, 0]), ("rotation", 0)):
        left = transform.get(key, default)
        right = native.get("transform", {}).get(key, default)
        if key == "rotation":
            left, right = [left], [right]
        if len(left) != len(right) or not all(
                math.isclose(x, y, rel_tol=2e-6, abs_tol=1e-7) for x, y in zip(left, right, strict=True)):
            errors.append(key)
    return errors


def image_bytes(doc, binary, image):
    if "uri" in image:
        prefix, _, data = image["uri"].partition(",")
        if not prefix.startswith("data:") or not prefix.endswith(";base64"):
            raise ValueError("external image")
        return base64.b64decode(data, validate=True)
    view = doc["bufferViews"][image["bufferView"]]
    start = view.get("byteOffset", 0)
    end = start + view["byteLength"]
    if view["buffer"] or not 0 <= start < end <= len(binary):
        raise ValueError("invalid embedded image span")
    return binary[start:end]


def audit(project, root, exe):
    groups = defaultdict(list)
    for _, record in project_catalog.documents(project, exe):
        source = record.get("source") or {}
        if source.get("importer") == "gltf" and record["kind"] in ("texture_2d", "material", "scene"):
            groups[source["group"]].append(record)
    checked = {}
    for group, records in groups.items():
        origins = {(r["source"]["path"], r["source"]["fingerprint"]) for r in records}
        if len(origins) != 1:
            raise ValueError(f"Ambiguous source for {group}")
        original, fingerprint = origins.pop()
        name = Path(original).name
        path = (root / name).resolve(strict=True)
        if not path.is_relative_to(root):
            raise ValueError("Source outside audit directory")
        data = path.read_bytes()
        manifest = f"{len(name.encode())} {name} {hashlib.sha256(data).hexdigest()}\n"
        if hashlib.sha256(manifest.encode()).hexdigest() != fingerprint:
            raise ValueError(f"Unverified source {name}")
        magic, version, size, length, kind = struct.unpack_from("<4sIII4s", data)
        if (magic, version, size, kind) != (b"glTF", 2, len(data), b"JSON"):
            raise ValueError(name)
        doc = json.loads(data[20:20+length])
        binary = memoryview(data)[28+length:]
        if doc.get("buffers") or len(data) > 20 + length:
            bin_size, tag = struct.unpack_from("<I4s", data, 20+length)
            if tag != b"BIN\0" or bin_size != len(binary):
                raise ValueError(f"Invalid binary chunk in {name}")
        images = doc.get("images", [])
        keys = source_keys(images)
        materials = doc.get("materials", [])
        lookup = dict(zip(source_keys(materials), materials, strict=True))
        lookup["default"] = {}
        image_map = {r["id"]: r["source"]["object"] for r in records if r["kind"] == "texture_2d"}
        report = dict(source=name, group=group, images=[], bindings=0, differences=[])
        counts = defaultdict(int)
        for key in image_map.values():
            counts[key] += 1
        for key in keys:
            count = counts["texture:" + key]
            if count != 1:
                report["differences"].append(dict(key=key, reason="image record count", actual=count))
        for record in records:
            key = record["source"]["object"]
            payload = record["payload"]
            if record["kind"] == "texture_2d":
                source = images[keys.index(key.removeprefix("texture:"))]
                encoded = image_bytes(doc, binary, source)
                digest = hashlib.sha256(encoded).hexdigest()
                image = payload["image"]
                if digest != image["sha256"] or len(encoded) != image["bytes"]:
                    report["differences"].append(dict(asset=record["id"], reason="image manifest"))
                    continue
                if digest not in checked:
                    stored = project_catalog.object_bytes(project, digest, exe)
                    if stored != encoded:
                        report["differences"].append(dict(asset=record["id"], reason="stored content"))
                        continue
                    with Image.open(io.BytesIO(stored)) as decoded:
                        decoded.load()
                        checked[digest] = list(decoded.size), Image.MIME[decoded.format]
                extent, mime = checked[digest]
                for field, value, expected in (("extent", payload["extent"], extent),
                                               ("mime", source.get("mimeType", mime), mime),
                                               ("color_space", payload["color_space"], "automatic")):
                    if value != expected:
                        report["differences"].append(dict(asset=record["id"], reason=field, expected=expected, actual=value))
                report["images"].append(dict(asset=record["id"], sha256=digest, size=len(encoded)))
            elif record["kind"] == "material":
                expected = bindings(lookup[key.removeprefix("material:")])
                actual = {k: v for k, v in payload["parameters"].items() if k.endswith("_texture") and v}
                for slot in sorted(set(expected) | set(actual)):
                    if slot not in expected or slot not in actual:
                        errors = ["missing" if slot in expected else "unexpected"]
                    else:
                        value = actual[slot]
                        report["bindings"] += 1
                        errors = compare_binding(doc, expected[slot], value, keys, image_map.get(value["texture"]))
                    if errors:
                        report["differences"].append(dict(asset=record["id"], slot=slot, fields=errors))
        yield report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--exe", type=Path, default=project_catalog.engine())
    args = parser.parse_args()
    reports = list(audit(args.project.resolve(strict=True), args.root.resolve(strict=True), args.exe))
    print(json.dumps(reports, indent=2))
    if not any(r["images"] for r in reports) or any(r["differences"] for r in reports):
        raise SystemExit(1)
