"""Read-only comparison of native animation sets and deformable mesh data to GLBs."""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import struct
import subprocess

import numpy as np

import project_catalog
from import_mesh_audit import accessor, corners, source_meshes
from import_scene_audit import affine, source_keys


def check(condition, label):
    if not condition:
        raise ValueError(label)


def compare(label, actual, expected, *, atol=0., rtol=0.):
    actual, expected = np.asarray(actual), np.asarray(expected)
    check(actual.shape == expected.shape, f"{label} shape {actual.shape} expected {expected.shape}")
    equal = np.isfinite(actual) & np.isfinite(expected) & np.isclose(actual, expected, atol=atol, rtol=rtol)
    if not equal.all():
        i = int(np.argmin(equal))
        raise ValueError(f"{label}[{i}] {actual.flat[i]} expected {expected.flat[i]}")


def target_of(target):
    if target["path"] != "pointer":
        return "node", target["node"], target["path"]
    pointer = target["extensions"]["KHR_animation_pointer"]["pointer"]
    for prefix, kind in (("/nodes/", "node"), ("/materials/", "material"), ("/cameras/", "camera"),
                         ("/extensions/KHR_lights_punctual/lights/", "light")):
        if pointer.startswith(prefix):
            index, prop = pointer[len(prefix):].split("/", 1)
            if kind == "node" and prop == "extensions/KHR_node_visibility/visible":
                prop = "visibility"
            return kind, int(index), prop
    raise ValueError(f"unsupported animation pointer {pointer}")


def compare_clips(doc, data, payload, stats):
    animations = doc.get("animations", [])
    for clip, source, key in zip(payload["clips"], animations, source_keys(animations), strict=True):
        check(clip["key"] == key, f"clip identity {key}")
        duration = 0.
        for n, (track, channel) in enumerate(zip(clip["tracks"], source["channels"], strict=True)):
            label = f"{key} track {n}"
            kind, index, prop = target_of(channel["target"])
            check((track["target"], track["index"], track["property"]) == (kind, index, prop), label + " target")
            sampler = source["samplers"][channel["sampler"]]
            mode = {"LINEAR": "linear", "STEP": "step", "CUBICSPLINE": "cubic_spline"}[sampler.get("interpolation", "LINEAR")]
            check(track["interpolation"] == mode, label + " interpolation")
            times = accessor(doc, data, sampler["input"]).ravel()
            check(times[0] >= 0 and np.all(np.diff(times) > 0), label + " invalid key times")
            compare(label + " times", track["times"], times)
            duration = max(duration, float(times[-1]))
            values = accessor(doc, data, sampler["output"]).astype("<f4").reshape(len(times) * (3 if mode == "cubic_spline" else 1), -1)
            check(track["components"] == values.shape[1], label + " components")
            if kind == "node":
                if prop == "rotation":
                    values[:, :2] *= -1
                elif prop == "translation":
                    values[:, 2] *= -1
                elif prop == "weights":
                    check(values.shape[1] == len(payload["nodes"][index]["weights"]), label + " morph arity")
            compare(label + " values", track["values"], values.ravel(), atol=1e-7)
            stats["tracks"] += 1
            stats["keys"] += len(times)
            stats["values"] += values.size
        check(duration == clip["duration_seconds"], f"{key} duration")
        stats["clips"] += 1


def compare_rig(doc, data, payload, stats):
    parents = {child: i for i, node in enumerate(doc["nodes"]) for child in node.get("children", [])}
    for i, (src, node) in enumerate(zip(doc["nodes"], payload["nodes"], strict=True)):
        label = f"node {i}"
        check(node["name"] == src.get("name", "") and node.get("parent") == parents.get(i), label + " identity or parent")
        check(node.get("skin") == src.get("skin") and node["matrix_authored"] == ("matrix" in src), label + " binding")
        compare(label + " translation", node["translation"], np.array(src.get("translation", [0]*3)) * [1, 1, -1], rtol=1e-7)
        compare(label + " rotation", node["rotation"], np.array(src.get("rotation", [0, 0, 0, 1])) * [-1, -1, 1, 1], rtol=1e-7)
        compare(label + " scale", node["scale"], src.get("scale", [1]*3), rtol=1e-7)
        # Reconstruct the column-major glTF transform in native row order.
        local = np.array(affine(src, normalize=False))
        tolerance = 5e-7 * max(1., np.abs(local).max())
        compare(label + " matrix", node["matrix"], local, atol=tolerance)
        mesh = doc["meshes"][src["mesh"]] if "mesh" in src else {}
        count = len(mesh["primitives"][0].get("targets", [])) if mesh else 0
        weights = src.get("weights", mesh.get("weights", [0.] * count))
        check(len(weights) == count, label + " source weight count")
        compare(label + " weights", node["weights"], weights, rtol=1e-7)
        stats["nodes"] += 1
    for i, (src, skin) in enumerate(zip(doc.get("skins", []), payload["skins"], strict=True)):
        label = f"skin {i}"
        check(skin["joints"] == src["joints"] and skin["name"] == src.get("name", ""), label + " joints or name")
        count = len(src["joints"])
        if "inverseBindMatrices" in src:
            field = doc["accessors"][src["inverseBindMatrices"]]
            check(field["type"] == "MAT4" and field["componentType"] == 5126 and field["count"] == count, label + " bind format")
            matrices = accessor(doc, data, src["inverseBindMatrices"]).reshape(count, 4, 4)
        else:
            matrices = np.broadcast_to(np.eye(4), (count, 4, 4))
        signs = np.array([1, 1, -1, 1])
        compare(label + " inverse binds", skin["inverse_bind_matrices"], (matrices * np.outer(signs, signs)).reshape(count, 16))
        stats["skins"] += 1
        stats["joints"] += count


class Geometry:
    """Only Lab's uncompressed v3 deformation payload. Reject any other encoding."""
    def __init__(self, data):
        self.data = memoryview(data)
        self.pos = 0

    def take(self, size):
        start = self.pos
        self.pos += size
        check(self.pos <= len(self.data), "truncated geometry")
        return self.data[start:self.pos]

    def count(self):
        return struct.unpack("<I", self.take(4))[0]

    def text(self):
        return bytes(self.take(self.count())).decode()

    def rows(self, width, dtype):
        return np.frombuffer(self.take(self.count()*width*4), dtype=dtype).reshape(-1, width)


def compare_deformation(doc, data, primitive, native, vertices, indices, stats):
    attrs = primitive["attributes"]
    source_count = doc["accessors"][attrs["POSITION"]]["count"]
    original = accessor(doc, data, primitive["indices"]).ravel() if "indices" in primitive else np.arange(source_count)
    topology, original = corners(original, primitive.get("mode", 4))
    check(len(indices) == len(original) and len(indices), "deformation corner count")
    positions = accessor(doc, data, attrs["POSITION"])[original] * [1, 1, -1]
    compare("bind positions", vertices[indices, :3], positions, atol=1e-7)
    native.take(1)  # recompute normals
    ranges = native.rows(2, "<u4")
    influences = native.rows(2, "<u4")
    joint_names = sorted((k for k in attrs if k.startswith("JOINTS_")), key=lambda key: int(key[7:]))
    if joint_names:
        check(len(ranges) == len(vertices), "skin vertex count")
        joints = np.hstack([accessor(doc, data, attrs[k]) for k in joint_names])
        weights = np.hstack([accessor(doc, data, attrs[k.replace("JOINTS_", "WEIGHTS_")]) for k in joint_names])
        totals = weights.sum(axis=1, dtype=float)
        check(np.all(totals > 0) and np.all(weights >= 0), "invalid source weights")
        weights = weights / totals[:, None]
        # Compare packed nonzero influences by corner. A normal/tangent seam
        # can split one source vertex into several native vertex records.
        active = weights > 0
        count = active.sum(axis=1)
        first = count.cumsum() - count
        # Split vertices may share the same influence interval. Storage order
        # follows the original vertices rather than the reflected corner order.
        intervals = np.unique(ranges, axis=0)
        check(len(ranges) > indices.max() and np.all(intervals[:, 1] > 0)
              and np.all(intervals[:, 0] == intervals[:, 1].cumsum() - intervals[:, 1])
              and intervals[:, 1].sum() == len(influences), "invalid influence ranges")
        compare("influence counts", ranges[indices, 1], count[original])
        source_joints, source_weights = joints[active], weights[active].astype("<f4")
        for slot in range(int(count.max())):
            mask = count[original] > slot
            src = first[original[mask]] + slot
            dst = ranges[indices[mask], 0] + slot
            compare("joint indices", influences[dst, 0], source_joints[src])
            compare("joint weights", influences[dst, 1].view("<f4"), source_weights[src], atol=1e-7)
        stats["influences"] += len(influences)
        stats["skin_vertices"] += len(ranges)
    else:
        check(not len(influences) and not len(ranges), "unexpected skin")
    targets = primitive.get("targets", [])
    check(native.count() == len(targets), "morph target count")
    for n, target in enumerate(targets):
        native.text()  # target name is optional in glTF
        for key in ("POSITION", "NORMAL", "TANGENT"):
            stream = native.rows(3, "<f4")
            if key not in target:
                check(not len(stream), "unexpected " + key + " morph")
                continue
            check(len(stream) == len(vertices), f"morph {n} {key} vertex count")
            expected = accessor(doc, data, target[key])[original] * [1, 1, -1]
            compare(f"morph {n} {key}", stream[indices], expected, atol=1e-7)
            stats["morph_vectors"] += len(stream)
        stats["targets"] += 1
    check(native.take(2)[0] == topology, "deformable topology")
    stats["corners"] += len(indices)


def compare_mesh(doc, data, source, blob, stats):
    native = Geometry(blob)
    check(native.count() == len(source["primitives"]), "section count")
    for n, primitive in enumerate(source["primitives"]):
        native.text()
        check(native.count() == n, "primitive index")
        native.take(3 + 24)  # three flags and bounds
        vertices = native.rows(18, "<f4")
        indices = native.rows(1, "<u4").ravel()
        check(len(indices) and indices.max() < len(vertices), "mesh index out of bounds")
        compare_deformation(doc, data, primitive, native, vertices, indices, stats)
    check(native.pos == len(native.data), "trailing geometry")
    stats["meshes"] += 1


def compare_scene(doc, scene, animation_id, meshes, stats):
    entities = scene["payload"]["graph"]["entities"]
    players = [row for row in entities if "animation_player" in row.get("components", {})]
    check(len(players) == 1 and players[0]["components"]["animation_player"]["source"] == animation_id,
          "scene player binding")
    bindings = {}
    for row in entities:
        components = row.get("components", {})
        binding = components.get("animation_node", {})
        if binding.get("apply_transform"):
            check(binding["index"] not in bindings, "duplicate animation binding")
            bindings[binding["index"]] = row
    roots = doc["scenes"][doc.get("scene", 0)].get("nodes", [])
    pending = [(index, players[0]["id"]) for index in roots]
    visited = set()
    while pending:
        index, parent = pending.pop()
        check(index not in visited, "repeated source node")
        visited.add(index)
        node = doc["nodes"][index]
        row = bindings[index]
        check(row["parent"] == parent, f"node {index} scene parent")
        if "mesh" in node:
            check(row["components"]["static_mesh"]["mesh"] == meshes[node["mesh"]], f"node {index} scene mesh")
        pending.extend((child, row["id"]) for child in node.get("children", []))
    check(bindings.keys() == visited, "unexpected scene animation nodes")
    stats["bound_nodes"] += len(visited)


def audit_group(project, root, exe, group, stats):
    scenes = group["scene"]
    check(len(scenes) == 1, "scene count")
    path, summary = scenes[0]
    origin = summary["source"]
    filename = Path(origin["path"]).name
    file = (root / filename).resolve(strict=True)
    check(file.is_relative_to(root) and file.suffix.lower() == ".glb", "expected GLB in source directory")
    # Inspect the header before loading binary buffers for animated groups.
    with file.open("rb") as stream:
        magic, version, size, length, kind = struct.unpack("<4sIII4s", stream.read(20))
        check((magic, version, size, kind) == (b"glTF", 2, file.stat().st_size, b"JSON"), "invalid GLB")
        header = json.loads(stream.read(length))
    has_rig = header.get("animations") or header.get("skins") or any(
        p.get("targets") for m in header.get("meshes", []) for p in m["primitives"])
    if not has_rig and not group["animation_set"]:
        return False
    check(has_rig and len(group["animation_set"]) == 1, "animation set coverage")
    doc, data, lookup = source_meshes(file, origin["fingerprint"])
    anim_path, asset = group["animation_set"][0]
    check(asset["source"]["fingerprint"] == origin["fingerprint"], "animation source mismatch")
    payload = json.loads(project_catalog.read(anim_path, exe))["payload"]
    check(payload["animation_version"] == 1, "unknown animation version")
    compare_rig(doc, data, payload, stats)
    compare_clips(doc, data, payload, stats)
    keys = source_keys(doc["meshes"])
    mesh_ids = {}
    for mesh_path, item in group["static_mesh"]:
        obj = item["source"]["object"].removeprefix("mesh:")
        check(obj in lookup and obj not in mesh_ids, "mesh provenance")
        check(item["source"]["fingerprint"] == origin["fingerprint"], "mesh source mismatch")
        mesh_ids[obj] = item["id"]
        mesh = lookup[obj]
        if not any(p.get("targets") or "JOINTS_0" in p["attributes"] for p in mesh["primitives"]):
            continue
        description = json.loads(project_catalog.read(mesh_path, exe))["payload"]
        check(description["geometry_version"] == 3, "unsupported geometry version")
        geometry = description["geometry"]
        blob = project_catalog.object_bytes(project, geometry["sha256"], exe)
        check(len(blob) == geometry["bytes"] and hashlib.sha256(blob).hexdigest() == geometry["sha256"], "geometry digest")
        compare_mesh(doc, data, mesh, blob, stats)
    compare_scene(doc, json.loads(project_catalog.read(path, exe)), asset["id"],
                  {i: mesh_ids[k] for i, k in enumerate(keys) if k in mesh_ids}, stats)
    return True


def audit(project, root, exe):
    groups = defaultdict(lambda: defaultdict(list))
    with project_catalog.connect(project) as db:
        for path, summary in db.execute("select path, summary from assets order by path"):
            item = json.loads(summary)
            source = item.get("source", {})
            if source.get("importer") == "gltf" and item["kind"] in ("scene", "animation_set", "static_mesh"):
                groups[source["group"]][item["kind"]].append((project.parent / path, item))
    records = []
    for key, group in groups.items():
        stats = defaultdict(int)
        record = {"group": key, "source": group["scene"][0][1]["source"]["path"] if group["scene"] else None}
        try:
            if not audit_group(project, root, exe, group, stats):
                continue
            animation = group["animation_set"][0][1]
            record.update(fingerprint=animation["source"]["fingerprint"], animation_asset=animation["id"], checked=dict(stats))
        except (ValueError, KeyError, TypeError, IndexError, OSError, struct.error, subprocess.SubprocessError) as error:
            record["error"] = f"{type(error).__name__}: {error}"
        records.append(record)
    return {"gltf_groups": len(groups), "results": records}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("root", type=Path, help="directory containing original GLBs")
    parser.add_argument("--exe", type=Path, default=project_catalog.engine())
    args = parser.parse_args()
    report = audit(args.project.resolve(strict=True), args.root.resolve(strict=True), args.exe)
    print(json.dumps(report, indent=2, allow_nan=False))
    if not report["results"] or any("error" in row for row in report["results"]):
        raise SystemExit(1)
