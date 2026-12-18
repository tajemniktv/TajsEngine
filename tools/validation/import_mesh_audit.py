"""Compare Lab GLB source corners with native indexed mesh streams. Requires NumPy."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess

import numpy as np

import project_catalog
from import_scene_audit import source_keys


def accessor(doc, data, index):
    field = doc["accessors"][index]
    components = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[field["type"]]
    dtype = {5120: "i1", 5121: "u1", 5122: "<i2", 5123: "<u2", 5125: "<u4", 5126: "<f4"}
    count = field["count"]
    if count <= 0 or count > 16_777_216:
        raise ValueError("unsupported accessor size")

    def read(label, rows, width, component):
        view = doc["bufferViews"][label["bufferView"]]
        if view["buffer"] or "EXT_meshopt_compression" in view.get("extensions", {}):
            raise ValueError("external or compressed buffer")
        start = view.get("byteOffset", 0)
        values = memoryview(data)[start:start+view["byteLength"]]
        item = np.dtype(dtype[component])
        step = view.get("byteStride", item.itemsize * width)
        return np.ndarray((rows, width), dtype=item, buffer=values, offset=label.get("byteOffset", 0),
                          strides=(step, item.itemsize))

    kind = field["componentType"]
    result = (read(field, count, components, kind) if "bufferView" in field
              else np.zeros((count, components), dtype=dtype[kind]))
    if patch := field.get("sparse"):
        indices = read(patch["indices"], patch["count"], 1, patch["indices"]["componentType"]).ravel()
        result = result.copy()
        result[indices] = read(patch["values"], patch["count"], components, kind)
    if field.get("normalized"):
        return np.maximum(-1., result.astype(float) / np.iinfo(result.dtype).max)
    return result


def corners(indices, mode):
    if mode == 0:
        return 0, indices
    if mode == 1:
        return 1, indices
    if mode in (2, 3):
        pairs = np.stack((indices, np.roll(indices, -1)), axis=1)
        return 1, (pairs if mode == 2 else pairs[:-1]).ravel()
    if mode == 4:
        triangles = indices.reshape(-1, 3)
    elif mode == 5:
        triangles = np.lib.stride_tricks.sliding_window_view(indices, 3).copy()
        triangles[1::2] = triangles[1::2, [0, 2, 1]]
    elif mode == 6:
        triangles = np.stack((np.full_like(indices[2:], indices[0]), indices[1:-1], indices[2:]), axis=1)
    else:
        raise ValueError("unknown primitive mode")
    # Reflecting Z changes orientation.
    return 2, triangles[:, [0, 2, 1]].ravel()


def compare_section(doc, data, primitive, topology, vertices, actual):
    attrs = primitive["attributes"]
    if not len(actual) or not np.isfinite(vertices).all():
        return {"error": "empty index stream or nonfinite vertex"}
    if "KHR_draco_mesh_compression" in primitive.get("extensions", {}):
        raise ValueError("Draco")
    indices = (accessor(doc, data, primitive["indices"]).ravel() if "indices" in primitive
               else np.arange(doc["accessors"][attrs["POSITION"]]["count"]))
    expected_mode, indices = corners(indices, primitive.get("mode", 4))
    if expected_mode != topology or len(indices) != len(actual):
        return {"error": "topology or index count"}
    result = {"corners": len(indices), "attributes": [], "differences": {}}
    for name, start in (("POSITION", 0), ("NORMAL", 3), ("TEXCOORD_0", 6), ("TANGENT", 8),
                        ("TEXCOORD_1", 12), ("COLOR_0", 14)):
        if name not in attrs:
            continue
        source = accessor(doc, data, attrs[name]).astype(float)
        if name in ("POSITION", "NORMAL", "TANGENT"):
            source[:, 2] *= -1
        if name in ("NORMAL", "TANGENT"):
            norm = np.linalg.norm(source[:, :3], axis=1)
            if np.any(norm == 0):
                result["differences"][name] = "zero length source vector"
                continue
            source[:, :3] /= norm[:, None]
        if name == "TANGENT":
            source[:, 3] *= -1
        result["attributes"].append(name)
        for offset in range(0, len(indices), 65536):
            part = slice(offset, offset+65536)
            expected = source[indices[part]]
            decoded = vertices[actual[part], start:start+source.shape[1]]
            bad = ~np.isclose(decoded, expected, rtol=2e-6, atol=2e-6)
            if bad.any():
                i, j = np.argwhere(bad)[0]
                result["differences"][name] = dict(corner=offset+int(i), channel=int(j),
                                                    expected=float(expected[i, j]), actual=float(decoded[i, j]))
                break
    return result


def source_meshes(path, fingerprint):
    raw = path.read_bytes()
    name = path.name.encode()
    manifest = str(len(name)).encode() + b" " + name + b" " + hashlib.sha256(raw).hexdigest().encode() + b"\n"
    if hashlib.sha256(manifest).hexdigest() != fingerprint:
        raise ValueError("source fingerprint")
    magic, version, size, length, kind = struct.unpack_from("<4sIII4s", raw)
    if (magic, version, size, kind) != (b"glTF", 2, len(raw), b"JSON"):
        raise ValueError("invalid GLB")
    doc = json.loads(raw[20:20+length])
    length_bin, tag = struct.unpack_from("<I4s", raw, 20+length)
    if tag != b"BIN\0" or length_bin != len(raw)-28-length:
        raise ValueError("invalid BIN")
    meshes = doc["meshes"]
    return doc, memoryview(raw)[28+length:], dict(zip(source_keys(meshes), meshes, strict=True))


def audit(project, root, exe):
    # Cache only the most recent source, since the native catalog is ordered by path.
    cached = None
    with subprocess.Popen([exe, "--storage", "mesh-stream", project, "gltf"], stdout=subprocess.PIPE) as proc:
        try:
            while header := proc.stdout.readline():
                length, count = map(int, header.split())
                asset = json.loads(proc.stdout.read(length))
                origin = asset["source"]
                name = Path(origin["path"]).name
                path = (root / name).resolve()
                key = name, origin["fingerprint"]
                record = dict(asset=asset["id"], source=name, mesh=origin["object"], sections=[])
                try:
                    if not path.is_relative_to(root):
                        raise ValueError("source outside selected root")
                    if key != cached:
                        doc, data, lookup = source_meshes(path, key[1])
                        cached = key
                    primitives = lookup[origin["object"].removeprefix("mesh:")]["primitives"]
                    if not count or len(primitives) != count:
                        raise ValueError("section count")
                except (KeyError, OSError, ValueError, struct.error) as error:
                    record["error"] = str(error)
                for section in range(count):
                    topology, nv, ni = map(int, proc.stdout.readline().split())
                    vertices = np.frombuffer(proc.stdout.read(72*nv), "<f4").reshape(nv, 18)
                    indices = np.frombuffer(proc.stdout.read(4*ni), "<u4", count=ni)
                    if "error" in record:
                        continue
                    try:
                        result = compare_section(doc, data, primitives[section], topology, vertices, indices)
                    except (KeyError, IndexError, ValueError, TypeError) as error:
                        result = {"error": str(error)}
                    record["sections"].append(result)
                yield record
            if proc.wait():
                raise subprocess.CalledProcessError(proc.returncode, proc.args)
        finally:
            if proc.poll() is None:
                proc.terminate()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("root", type=Path)
    parser.add_argument("--exe", type=Path, default=project_catalog.engine())
    args = parser.parse_args()
    records = list(audit(args.project.resolve(strict=True), args.root.resolve(strict=True), args.exe))
    print(json.dumps(records, indent=2))
    if not records or any("error" in r or not r["sections"] or
                          any("error" in s or s["differences"] for s in r["sections"]) for r in records):
        raise SystemExit(1)
