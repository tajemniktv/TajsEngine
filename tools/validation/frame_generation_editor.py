"""Run an isolated editor FG workflow with camera motion, popup UI, resize and setting toggles.

The source project is copied before edits. This opens a real editor window and
requires a working AMD FSR presentation provider; it is not an offscreen capture.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


def script_text():
    commands = []

    def add(*fields):
        commands.append("\t".join(str(value) for value in fields))

    def move(count, direction=1):
        for _ in range(count):
            add("camera-step", 0, 0.01 * direction, 0, 0.002 * direction, 0)

    add("snapshot", "initial")
    move(8)
    add("wait-state", "generated_frames", "ge", 2)
    add("remember", "before_popup", "generated_frames")
    add("perform", "command.608", "activate")
    add("wait-for", "menu.viewport", "role", "menu")
    move(6, -1)
    add("wait-state", "generated_frames", "gt", "$before_popup")
    add("snapshot", "moving_scene_with_popup")
    add("key", "Escape")
    add("remember", "before_resize", "generated_frames")
    add("perform", "title.maximize", "activate")
    move(8)
    add("wait-state", "generated_frames", "gt", "$before_resize")
    add("snapshot", "resized_window")
    add("perform", "title.maximize", "activate")
    move(4, -1)
    add("perform", "status.save", "activate")
    add("perform", "command.646.menu", "activate")
    add("wait-for", "project.settings.search", "role", "text-field")
    add("perform", "project.settings.search", "set-value", "frame_generation")
    add("assert", "project.render.frame_generation.value", "value", "On")
    add("perform", "project.render.frame_generation.value", "activate")
    add("assert", "project.render.frame_generation.value", "value", "Off")
    add("perform", "document.tab.1", "activate")
    add("wait-state", "frame_generation_active", "eq", 0)
    add("remember", "disabled_frames", "generated_frames")
    move(6)
    add("assert-state", "generated_frames", "eq", "$disabled_frames")
    add("snapshot", "disabled_with_camera_motion")
    add("perform", "document.tab.2", "activate")
    add("perform", "project.render.frame_generation.value", "activate")
    add("assert", "project.render.frame_generation.value", "value", "On")
    add("perform", "document.tab.1", "activate")
    move(8, -1)
    add("wait-state", "generated_frames", "gt", "$disabled_frames")
    add("snapshot", "resumed_generation")
    return "\n".join(commands) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--level", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="New isolated artifact directory")
    parser.add_argument("--timeout", type=float, default=240)
    args = parser.parse_args()
    args.exe = args.exe.resolve(strict=True)
    args.project = args.project.resolve(strict=True)
    args.level = args.level.resolve(strict=True)
    args.output = args.output.resolve()
    level_relative = args.level.relative_to(args.project.parent)
    if args.project.parent == args.output or args.project.parent in args.output.parents or args.timeout <= 0:
        parser.error("Output must be outside the source project and timeout must be positive")
    args.output.mkdir(parents=True, exist_ok=False)
    root = args.output / "Project"
    shutil.copytree(args.project.parent, root, ignore=shutil.ignore_patterns(".git", ".codex", "build", "out"))
    project = root / args.project.name
    level = root / level_relative
    environment = dict(os.environ, LOCALAPPDATA=str(args.output / "Profile"))

    def run(name, *arguments):
        log = args.output / f"{name}.log"
        with log.open("wb") as output:
            result = subprocess.run([str(args.exe), *(str(value) for value in arguments)], stdout=output,
                                    stderr=subprocess.STDOUT, env=environment, timeout=args.timeout)
        if result.returncode:
            raise RuntimeError(f"{name} exited {result.returncode}; see {log}")
        return log

    run("configure", "--project", project, "--set-render-setting", "frame_generation", "true",
        "--set-render-setting", "reconstruction_enabled", "true", "--set-render-setting", "reconstruction_method", "taa",
        "--set-render-setting", "lighting_transport", "composable")
    script = args.output / "workflow.tsv"
    script.write_text(script_text(), encoding="utf-8")
    log = run("editor", "--open", level, "--ui-script", script)
    events = []
    for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
        try:
            record = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(record, dict) and "op" in record:
            events.append(record)
    if not events or events[-1].get("op") != "complete" or events[-1].get("generated_frames", 0) < 2:
        raise RuntimeError(f"Editor workflow did not complete with generated presentation frames; see {log}")
    report = {"status": "passed", "scope": "Real editor presentation; camera motion, popup, resize, disable and re-enable",
              "generated_dispatches": events[-1]["generated_frames"], "events": events}
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Editor frame-generation workflow passed: {report['generated_dispatches']} generated dispatches")
    return 0


if __name__ == "__main__":
    sys.exit(main())
