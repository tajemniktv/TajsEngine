"""Exercise concrete Project Settings, reset controls, and the temporary Path Reference switch."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import project_catalog as fixture_io
from pathlib import Path
import subprocess
import time


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [str(value)]))


def setting(key):
    return f"project.render.{key}"


def assert_value(key, value):
    return f"assert\t{setting(key)}.value\tvalue\t{value}"


def choose(key, choice):
    return [perform(setting(key) + ".value"), perform(setting(key) + ".choice." + choice)]


def category(index):
    return perform(f"project.settings.group.{index}")


def open_settings():
    return [perform("status.save"), perform("command.646.menu")]


def output(index):
    query = {2: "Final lighting", 4: "Camera depth", 5: "Surface normals", 12: "Path reference"}[index]
    return [perform("command.608"), perform("menu.search", "set-value", query), perform(f"output.{index}")]


def sha(path):
    if path.suffix.lower() in (".tasset", ".tscene", ".tproject"):
        return hashlib.sha256(fixture_io.read(path)).hexdigest()
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="New isolated artifact directory")
    parser.add_argument("--timeout", type=float, default=160)
    args = parser.parse_args()
    args.exe = args.exe.resolve(strict=True)
    args.output = args.output.resolve()
    if args.timeout <= 0:
        parser.error("Timeout must be positive")
    args.output.mkdir(parents=True, exist_ok=False)
    project = args.output / "Project" / "Settings.tproject"
    environment = dict(os.environ, LOCALAPPDATA=str(args.output / "Profile"),
                       TAJSENGINE_DERIVED_DATA=str(args.output / "DerivedData"))
    report = {"status": "running", "exe": str(args.exe), "exe_sha256": sha(args.exe),
              "backend": "hardware", "sessions": []}

    def run(name, *arguments):
        log = args.output / f"{name}.log"
        command = [str(args.exe), *(str(value) for value in arguments)]
        started = time.perf_counter()
        with log.open("wb") as stream:
            result = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT,
                                    env=environment, timeout=args.timeout)
        record = {"name": name, "command": command, "log": str(log), "exit_code": result.returncode,
                  "seconds": round(time.perf_counter() - started, 3)}
        report["sessions"].append(record)
        if result.returncode:
            raise RuntimeError(f"{name} exited {result.returncode}; see {log}")
        return log

    def editor(name, steps):
        script = args.output / f"{name}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        log = run(name, "--open", project, "--ui-script", script)
        events = [json.loads(line) for line in log.read_text(encoding="utf-8", errors="replace").splitlines()
                  if line.startswith('{"op":')]
        if not any(event["op"] == "complete" for event in events):
            raise RuntimeError(f"{name} did not complete its UI script")
        report["sessions"][-1].update(script=str(script), script_sha256=sha(script), log_sha256=sha(log))
        return {event["label"]: event for event in events if event["op"] == "snapshot"}

    try:
        run("initialize", "--project", project, "--init-project", "Project settings validation")
        level = project.parent / "Content" / "Scenes" / "Main.tscene"
        original_level = sha(level)
        snapshots = editor("edit-save", [
            perform("title.preferences"),
            "assert	document.tab.2	label	Settings",
            "assert-missing	project.settings.search",
            perform("settings.tab.project"),
            "assert	document.tab.2	label	Settings",
            "assert-missing	document.tab.3",
            "assert-missing	project.settings.save",
            *[f"assert-missing\tproject.settings.{name}" for name in (
                "active_layer", "layer", "activate", "profile_name", "add_profile", "rename_profile", "remove_profile")],
            category(8),
            assert_value("exposure_ev", "0"),
            "assert-missing\tproject.render.exposure_ev.reset",
            perform(setting("exposure_ev") + ".value", "set-value", "2"),
            assert_value("exposure_ev", "2"),
            "assert	status.save	label	Unsaved (1)",
            "assert\tproject.render.exposure_ev.reset\tlabel\tReset Exposure",
            "snapshot\tmodified exposure",
            perform(setting("exposure_ev") + ".reset"),
            assert_value("exposure_ev", "0"),
            "assert-missing\tproject.render.exposure_ev.reset",
            perform("status.save"), perform("command.109.menu"),
            assert_value("exposure_ev", "2"),
            "assert\tproject.render.exposure_ev.reset\trole\tbutton",
            perform("status.save"), perform("command.110.menu"),
            assert_value("exposure_ev", "0"),
            perform(setting("exposure_ev") + ".value", "set-value", "0"),
            "assert-missing\tproject.render.exposure_ev.reset",
            "snapshot\tdefault exposure",
            perform(setting("exposure_ev") + ".value", "set-value", "1.5"),
            category(1),
            *choose("shadow_filter", "contact_hardening"),
            *choose("shadow_method", "ray_traced"),
            "assert\tproject.render.shadow_filter.inactive\trole\tlabel",
            "assert\tproject.render.shadow_filter.value\tlabel\tContact hardening",
            *choose("shadow_method", "shadow_maps"),
            "assert-missing\tproject.render.shadow_filter.inactive",
            category(0),
            "assert\tproject.render.primary_visibility.value\tlabel\tRasterization",
            *choose("primary_visibility", "software_ray"),
            "assert\tproject.render.primary_visibility.value\tlabel\tRay Tracing",
            "assert\tproject.render.primary_visibility.reset\trole\tbutton",
            "assert-missing\tproject.render.opaque_shading.value",
            perform(setting("primary_visibility") + ".reset"),
            "assert\tproject.render.primary_visibility.value\tlabel\tRasterization",
            "assert-missing\tproject.render.opaque_shading.value",
            category(9),
            "assert\tproject.render.ray_build_method.inactive\trole\tlabel",
            *choose("ray_build_method", "binned_sah"),
            assert_value("gpu_binary_bvh", "On"),
            perform(setting("gpu_binary_bvh") + ".value"),
            assert_value("gpu_binary_bvh", "Off"),
            *choose("ray_traversal", "wide4"),
            *choose("ray_traversal", "compressed8"),
            *choose("ray_instance_builder", "morton"),
            assert_value("ray_instance_rebuild_enabled", "Off"),
            perform(setting("ray_instance_rebuild_percent") + ".value", "set-value", "75"),
            assert_value("ray_instance_rebuild_percent", "75"),
            perform(setting("async_software_blas") + ".value"),
            assert_value("async_software_blas", "On"),
            category(4),
            *choose("ao_method", "ray_traced"),
            category(9),
            "assert-missing\tproject.render.ray_build_method.inactive",
            "assert\tproject.render.ray_build_method.value\tlabel\tBinned SAH",
            "assert\tproject.render.ray_traversal.value\tlabel\tCompressed BVH8 (96 B)",
            "assert\tproject.render.ray_instance_builder.value\tlabel\tMorton order",
            "assert-missing\tproject.render.gpu_binary_bvh.inactive",
            *choose("ray_traversal", "wide4"),
            "assert\tproject.render.gpu_binary_bvh.inactive\trole\tlabel",
            *choose("ray_traversal", "binary"),
            "assert-missing\tproject.render.gpu_binary_bvh.inactive",
            assert_value("gpu_binary_bvh", "Off"),
            *choose("ray_traversal", "compressed8"),
            "assert\tproject.render.ray_instance_rebuild_percent.inactive\trole\tlabel",
            perform(setting("ray_instance_rebuild_enabled") + ".value"),
            assert_value("ray_instance_rebuild_enabled", "On"),
            assert_value("ray_instance_rebuild_percent", "75"),
            "assert-missing\tproject.render.ray_instance_rebuild_percent.inactive",
            perform(setting("split_ray_triangles") + ".value"),
            assert_value("split_ray_triangles", "On"),
            "assert-missing\tproject.render.split_ray_triangles.inactive",
            "snapshot\tactive ray settings",
            *choose("light_selection", "receiver_clusters"),
            perform(setting("split_material_resolve") + ".value"),
            assert_value("split_material_resolve", "On"),
            perform(setting("secondary_hits") + ".value"),
            perform(setting("secondary_entries") + ".value", "set-value", "8192"),
            perform(setting("secondary_measure") + ".value"),
            perform(setting("secondary_hits") + ".value"),
            assert_value("secondary_hits", "Off"),
            category(4),
            perform(setting("ao_enabled") + ".value"),
            assert_value("ao_enabled", "Off"),
            "assert\tproject.render.ao_method.value\tlabel\tRay Tracing",
            "assert\tproject.render.ao_method.inactive\trole\tlabel",
            perform("project.settings.modified"),
            "assert-missing\tproject.render.ao_radius_m.value",
            perform(setting("ao_method") + ".reset"),
            "assert-missing\tproject.render.ao_method.value",
            perform("status.save"), perform("command.109.menu"),
            "assert\tproject.render.ao_method.value\tlabel\tRay Tracing",
            "assert\tproject.render.ao_method.inactive\trole\tlabel",
            perform("project.settings.modified"),
            perform(setting("ao_enabled") + ".value"),
            assert_value("ao_enabled", "On"),
            "assert-missing\tproject.render.ao_method.inactive",
            "assert\tproject.render.ao_method.value\tlabel\tRay Tracing",
            perform(setting("ao_enabled") + ".value"),
            category(5),
            perform(setting("path_sample_limit") + ".value", "set-value", "3"),
            perform(setting("path_max_bounces") + ".value", "set-value", "1"),
            perform(setting("path_samples_per_frame") + ".value", "set-value", "2"),
            perform(setting("path_denoise") + ".value"),
            category(13),
            perform(setting("reference_sample_limit") + ".value", "set-value", "4"),
            perform(setting("reference_max_bounces") + ".value", "set-value", "2"),
            perform(setting("reference_seed") + ".value", "set-value", "42"),
            perform("status.save"), perform("command.101.menu"),
            "assert	status.save	label	Saved",
            "snapshot\tsaved settings",
        ])
        nodes = {node["id"]: node for node in snapshots["modified exposure"]["nodes"]}
        reset = nodes[setting("exposure_ev") + ".reset"]["bounds"]
        label = nodes[setting("exposure_ev") + ".label"]["bounds"]
        value = nodes[setting("exposure_ev") + ".value"]["bounds"]
        if not (reset[2] > 0 and reset[0] + reset[2] <= label[0] and label[2] > 0 and
                label[0] + label[2] <= value[0]):
            raise RuntimeError("Reset, label and value must have separate bounds, with reset on the left")
        rays = {node["id"]: node for node in snapshots["active ray settings"]["nodes"]}
        for key in ("ray_build_method", "ray_traversal", "ray_instance_builder", "ray_instance_rebuild_percent"):
            field = rays[setting(key) + ".value"]["bounds"]
            detail = rays.get(setting(key) + ".description")
            if detail and (not detail["label"] or field[0] + field[2] > detail["bounds"][0]):
                raise RuntimeError(f"Rendering description overlaps the control for {key}")
        for event in snapshots.values():
            if any(node["id"].startswith("project.render.") and node["id"].endswith((".scope", ".override"))
                   for node in event["nodes"]):
                raise RuntimeError("Project Settings still exposes a layer/override row")
        saved = json.loads(fixture_io.read(project))
        expected = {"shadow_method": "shadow_maps", "shadow_filter": "contact_hardening", "exposure_ev": 1.5, "primary_visibility": "raster",
                    "ray_build_method": "binned_sah", "ray_traversal": "compressed8", "async_software_blas": True,
                    "ray_instance_builder": "morton", "ray_instance_rebuild_enabled": True, "ray_instance_rebuild_percent": 75,
                    "gpu_binary_bvh": False, "light_selection": "receiver_clusters", "split_material_resolve": True,
                    "secondary_hits": False, "secondary_entries": 8192, "secondary_measure": True,
                    "split_ray_triangles": True,
                    "ao_enabled": False, "ao_method": "ray_traced", "lighting_transport": "composable",
                    "path_sample_limit": 3, "path_max_bounces": 1, "path_samples_per_frame": 2,
                    "path_denoise": True, "path_continuous": False,
                    "reference_sample_limit": 4, "reference_max_bounces": 2, "reference_seed": 42}
        if "opaque_shading" in saved["render_settings"] or any(saved["render_settings"].get(key) != value for key, value in expected.items()):
            raise RuntimeError(f"Saved settings differ from the actual UI edits: {saved}")
        if any(key in saved for key in ("render_defaults", "quality_profiles", "quality_profile")):
            raise RuntimeError("New project settings retained obsolete profile data")
        saved_hash = sha(project)
        editor("reference-switch", [
            *output(5),
            "assert\tcommand.608\tvalue\tSurface normals",
            *output(12),
            "assert\tcommand.608\tvalue\tPath reference",
            "wait-for\tviewport.samples\tlabel\t4 spp",
            perform("command.608"),
            "assert\toutput.12\tlabel\t✓ Path reference",
            "snapshot\treference enabled",
            perform("output.12"),
            "assert\tcommand.608\tvalue\tSurface normals",
            *output(12),
            "wait-for\tviewport.samples\tlabel\t4 spp",
            *output(4),
            "assert\tcommand.608\tvalue\tCamera depth",
            *output(12),
            "wait-for\tviewport.samples\tlabel\t4 spp",
            *output(12),
            "assert\tcommand.608\tvalue\tCamera depth",
            *output(2),
            "assert\tcommand.608\tvalue\tFinal lighting",
            "snapshot\tnormal output restored",
        ])
        if sha(project) != saved_hash or sha(level) != original_level:
            raise RuntimeError("The Reference output switch modified project or Scene authoring")
        editor("reopen", [
            *open_settings(), category(1),
            "assert\tproject.render.shadow_method.value\tlabel\tShadow maps",
            "assert\tproject.render.shadow_filter.value\tlabel\tContact hardening",
            category(8),
            assert_value("exposure_ev", "1.5"),
            "assert\tproject.render.exposure_ev.reset\trole\tbutton",
            category(0),
            "assert\tproject.render.primary_visibility.value\tlabel\tRasterization",
            "assert-missing\tproject.render.opaque_shading.value",
            category(9),
            "assert\tproject.render.ray_build_method.inactive\trole\tlabel",
            "assert\tproject.render.ray_build_method.value\tlabel\tBinned SAH",
            "assert\tproject.render.ray_traversal.value\tlabel\tCompressed BVH8 (96 B)",
            "assert\tproject.render.ray_instance_builder.value\tlabel\tMorton order",
            assert_value("ray_instance_rebuild_enabled", "On"),
            assert_value("ray_instance_rebuild_percent", "75"),
            assert_value("split_ray_triangles", "On"),
            assert_value("gpu_binary_bvh", "Off"),
            assert_value("split_material_resolve", "On"),
            assert_value("secondary_hits", "Off"),
            assert_value("secondary_entries", "8192"),
            assert_value("secondary_measure", "On"),
            # Composable lighting has no active ray provider on reopen. Its
            # shared inactive heading applies to all of the following controls.
            "assert\tproject.render.ray_build_method.inactive\trole\tlabel",
            assert_value("async_software_blas", "On"),
            category(4),
            assert_value("ao_enabled", "Off"),
            "assert\tproject.render.ao_method.value\tlabel\tRay Tracing",
            category(5),
            assert_value("path_sample_limit", "3"),
            assert_value("path_max_bounces", "1"),
            assert_value("path_samples_per_frame", "2"),
            assert_value("path_denoise", "On"),
            category(13),
            assert_value("reference_sample_limit", "4"),
            assert_value("reference_max_bounces", "2"),
            assert_value("reference_seed", "42"),
            "snapshot\treopened settings",
        ])
        if sha(project) != saved_hash or sha(level) != original_level:
            raise RuntimeError("Reopening settings modified saved authoring")
        report.update(status="passed", saved_settings=expected, project_sha256=saved_hash,
                      level_sha256=original_level, reset_bounds=reset, label_bounds=label, value_bounds=value,
                      authoring_preserved_during_reference=True)
    except Exception as error:
        report.update(status="failed", error=str(error))
        raise
    finally:
        (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({key: value for key, value in report.items() if key != "sessions"}, indent=2))


if __name__ == "__main__":
    main()
