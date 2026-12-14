"""Inventory a pinned Khronos corpus and exercise isolated native import/round trips.

Import success is recorded separately from render and animated-feature verification.
The source corpus is read-only. Only a newly created output directory is written.
"""

import argparse
from collections import Counter, defaultdict
from datetime import datetime, timezone
import fnmatch
import hashlib
import json
import os
import project_catalog as fixture_io
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time


CORPUS_REVISION = "e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea"
CORPUS_URL = "https://github.com/KhronosGroup/glTF-Sample-Assets"
MAX_JSON_BYTES = 64 * 1024 * 1024

# An import result is never evidence that an optional extension was rendered.
# These obligations travel with each result, including extensionsRequired=[]
# samples, so the renderer phase cannot silently drop a feature from its scope.
EXTENSION_CHECKS = {
    "EXT_lights_image_based": ["environment_orientation", "rgbd_radiance", "authored_roughness_mips", "diffuse_spherical_harmonics"],
    "EXT_mesh_gpu_instancing": ["instance_count", "instance_transforms", "inherited_visibility"],
    "EXT_meshopt_compression": ["decoded_attribute_and_index_values"],
    "KHR_meshopt_compression": ["decoded_attribute_and_index_values"],
    "KHR_draco_mesh_compression": ["attribute_unique_ids", "decoded_attribute_and_index_values"],
    "EXT_texture_webp": ["decoded_rgba", "texture_color_space"],
    "KHR_texture_basisu": ["decoded_rgba", "texture_color_space", "normal_map_channels"],
    "KHR_animation_pointer": ["every_pointer_retained", "key_and_interpolated_values", "per_instance_material_copy"],
    "KHR_lights_punctual": ["light_count", "photometric_units", "range_and_cones", "inherited_visibility"],
    "KHR_mesh_quantization": ["normalized_attribute_values", "node_decode_transform"],
    "KHR_node_visibility": ["inherited_visibility", "step_animation_visibility"],
    "KHR_texture_transform": ["uv_set_override", "offset_scale_rotation", "normal_map_derivatives", "alpha_coverage"],
    "KHR_materials_variants": ["named_variants_retained", "per_primitive_slot_mapping", "transaction_and_native_roundtrip"],
    "KHR_xmp": ["metadata_packet_retained"],
    "KHR_xmp_json_ld": ["metadata_packet_retained"],
}


def semantic_obligations(features, extensions):
    checks = {"core:static_scene": ["hierarchy_and_bounds", "material_and_texture_values", "rendered_appearance"]}
    if "core:animations" in features:
        checks["core:animations"] = ["all_clips_and_channels_retained", "key_and_interpolated_poses", "paused_pose_cache", "unchanged_authored_graph"]
    if "core:skins" in features:
        checks["core:skins"] = ["all_influences_normalized", "joint_space_and_inverse_bind", "deformed_normals", "previous_pose_motion"]
    if "core:morph_targets" in features:
        checks["core:morph_targets"] = ["node_and_mesh_default_weights", "morph_before_skin", "morph_normals_and_tangents", "animated_weights"]
    if "core:explicit_sampler_filter" in features:
        checks["core:explicit_sampler_filter"] = ["min_mag_and_mip_filter", "wrap_u_v"]
    if "core:cameras" in features:
        checks["core:cameras"] = ["projection_and_aspect", "near_far_or_infinite_far", "animated_optics"]
    for extension in extensions:
        checks[extension] = EXTENSION_CHECKS.get(extension, ["authored_factors_and_textures", "rendered_extension_semantics"])
    return {name: {"status": "not_run", "checks": values} for name, values in sorted(checks.items())}


def digest(path):
    if path.suffix.lower() in (".tasset", ".tscene", ".tproject"):
        return hashlib.sha256(fixture_io.read(path)).hexdigest()
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def read_document(path):
    """Read the JSON chunk without loading a potentially huge GLB binary payload."""
    with path.open("rb") as source:
        if path.suffix.lower() == ".glb":
            header = source.read(20)
            if len(header) != 20:
                raise ValueError("Truncated GLB header")
            magic, version, size, length, kind = struct.unpack("<IIIII", header)
            if magic != 0x46546C67 or version != 2 or size != path.stat().st_size:
                raise ValueError("Invalid GLB magic, version, or total length")
            if kind != 0x4E4F534A or length % 4 or length > size - 20 or length > MAX_JSON_BYTES:
                raise ValueError("Invalid or oversized GLB JSON chunk")
            encoded = source.read(length)
        else:
            encoded = source.read(MAX_JSON_BYTES + 1)
            if len(encoded) > MAX_JSON_BYTES:
                raise ValueError("glTF JSON exceeds the inventory limit")

    def reject_constant(value):
        raise ValueError(f"Nonfinite JSON number: {value}")

    document = json.loads(encoded.decode("utf-8-sig"), parse_constant=reject_constant)
    if not isinstance(document, dict) or document.get("asset", {}).get("version") != "2.0":
        raise ValueError("Expected a glTF 2.0 document")
    return document


def extension_names(value):
    result = set()
    stack = [value]
    while stack:
        item = stack.pop()
        if isinstance(item, dict):
            extensions = item.get("extensions", {})
            if isinstance(extensions, dict):
                result.update(extensions)
            stack.extend(item.values())
        elif isinstance(item, list):
            stack.extend(item)
    return result


def selected_nodes(document):
    nodes = document.get("nodes", [])
    scenes = document.get("scenes", [])
    if scenes:
        index = document.get("scene", 0)
        pending = list(scenes[index].get("nodes", []))
    else:
        children = {child for node in nodes for child in node.get("children", [])}
        pending = [index for index in range(len(nodes)) if index not in children]
    selected = set()
    while pending:
        index = pending.pop()
        if not isinstance(index, int) or index < 0 or index >= len(nodes) or index in selected:
            raise ValueError("Invalid, repeated, or cyclic selected scene node")
        selected.add(index)
        pending.extend(nodes[index].get("children", []))
    return [nodes[index] for index in sorted(selected)]


def inspect_document(path, models):
    document = read_document(path)
    relative = path.relative_to(models)
    required = set(document.get("extensionsRequired", []))
    used = set(document.get("extensionsUsed", [])) | extension_names(document)
    features = {"core:static_scene"}
    if path.suffix.lower() == ".glb":
        features.add("container:glb")
    if any(buffer.get("uri", "").startswith("data:") for buffer in document.get("buffers", [])):
        features.add("container:embedded_buffer")
    if document.get("animations"):
        features.add("core:animations")
        for animation in document["animations"]:
            for sampler in animation.get("samplers", []):
                features.add("animation:" + sampler.get("interpolation", "LINEAR"))
            for channel in animation.get("channels", []):
                features.add("animation_target:" + channel.get("target", {}).get("path", "pointer"))
    if document.get("skins"):
        features.add("core:skins")
    if document.get("cameras"):
        features.add("core:cameras")
        for camera in document["cameras"]:
            features.add("camera:" + camera["type"])
            if camera["type"] == "perspective" and "zfar" not in camera["perspective"]:
                features.add("camera:infinite_far")
    for mesh in document.get("meshes", []):
        for primitive in mesh.get("primitives", []):
            features.add("primitive_mode:" + str(primitive.get("mode", 4)))
            if primitive.get("targets"):
                features.add("core:morph_targets")
            for attribute in primitive.get("attributes", {}):
                if attribute.startswith(("COLOR_", "JOINTS_", "WEIGHTS_", "TEXCOORD_")):
                    features.add("attribute:" + attribute)
    if any(accessor.get("sparse") for accessor in document.get("accessors", [])):
        features.add("core:sparse_accessors")
    for sampler in document.get("samplers", []):
        if "minFilter" in sampler or "magFilter" in sampler:
            features.add("core:explicit_sampler_filter")
    for material in document.get("materials", []):
        features.add("alpha_mode:" + material.get("alphaMode", "OPAQUE"))
        if material.get("doubleSided", False):
            features.add("core:double_sided")
    nodes = selected_nodes(document)
    selected_meshes = {node["mesh"] for node in nodes if "mesh" in node}
    primitives = [primitive for index in selected_meshes for primitive in document["meshes"][index].get("primitives", [])]
    scenes = document.get("scenes", [])
    selected_scene = scenes[document.get("scene", 0)] if scenes else {}
    variant_definitions = document.get("extensions", {}).get("KHR_materials_variants", {}).get("variants", [])
    environment_index = selected_scene.get("extensions", {}).get("EXT_lights_image_based", {}).get("light")
    environment = (document.get("extensions", {}).get("EXT_lights_image_based", {}).get("lights", [])[environment_index]
                   if environment_index is not None else {})
    return {
        "path": relative.as_posix(), "model": relative.parts[0],
        "variant": relative.parts[1] if len(relative.parts) > 2 else "(root)",
        "source_sha256": digest(path), "document_bytes": path.stat().st_size,
        "extensions_required": sorted(required), "extensions_used": sorted(used),
        "features": sorted(features),
        "source_counts": {
            "selected_nodes": len(nodes), "meshes": len(document.get("meshes", [])),
            "materials": len(document.get("materials", [])), "images": len(document.get("images", [])),
            "skins": len(document.get("skins", [])), "animations": len(document.get("animations", [])),
            "animation_channels": sum(len(animation.get("channels", [])) for animation in document.get("animations", [])),
            "morph_primitives": sum(bool(primitive.get("targets")) for primitive in primitives),
            "skinned_primitives": sum("JOINTS_0" in primitive.get("attributes", {}) for primitive in primitives),
            "camera_instances": sum("camera" in node for node in nodes),
            "light_instances": sum("KHR_lights_punctual" in node.get("extensions", {}) for node in nodes),
            "environment_instances": int("EXT_lights_image_based" in selected_scene.get("extensions", {})),
            "material_variant_definitions": len(variant_definitions) * len(selected_meshes),
            "material_variant_mappings": sum(len(mapping.get("variants", [])) for primitive in primitives
                                                for mapping in primitive.get("extensions", {}).get("KHR_materials_variants", {}).get("mappings", [])),
            "image_based_mips": len(environment.get("specularImages", [])),
            "image_based_sh_coefficients": len(environment.get("irradianceCoefficients", [])),
        },
        "import": {"status": "not_run"}, "native_roundtrip": {"status": "not_run"},
        "render_verification": {"status": "not_run"},
        "runtime_verification": {"status": "not_run"},
        "semantic_verification": {"status": "not_run", "required_checks": sorted(features | used),
                                  "features": semantic_obligations(features, used)},
    }


def git_output(root, *arguments):
    result = subprocess.run(["git", "-C", str(root), *arguments], capture_output=True, text=True, timeout=60)
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or "Could not inspect the corpus revision")
    return result.stdout.strip()


def inventory(corpus, revision, allow_dirty=False, unversioned=False):
    models = corpus / "Models"
    if not models.is_dir():
        raise ValueError("--corpus must contain the official Models directory")
    actual = None if unversioned else git_output(corpus, "rev-parse", "HEAD")
    status = None if unversioned else git_output(corpus, "status", "--porcelain", "--untracked-files=all")
    if not unversioned and actual != revision:
        raise ValueError(f"Corpus revision {actual} differs from pin {revision}; select a reviewed --revision explicitly")
    if status and not allow_dirty:
        raise ValueError("The corpus is modified; restore the reviewed snapshot or use --allow-dirty for an unpinned experiment")
    paths = sorted(path for path in models.rglob("*") if path.suffix.lower() in (".gltf", ".glb") and path.is_file())
    if not paths:
        raise ValueError("No .gltf or .glb sample documents found")
    records = []
    for path in paths:
        try:
            records.append(inspect_document(path, models))
        except (OSError, ValueError, KeyError, TypeError, IndexError) as error:
            records.append({"path": path.relative_to(models).as_posix(), "inventory_error": str(error)})
    feature_models, feature_assets = defaultdict(set), Counter()
    extension_models, required_models = defaultdict(set), defaultdict(set)
    extension_assets, required_assets = Counter(), Counter()
    for record in records:
        for feature in record.get("features", []) + ["extension:" + name for name in record.get("extensions_used", [])]:
            feature_models[feature].add(record["model"])
            feature_assets[feature] += 1
        for name in record.get("extensions_used", []):
            extension_models[name].add(record["model"])
            extension_assets[name] += 1
        for name in record.get("extensions_required", []):
            required_models[name].add(record["model"])
            required_assets[name] += 1
    return {
        "schema_version": 1, "created_utc": datetime.now(timezone.utc).isoformat(),
        "corpus": {"url": CORPUS_URL, "path": str(corpus), "expected_revision": revision,
                   "actual_revision": actual, "clean": status == "" if status is not None else None,
                   "pinned": actual == revision and status == "", "uncommitted_status": status},
        "inventory": {"models": len({record.get("model") for record in records if "model" in record}),
                      "documents": len(paths), "errors": sum("inventory_error" in record for record in records),
                      "variants": dict(sorted(Counter(record.get("variant", "invalid") for record in records).items())),
                      "features": {feature: {"models": len(feature_models[feature]), "documents": feature_assets[feature],
                                            "examples": sorted(feature_models[feature])[:12]}
                                   for feature in sorted(feature_models)},
                      "extensions": {name: {"documents": extension_assets[name], "required_documents": required_assets[name],
                                            "models": sorted(extension_models[name]), "required_models": sorted(required_models[name])}
                                     for name in sorted(extension_models)}},
        "results": records,
        "acceptance": "Import and round-trip successes do not establish render, animation, deformation, or extension correctness.",
    }


def save_report(report, output):
    temporary = output / "report.pending.json"
    temporary.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    temporary.replace(output / "report.json")


def execute(command, directory, name, timeout, environment):
    log = directory / f"{name}.log"
    started = time.monotonic()
    with log.open("wb") as stream:
        try:
            result = subprocess.run([str(item) for item in command], stdout=stream, stderr=subprocess.STDOUT,
                                    timeout=timeout, env=environment, check=False)
            status = "passed" if result.returncode == 0 else "failed"
            code = result.returncode
        except subprocess.TimeoutExpired:
            status, code = "timeout", None
    return {"status": status, "exit_code": code, "seconds": round(time.monotonic() - started, 3),
            "command": [str(item) for item in command], "log": str(log)}


def native_summary(project, imported_id):
    kinds = Counter()
    animations, skins, channels = 0, 0, 0
    variant_definitions, variant_mappings, ibl_mips, ibl_sh = 0, 0, 0, 0
    composition = None
    for _, asset in fixture_io.documents(project):
        kinds[asset["kind"]] += 1
        if asset["kind"] == "animation_set":
            payload = asset["payload"]
            animations += len(payload["clips"])
            skins += len(payload["skins"])
            channels += sum(len(clip["tracks"]) for clip in payload["clips"])
        if asset["kind"] == "static_mesh":
            variants = asset["payload"].get("material_variants", [])
            variant_definitions += len(variants)
            variant_mappings += sum(len(variant["materials"]) for variant in variants)
        if asset["kind"] == "environment_texture":
            environment = asset["payload"].get("image_based", {})
            ibl_mips += len(environment.get("radiance_mips", []))
            ibl_sh += len(environment.get("irradiance_coefficients", []))
        if asset["id"] == imported_id:
            composition = asset
    if composition is None or composition["kind"] != "scene":
        raise ValueError("Import did not publish a native Scene with the reported ID")
    entities = composition["payload"]["graph"]["entities"]
    return {"assets_by_kind": dict(kinds), "composition_entities": len(entities),
            "animations": animations, "skins": skins, "animation_channels": channels,
            "material_variant_definitions": variant_definitions, "material_variant_mappings": variant_mappings,
            "image_based_mips": ibl_mips, "image_based_sh_coefficients": ibl_sh,
            "camera_instances": sum("camera" in entity.get("components", {}) for entity in entities),
            "light_instances": sum("light" in entity.get("components", {}) for entity in entities),
            "environment_instances": sum("environment" in entity.get("components", {}) for entity in entities)}


def run_sample(record, index, args, report):
    folder = args.output / "samples" / f"{index:04d}-{record['model']}-{record['source_sha256'][:12]}"
    folder.mkdir(parents=True)
    project = folder / "Project" / "Sample.tproject"
    environment = dict(os.environ, LOCALAPPDATA=str(folder / "Profile"))
    initialized = execute([args.exe, "--project", project, "--init-project", record["model"]],
                          folder, "initialize", args.timeout, environment)
    record["initialization"] = initialized
    if initialized["status"] != "passed":
        record["import"] = {"status": "blocked", "reason": "Project initialization failed"}
        return
    source = args.corpus / "Models" / record["path"]
    record["import"] = execute([args.exe, "--project", project, "--import-asset", source, "--list-assets"],
                               folder, "import", args.timeout, environment)
    if record["import"]["status"] != "passed":
        return
    text = Path(record["import"]["log"]).read_text(encoding="utf-8", errors="replace")
    identifiers = re.findall(r"^imported\t([0-9a-f-]+)\r?$", text, re.MULTILINE)
    try:
        if len(identifiers) != 1:
            raise ValueError("Expected exactly one imported Scene ID")
        record["native_artifacts"] = native_summary(project, identifiers[0])
        source_counts = record["source_counts"]
        count_features = ("camera_instances", "light_instances", "environment_instances", "animations", "skins", "animation_channels",
                          "material_variant_definitions", "material_variant_mappings", "image_based_mips", "image_based_sh_coefficients")
        missing = [feature for feature in count_features
                   if record["native_artifacts"][feature] != source_counts[feature]]
        record["source_feature_retention"] = {"status": "failed" if missing else "passed", "count_mismatches": missing,
                                              "checked_counts": list(count_features),
                                              "scope": "Native optical/animation/skin counts, named variant mappings and authored IBL mip/SH counts; no rendered-semantic assertion"}
        if args.phase == "roundtrip":
            level = project.parent / "Content" / "Scenes" / "Imported.tscene"
            placed = execute([args.exe, "--project", project, "--place-asset", identifiers[0], "--save-scene", level],
                             folder, "place", args.timeout, environment)
            record["placement"] = placed
            if placed["status"] == "passed":
                record["native_roundtrip"] = execute([args.exe, "--open", level, "--list-entities"],
                                                     folder, "reopen", args.timeout, environment)
            else:
                record["native_roundtrip"] = {"status": "blocked", "reason": "Composition placement failed"}
        probe_selected = args.probe_exe and (not args.probe_model or any(fnmatch.fnmatchcase(record["model"], pattern) for pattern in args.probe_model))
        if probe_selected:
            probe_report = folder / "runtime.json"
            probe = [args.probe_exe] if not args.runtime_probe else [args.exe, "--gltf-runtime-probe"]
            execution = execute([*probe, project, identifiers[0], probe_report], folder, "runtime", args.timeout, environment)
            record["runtime_verification"] = execution
            if probe_report.is_file():
                details = json.loads(probe_report.read_text(encoding="utf-8"))
                record["runtime_verification"]["report"] = details
                if details.get("status") != "passed":
                    record["runtime_verification"]["status"] = "failed"
                else:
                    for feature in ("morph_primitives", "skinned_primitives"):
                        record["source_feature_retention"]["checked_counts"].append(feature)
                        if details["retained"][feature] != source_counts[feature]:
                            record["source_feature_retention"]["count_mismatches"].append(feature)
                            record["source_feature_retention"]["status"] = "failed"
            elif execution["status"] == "passed":
                record["runtime_verification"].update(status="failed", reason="The CPU probe did not produce its JSON report")
        succeeded = ((args.phase == "import" or record["native_roundtrip"]["status"] == "passed")
                     and record["source_feature_retention"]["status"] == "passed"
                     and (not probe_selected or record["runtime_verification"]["status"] == "passed"))
        if succeeded and not args.keep_projects:
            shutil.rmtree(project.parent)
            shutil.rmtree(folder / "Profile", ignore_errors=True)
            record["native_artifacts"]["project_retained"] = False
        else:
            record["native_artifacts"].update(project_retained=True, project=str(project))
    except (OSError, ValueError, KeyError, TypeError) as error:
        record["native_roundtrip"] = {"status": "failed", "reason": str(error)}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="A new directory for reports and isolated projects")
    parser.add_argument("--revision", default=CORPUS_REVISION)
    parser.add_argument("--allow-dirty", action="store_true")
    parser.add_argument("--unversioned-fixture", action="store_true", help="Synthetic test fixtures only; marks the result unpinned")
    parser.add_argument("--exe", type=Path, help="Native TajsEngine executable; omitted for inventory only")
    probe = parser.add_mutually_exclusive_group()
    probe.add_argument("--runtime-probe", action="store_true", help="Run native CPU pose and semantic checks through TajsEngine")
    probe.add_argument("--probe-exe", type=Path, help="Standalone probe for validating historical builds")
    parser.add_argument("--probe-model", action="append", default=[], help="Model glob to limit CPU probes; defaults to every selected model")
    parser.add_argument("--phase", choices=("import", "roundtrip"), default="roundtrip")
    parser.add_argument("--model", action="append", default=[], help="Case-sensitive model glob; may repeat")
    parser.add_argument("--variant", action="append", default=[], help="Case-sensitive variant glob; may repeat")
    parser.add_argument("--limit", type=int)
    parser.add_argument("--timeout", type=float, default=180)
    parser.add_argument("--keep-projects", action="store_true")
    args = parser.parse_args(argv)
    if not re.fullmatch(r"[0-9a-f]{40}", args.revision) or args.timeout <= 0 or (args.limit is not None and args.limit <= 0):
        parser.error("Revision must be a full lowercase SHA-1; timeout and limit must be positive")
    args.corpus = args.corpus.resolve(strict=True)
    args.output = args.output.resolve()
    if args.output == args.corpus or args.corpus in args.output.parents:
        parser.error("Validation output must be outside the source corpus")
    if args.exe:
        args.exe = args.exe.resolve(strict=True)
    if (args.probe_exe or args.runtime_probe) and not args.exe:
        parser.error("Runtime probes require --exe to create native projects")
    if args.runtime_probe:
        args.probe_exe = args.exe
    elif args.probe_exe:
        args.probe_exe = args.probe_exe.resolve(strict=True)
    report = inventory(args.corpus, args.revision, args.allow_dirty, args.unversioned_fixture)
    selected = [record for record in report["results"] if "inventory_error" not in record
                and (not args.model or any(fnmatch.fnmatchcase(record["model"], pattern) for pattern in args.model))
                and (not args.variant or any(fnmatch.fnmatchcase(record["variant"], pattern) for pattern in args.variant))]
    if args.limit:
        selected = selected[:args.limit]
    report["selection"] = {"models": args.model, "variants": args.variant, "limit": args.limit, "documents": len(selected)}
    if not selected:
        raise ValueError("No corpus documents matched the requested selection")
    args.output.mkdir(parents=True, exist_ok=False)
    save_report(report, args.output)
    if args.exe:
        report["executable"] = {"path": str(args.exe), "sha256": digest(args.exe)}
        if args.probe_exe:
            report["runtime_probe"] = {"path": str(args.probe_exe), "sha256": digest(args.probe_exe), "models": args.probe_model}
        for index, record in enumerate(selected, 1):
            print(f"[{index}/{len(selected)}] {record['path']}", flush=True)
            run_sample(record, index, args, report)
            save_report(report, args.output)
    report["summary"] = {
        "selected": len(selected), "inventory_errors": report["inventory"]["errors"],
        "imports": dict(Counter(record["import"]["status"] for record in selected)),
        "native_roundtrips": dict(Counter(record["native_roundtrip"]["status"] for record in selected)),
        "cpu_runtime_probes": dict(Counter(record["runtime_verification"]["status"] for record in selected)),
        "retention_failures": sum(record.get("source_feature_retention", {}).get("status") == "failed" for record in selected),
        "render_verified": 0, "semantic_verified": 0,
    }
    save_report(report, args.output)
    print(json.dumps(report["summary"], indent=2))
    print(f"Report: {args.output / 'report.json'}")
    failed = report["inventory"]["errors"] or report["summary"]["retention_failures"]
    if args.exe:
        failed |= any(record["import"]["status"] != "passed" or
                      (args.phase == "roundtrip" and record["native_roundtrip"]["status"] != "passed") or
                      record["runtime_verification"]["status"] in ("failed", "timeout") for record in selected)
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError) as failure:
        print(f"glTF corpus validation failed: {failure}", file=sys.stderr)
        sys.exit(2)
