"""Verify Scene-owned environments and reversible camera preview in the Windows editor."""

import project_fixture as fixture_io
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from outdoor_clock import load_json, perform, test_state


def float_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda path: Path(path).resolve(strict=True))
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-environment-camera-"))
    if args.artifacts:
        run.mkdir(parents=True)
    project = run / "Project" / "Authoring.tproject"
    level = project.parent / "Content" / "Scenes" / "Main.tscene"
    print(f"Artifacts: {run}", flush=True)

    def invoke(phase, *arguments):
        logfile = run / f"{phase}.jsonl"
        with logfile.open("wb") as output:
            result = subprocess.run([args.exe, *arguments], stdout=output, stderr=subprocess.STDOUT, timeout=120,
                                    env=dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}")))
        if result.returncode:
            lines = logfile.read_text(encoding="utf-8", errors="replace").splitlines()
            print("\n".join(line for line in lines if not line.startswith('{"op":"snapshot"'))[-8500:])
            result.check_returncode()
        return logfile

    def execute(phase, steps):
        script = run / f"{phase}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        trace = invoke(phase, "--open", project, "--ui-script", script)
        assert any(json.loads(line)["op"] == "complete" for line in trace.read_text(encoding="utf-8").splitlines()
                   if line.startswith('{"op":')), trace

    invoke("init", "--project", project, "--init-project", "Camera and environment")
    invoke("defaults", "--project", project, "--set-render-setting", "camera_near_m", "0.35",
           "--set-render-setting", "camera_far_m", "520")
    initial = load_json(level)
    runtime = initial["payload"]["settings"]["active_camera"]
    environment = initial["payload"]["graph"]["next_entity_id"]
    camera = environment + 1
    before_assets = set(fixture_io.paths(project.parent, "*.tasset"))
    save = [perform("status.save"), perform("command.101.menu")]

    def create(kind):
        return ["click\toutliner.entities\tright", perform("outliner.context.add"), perform(f"create.entity.{kind}")]

    def choice(property_name, key):
        widget = f"details.{property_name}"
        return [perform(widget), perform(f"{widget}.choice.{key}")]

    editor_state = ["editor_camera_x", "editor_camera_y", "editor_camera_z", "editor_camera_yaw", "editor_camera_pitch",
                    "viewport_camera_near", "viewport_camera_far", "viewport_camera_projection"]
    execute("author", [
        *create("environment"), test_state("sky_clock_seconds", "eq", 43200, True),
        perform("details.environment.clock.hours", "set-value", 15),
        test_state("sky_clock_seconds", "eq", 54000, True),
        *choice("environment.source", "solid_color"), test_state("sky_clock_seconds", "eq", 0, True),
        perform("details.environment.color.r", "set-value", ".5"),
        *choice("environment.source", "none"), "assert-missing\tdetails.environment.color.r",
        *choice("environment.source", "texture"), "assert\tdetails.environment.texture\tlabel\tChoose environment texture…",
        *choice("environment.source", "procedural_atmosphere"), test_state("sky_clock_seconds", "eq", 54000, True),
        *create("camera"), *choice("camera.projection", "orthographic"),
        "camera-step\t1\t2\t3\t0.1\t-0.1",
        *[f"remember\tbefore_{counter}\t{counter}" for counter in editor_state],
        perform("details.camera.view"), test_state("camera_preview_entity", "eq", camera, True),
        test_state("viewport_camera_projection", "eq", 1),
        test_state("viewport_camera_near", "eq", float_bits(.35)),
        test_state("viewport_camera_far", "eq", float_bits(520)),
        perform("viewport.camera.select"), perform(f"viewport.camera.entity.{runtime}"),
        test_state("camera_preview_entity", "eq", runtime, True),
        test_state("viewport_camera_projection", "eq", 0), perform("viewport.camera.exit"),
        test_state("camera_preview_entity", "eq", 0, True),
        *[test_state(counter, "eq", f"$before_{counter}") for counter in editor_state],
        *save,
    ])
    authored = load_json(level)
    assert authored["payload"]["settings"]["active_camera"] == runtime
    assert authored["payload"]["settings"]["active_environment"] == environment
    records = {record["id"]: record["components"] for record in authored["payload"]["graph"]["entities"]}
    assert records[environment]["environment"]["source"] == "procedural_atmosphere"
    assert records[environment]["environment"]["sky_clock"]["hours"] == 15
    assert "texture" not in records[environment]["environment"]
    assert records[camera]["camera"]["inherit_clipping"] and records[camera]["camera"]["projection"] == "orthographic"
    assert set(fixture_io.paths(project.parent, "*.tasset")) == before_assets

    report = run / "capture.json"
    invoke("capture", "--open", project, "--capture-dir", run / "capture", "--capture-report", report,
           "--capture-camera", str(camera), "--size", "128x72", "--output", "lighting")
    captured = load_json(report)["scenes"][0]["captures"][0]["camera"]
    assert captured["entity"] == camera and captured["projection"] == "orthographic", captured
    assert abs(captured["near_m"] - .35) < 1e-6 and captured["far_m"] == 520, captured

    execute("reopen", [
        test_state("sky_clock_seconds", "eq", 54000, True),
        perform("viewport.camera.select"), perform(f"viewport.camera.entity.{camera}"),
        test_state("camera_preview_entity", "eq", camera, True),
        perform(f"outliner.entity.{camera}"), perform(f"outliner.entity.{camera}", "focus"),
        "key\tDelete", test_state("camera_preview_entity", "eq", 0, True),
        "assert-missing\tviewport.camera.exit",
    ])
    # A procedural sky without an authored clock evaluates at noon. Its
    # evaluated time must not introduce a clock override during preservation.
    execute("fixed-sky", [
        perform(f"outliner.entity.{environment}"), perform("details.environment.clock.enabled"),
        "assert-missing\tdetails.environment.clock.hours", test_state("sky_clock_seconds", "eq", 43200, True),
        *save,
    ])
    bundle = run / "fixed-sky"
    invoke("preserve", "--experiment", "--open", project, "--size", "128x72", "--capture-dir", bundle)
    assert load_json(bundle / "experiment.json")["definition"]["sky_clock"] is None
    invoke("replay", "--replay-experiment", bundle, "--capture-dir", bundle / "again")
    first, again = [load_json(bundle / name / "run.json") for name in ("first", "again")]
    assert first["input_identity"] == again["input_identity"] and not again["condition_changes"]
    for side in ("A", "B"):
        lighting = [result["variants"][side]["observations"]["lighting"] for result in (first, again)]
        assert lighting[0]["sha256"] == lighting[1]["sha256"]
    print("Scene-owned environment, camera restoration, inherited clipping and explicit capture passed.")


if __name__ == "__main__":
    main()
