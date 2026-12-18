"""Exercise path controls, settled viewport reuse, and probe/TAA refinement in the Windows editor."""

import project_fixture as fixture_io
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def menu_command(action):
    return [perform("status.save"), perform(f"command.{action}.menu")]


def path_settings():
    return [*menu_command(646), perform("project.settings.group.5")]


def configure(**settings):
    command = [args.exe, "--project", project]
    for key, value in settings.items():
        command += ["--set-render-setting", key, str(value).lower()]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", timeout=50,
                            env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")))
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, "--ui-script", script],
                                env=dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}")),
                                stdout=log, stderr=subprocess.STDOUT, timeout=160)
    text = output.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        lines = [line for line in text.splitlines() if not line.startswith('{"op":"snapshot"')]
        print("\n".join(lines[-16:])[-7000:], flush=True)
        result.check_returncode()
    events = [json.loads(line) for line in text.splitlines() if line.startswith('{"op":')]
    assert any(event["op"] == "complete" for event in events), output
    return {event["label"]: event for event in events if event["op"] == "snapshot"}


def viewport_bounds(event):
    return next(node["bounds"] for node in event["nodes"] if node["id"] == "viewport.image")


def popup_reuse(label, current_output=2):
    return [
        "remember\tsettled_frames\tscene_frames",
        "remember\tsettled_samples\tpath_samples",
        f"snapshot\t{label} before popup",
        perform("command.608"),
        "assert\tmenu.viewport\trole\tmenu",
        "wait\t500",
        "assert-state\tscene_frames\teq\t$settled_frames",
        "assert-state\tpath_samples\teq\t$settled_samples",
        f"snapshot\t{label} with popup",
        # The Outliner lies outside the Output popup; its backdrop consumes this click.
        "click\toutliner.entities",
        "assert-missing\tmenu.viewport",
        "assert-state\tscene_frames\teq\t$settled_frames",
        perform("command.608"), ("key\tEscape" if current_output == 12 else perform(f"output.{current_output}")),
        "assert-state\tscene_frames\teq\t$settled_frames",
        "assert-state\tpath_samples\teq\t$settled_samples",
    ]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-renderer-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
project = run / "Project" / "Renderer.tproject"
initialized = subprocess.run([args.exe, "--project", project, "--init-project", "Renderer authoring"],
                             env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                             capture_output=True, text=True, encoding="utf-8", timeout=50)
if initialized.returncode:
    raise RuntimeError(initialized.stdout + initialized.stderr)
level = json.loads(fixture_io.read(project.parent / "Content" / "Scenes" / "Main.tscene"))
entities = level["payload"]["graph"]["entities"]
assert len(entities) >= 2, level

configure(lighting_transport="path", path_sample_limit=5, path_samples_per_frame=2, path_max_bounces=1,
          reference_sample_limit=3, reference_samples_per_frame=1, reference_max_bounces=2, reference_continuous=False,
          path_continuous=False, path_denoise=False, ao_enabled=False,
          diffuse_indirect="environment", reconstruction_enabled=False)
snapshots = execute("path-controls-and-reuse", [
    "wait-for\tviewport.samples\tlabel\t5 spp",
    "assert-state\tpath_samples\teq\t5",
    "assert\tviewport.samples\tlabel\t5 spp",
    *popup_reuse("Path Lighting"),
    perform(f"outliner.entity.{entities[0]['id']}"),
    perform(f"outliner.entity.{entities[1]['id']}"),
    "assert-state\tscene_frames\teq\t$settled_frames",
    "assert-state\tpath_samples\teq\t$settled_samples",
    *path_settings(),
    "assert\tproject.settings.group.5\tlabel\tPath transport",
    "assert\tproject.render.path_sample_limit.label\tlabel\tTarget samples per pixel (SPP)",
    "assert\tproject.render.path_samples_per_frame.label\tlabel\tSamples per pixel per frame (SPP/frame)",
    "assert\tproject.render.path_sample_limit.value\tvalue\t5",
    "assert\tproject.render.path_samples_per_frame.value\tvalue\t2",
    "assert\tproject.render.path_denoise.value\tvalue\tOff",
    "assert\tproject.render.path_continuous.value\tvalue\tOff",
    perform("project.render.path_samples_per_frame.value", "set-value", "0.25"),
    perform("project.render.path_max_bounces.value", "set-value", "24"),
    perform("project.render.path_sample_limit.value", "set-value", "7"),
    perform("project.render.path_denoise.value"),
    *menu_command(101),
    perform("document.tab.1"),
    "wait-for\tviewport.samples\tlabel\t7 spp",
    "assert-state\tpath_samples\teq\t7",
    "assert\tviewport.samples\tlabel\t7 spp",
    *path_settings(),
    perform("project.render.path_continuous.value"),
    perform("document.tab.1"),
    "wait-state\tpath_samples\tgt\t7",
    "assert-state\tpath_samples\tgt\t7",
    "remember\tcontinuous_samples\tpath_samples",
    "wait-state\tpath_samples\tgt\t$continuous_samples",
    "assert-state\tpath_samples\tgt\t$continuous_samples",
    *path_settings(),
    perform("project.render.path_continuous.value"),
    *menu_command(101),
    "remember\tstopped_frames\tscene_frames",
    perform("document.tab.1"),
    "wait-state\tscene_frames\tgt\t$stopped_frames",
    # A finite target must never inherit an oversampled continuous mean.
    "wait-state\tpath_samples\tge\t7",
    "assert-state\tpath_samples\teq\t7",
    *popup_reuse("Stopped continuous path"),
    perform("command.608"), perform("output.12"),
    "wait-for\tviewport.samples\tlabel\t3 spp",
    "assert-state\tpath_samples\teq\t3",
    "assert\tviewport.samples\tlabel\t3 spp",
    *popup_reuse("Independent Path Reference", current_output=12),
    *menu_command(646), perform("project.settings.group.13"),
    "assert\tproject.render.reference_sample_limit.value\tvalue\t3",
    perform("project.render.reference_seed.value", "set-value", "42"),
    perform("project.render.reference_sample_limit.value", "set-value", "4"),
    *menu_command(101),
])
for label in ["Path Lighting", "Stopped continuous path", "Independent Path Reference"]:
    before = snapshots[f"{label} before popup"]
    opened = snapshots[f"{label} with popup"]
    assert viewport_bounds(before) == viewport_bounds(opened), (label, viewport_bounds(before), viewport_bounds(opened))
    assert before["scene_frames"] == opened["scene_frames"] and before["path_samples"] == opened["path_samples"], label
    assert opened["presented"] > before["presented"], label
saved = json.loads(fixture_io.read(project))["render_settings"]
assert saved["reference_sample_limit"] == 4 and saved["reference_seed"] == 42, saved
assert saved["lighting_transport"] == "path" and saved["path_sample_limit"] == 7, saved
assert saved["path_samples_per_frame"] == 0.25 and saved["path_max_bounces"] == 24, saved
assert saved["path_denoise"] and saved["path_continuous"] is False, saved
print("PASS path controls: both modes expose sample progress; finite and continuous budgets work; settings save; settled popups and selection reuse the scene.", flush=True)

execute("reopen-path-settings", [
    "wait-for\tviewport.samples\tlabel\t7 spp",
    "assert-state\tpath_samples\teq\t7",
    *path_settings(),
    "assert\tproject.render.path_sample_limit.value\tvalue\t7",
    "assert\tproject.render.path_samples_per_frame.value\tvalue\t0.25",
    "assert\tproject.render.path_max_bounces.value\tvalue\t24",
    "assert\tproject.render.path_denoise.value\tvalue\tOn",
    "assert\tproject.render.path_continuous.value\tvalue\tOff",
])
print("PASS reopen: persisted sampling, denoising and continuous-mode settings remain editable.", flush=True)

configure(lighting_transport="path", reconstruction_enabled=True, reconstruction_method="fsr", frame_generation=True,
          path_sample_limit=4, path_samples_per_frame=0.5, path_max_bounces=1)
execute("path-fsr-bypass", [
    "wait-for\tviewport.samples\tlabel\t4 spp",
    "assert\tviewport.fallback\tlabel\tPath phases lack complete per-frame radiance and reactive coverage for temporal reconstruction and frame generation",
    "assert-state\tframe_generation_active\teq\t0",
])
configure(lighting_transport="composable", frame_generation=False, path_continuous=False, diffuse_indirect="probes", probe_updates_per_frame=64,
          reconstruction_method="taa")
snapshots = execute("probe-temporal-settle", [
    "snapshot\tProbe refinement started",
    "remember\trefinement_start_frames\tscene_frames",
    "wait-state\tprobes_pending\teq\t0",
    "wait-state\ttemporal_pending\teq\t0",
    "assert-state\tscene_frames\tgt\t$refinement_start_frames",
    "assert-state\tpath_samples\teq\t0",
    "remember\tsettled_frames\tscene_frames",
    "snapshot\tSettled probes and TAA before popup",
    perform("command.608"),
    "assert\tmenu.viewport\trole\tmenu",
    "wait-state\tscene_frames\tgt\t$settled_frames",
    "snapshot\tSettled probes and TAA with popup",
    "key\tEscape",
    "remember\tlive_frames\tscene_frames",
    "wait-state\tscene_frames\tgt\t$live_frames",
])
started = snapshots["Probe refinement started"]
assert started["probes_pending"] > 0 and started["temporal_pending"] and started["scene_frames"] > 0, started
assert viewport_bounds(snapshots["Settled probes and TAA before popup"]) == viewport_bounds(snapshots["Settled probes and TAA with popup"])
print("PASS refinement: bounded probe updates and temporal phases complete, then the viewport keeps rendering with and without a popup.", flush=True)

# The editor and capture host must resolve the same project against real view capabilities.
configure(lighting_transport="composable", reconstruction_enabled=False, shadow_method="shadow_maps", shadow_filter="filtered",
          diffuse_indirect="probes", ray_traversal="compressed8", path_sample_limit=3, path_max_bounces=2,
          static_mesh_lod_enabled=True, static_mesh_lod_error_pixels=0.25, mesh_paging_enabled=True, mesh_page_budget_kib=128,
          shadow_update_budget=7, probe_updates_per_frame=32, path_adaptive_budget=True, path_phase_target_ms=4,
          specular_indirect_enabled=True, specular_indirect="ray_traced", reflection_range_m=42)
quality = [*menu_command(646), perform("project.settings.group.12")]
controls = ["geometry_detail", "shadow_updates", "indirect_work"]
edits = [op for key in controls for op in (perform(f"project.render.{key}.value"),
                                           perform(f"project.render.{key}.choice.low"))]
execute("quality-save", [
    "wait-state\tscene_frames\tge\t2", *quality, *edits, perform("project.settings.group.3"),
    perform("project.render.specular_indirect_enabled.value"),
    "assert\tproject.render.specular_indirect_enabled.value\tvalue\tOff",
    "assert\tproject.render.specular_indirect.value\tlabel\tRay Tracing",
    *menu_command(101),
])
saved = json.loads(fixture_io.read(project))["render_settings"]
assert [saved[key] for key in controls] == ["low"] * 3 and saved["ray_traversal"] == "compressed8", saved
assert not saved["specular_indirect_enabled"] and saved["specular_indirect"] == "ray_traced", saved
assert saved["reflection_range_m"] == 42 and not saved["reconstruction_enabled"] and saved["reconstruction_method"] == "taa", saved
snapshots = execute("quality-open", [
    "wait-state\tscene_frames\tge\t2", *quality,
    "assert\tproject.render.geometry_detail.value\tlabel\tLow",
    "snapshot\tEffective quality",
    perform("project.settings.group.3"),
    "assert\tproject.render.specular_indirect_enabled.value\tvalue\tOff",
    perform("project.render.specular_indirect_enabled.value"),
    "assert\tproject.render.specular_indirect_enabled.value\tvalue\tOn",
    "assert\tproject.render.specular_indirect.value\tlabel\tRay Tracing",
    "assert-missing\tproject.render.specular_indirect.inactive",
    perform("project.render.specular_indirect_enabled.value"),
])
labels = {node["id"]: node.get("label") for node in snapshots["Effective quality"]["nodes"]}
limits = labels["project.quality.limits"]
assert all(token in limits for token in ("4 px", "8192 KiB", "2 shadow views/frame", "16 probes/frame")), limits
assert "Compressed" in labels["project.quality.layout"], labels.get("project.quality.layout")


def capture_settings(label, *options):
    output = run / label
    report = output / "report.json"
    proc = subprocess.run([args.exe, "--open", project, "--capture-dir", output, "--capture-report", report,
                           "--size", "96x64", *options], env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                          capture_output=True, text=True, encoding="utf-8", timeout=90)
    if proc.returncode:
        raise RuntimeError(proc.stdout + proc.stderr)
    return json.loads(report.read_bytes())["scenes"][0]["captures"][0]


filtered = capture_settings("quality-filtered", "--output", "lighting", "--technique", "filtered")
for key in ("authored_settings", "requested_settings", "effective_settings"):
    assert filtered[key]["shadow_method"] == "shadow_maps" and filtered[key]["shadow_filter"] == "filtered", filtered[key]
effective = filtered["work_limits"]
assert (effective["lod_error_px"], effective["page_kib"], effective["shadow_views_per_frame"],
        effective["probe_updates_per_frame"]) == (4, 8192, 2, 16), effective
for role, provider, label in (("primary", "raster", "Hardware rasterization"),
                              ("visibility", "filtered_shadows", "Filtered shadows"),
                              ("diffuse", "diffuse_probes", "Diffuse probes")):
    assert filtered["providers"][role]["effective"] == provider and label in labels["project.quality.providers"], (role, filtered)
assert filtered["ray_traversal"]["effective"] == "compressed8", filtered
assert "shadow_receiver" not in filtered, filtered
diagnostic = capture_settings("shadow-receiver", "--output", "lighting", "--technique", "ray",
                              "--shadow-receiver", "48,32,0")
explanation = diagnostic["shadow_receiver"]
for key in ("requested_settings", "effective_settings"):
    assert diagnostic[key]["shadow_method"] == "ray_traced" and diagnostic[key]["shadow_filter"] is None, diagnostic[key]
assert explanation["pixel"] == [48, 32] and explanation["light_slot"] == 0, explanation
assert explanation["light_entity"] != 0 and explanation["frame"] > 0, explanation
assert explanation["caster"] is None or explanation["ray_result"] == "blocked", explanation
try:
    capture_settings("missing-light", "--output", "lighting", "--technique", "hard",
                     "--shadow-receiver", "48,32,999")
except RuntimeError as error:
    assert "light slot is absent" in str(error), str(error)
else:
    raise AssertionError("A nonexistent light produced a shadow diagnostic")
weights = capture_settings("diffuse-weights", "--output", "lighting", "--technique", "filtered",
                           "--indirect-view", "diffuse-weights", "--linear")
assert weights["linear_product"] == weights["indirect_work"]["view"] == "diffuse-weights", weights
assert weights["providers"]["output"]["effective"] == "indirect_diagnostic", weights
assert weights["providers"]["diffuse"]["effective"] == "diffuse_probes", weights
assert weights["artifacts"]["linear"] and not weights["history"]["taa_history_used"], weights
assert weights["indirect_work"]["retained_cells"] + weights["indirect_work"]["probe_updates"] > 0, weights
try:
    capture_settings("unavailable-specular", "--output", "lighting", "--indirect-view", "specular-weights", "--linear")
except RuntimeError as error:
    assert "Requested indirect contribution unavailable" in str(error), str(error)
else:
    raise AssertionError("A disabled specular contribution produced an image")
raw = capture_settings("quality-raw", "--path-samples", "3")
assert raw["samples_per_pixel"] == 3 and raw["reference_bounces"] == saved["reference_max_bounces"], raw
assert raw["path_phase_target_ms"] == {"requested": 0, "effective": 0}, raw
assert not any(raw["work_limits"][key] for key in
               ("lod_error_px", "page_kib", "shadow_views_per_frame", "probe_updates_per_frame")), raw
execute("quality-reset", [
    "wait-state\tscene_frames\tge\t2", *quality,
    *(perform(f"project.render.{key}.reset") for key in controls), *menu_command(101),
])
reset = json.loads(fixture_io.read(project))["render_settings"]
assert all(reset[key] == "custom" for key in controls), reset
for key in ("ray_traversal", "static_mesh_lod_error_pixels", "mesh_page_budget_kib", "shadow_update_budget", "probe_updates_per_frame"):
    assert reset[key] == saved[key], (key, reset)
print("PASS quality limits, provider parity, reference isolation and custom settings reset.", flush=True)
