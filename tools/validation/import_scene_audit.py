"""Read-only import triage. Matching source and placement counts do not certify rendered output."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import struct

import project_catalog


def glb_summary(path, entities):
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
    return dict(default_scene_mesh_nodes=len(placed), expected_instances=instances,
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
    for path, doc in project_catalog.documents(project, exe):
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
            yield dict(record, status="ambiguous" if files else "missing")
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
            record.update(glb_summary(file, entities))
        yield record


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("source_root", type=Path)
    parser.add_argument("--exe", type=Path)
    args = parser.parse_args()
    print(json.dumps(list(audit(args.project.resolve(strict=True), args.source_root.resolve(strict=True), args.exe)), indent=2))
