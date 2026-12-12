"""Exercise path controls, settled viewport reuse, and probe/TAA refinement in the Windows editor."""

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
        result = subprocess.run([args.exe, "--open", project, *([] if args.hardware else ["--warp"]), "--ui-script", script],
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
adapter_options = parser.add_mutually_exclusive_group()
adapter_options.add_argument("--hardware", action="store_true", default=True, help="Use the default hardware adapter.")
adapter_options.add_argument("--warp", dest="hardware", action="store_false", help="Use WARP for diagnostics.")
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
level = json.loads((project.parent / "Content" / "Scenes" / "Main.tscene").read_bytes())
entities = level["payload"]["graph"]["entities"]
assert len(entities) >= 2, level

configure(lighting_transport="path", path_sample_limit=5, path_samples_per_frame=2, path_max_bounces=1,
          path_continuous=False, path_denoise=False, ao_enabled=False,
          diffuse_indirect="environment", reconstruction_method="none")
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
    # Reclaimed inactive views restart at the finite cap; retained views keep their accumulated samples.
    "wait-state\tpath_samples\tge\t7",
    *popup_reuse("Stopped continuous path"),
    perform("command.608"), perform("output.12"),
    "wait-for\tviewport.samples\tlabel\t7 spp",
    "assert-state\tpath_samples\teq\t7",
    "assert\tviewport.samples\tlabel\t7 spp",
    *popup_reuse("Independent Path Reference", current_output=12),
])
for label in ["Path Lighting", "Stopped continuous path", "Independent Path Reference"]:
    before = snapshots[f"{label} before popup"]
    opened = snapshots[f"{label} with popup"]
    assert viewport_bounds(before) == viewport_bounds(opened), (label, viewport_bounds(before), viewport_bounds(opened))
    assert before["scene_frames"] == opened["scene_frames"] and before["path_samples"] == opened["path_samples"], label
    assert opened["presented"] > before["presented"], label
saved = json.loads(project.read_bytes())["render_settings"]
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

configure(lighting_transport="path", reconstruction_method="fsr", frame_generation=True,
          path_sample_limit=4, path_samples_per_frame=0.5, path_max_bounces=1)
execute("path-fsr-bypass", [
    "wait-for\tviewport.samples\tlabel\t4 spp",
    "assert\tviewport.fallback\tlabel\tPath accumulation bypasses FSR and frame generation",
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
