"""Exercise native imported animation through the actual editor's preview controls.

Uses a new project and profile. The source asset is read-only. Preview playback,
pause, seek, clip selection, and reopening must not rewrite authored documents.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import io
import json
import os
import project_catalog as fixture_io
from pathlib import Path
import re
import subprocess


def digest(path):
    if path.suffix.lower() in (".tasset", ".tscene", ".tproject"):
        return hashlib.sha256(fixture_io.read(path)).hexdigest()
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True, help="An animated glTF/GLB scene with one player")
    parser.add_argument("--output", type=Path, required=True, help="A new artifact directory")
    parser.add_argument("--timeout", type=float, default=180)
    args = parser.parse_args()
    args.exe = args.exe.resolve(strict=True)
    args.source = args.source.resolve(strict=True)
    args.output = args.output.resolve()
    if args.output == args.source.parent or args.source.parent in args.output.parents or args.timeout <= 0:
        parser.error("Output must be outside the source model directory and timeout must be positive")
    args.output.mkdir(parents=True, exist_ok=False)
    project = args.output / "Project" / "Animation.tproject"
    environment = dict(os.environ, LOCALAPPDATA=str(args.output / "Profile"))
    original = digest(args.source)

    def run(name, *arguments):
        log = args.output / f"{name}.log"
        with log.open("wb") as output:
            result = subprocess.run([str(args.exe), *(str(value) for value in arguments)], env=environment,
                                    stdout=output, stderr=subprocess.STDOUT, timeout=args.timeout)
        text = log.read_text(encoding="utf-8", errors="replace")
        if result.returncode:
            raise RuntimeError(f"{name} exited {result.returncode}; see {log}")
        return text

    run("initialize", "--project", project, "--init-project", "Animation controls")
    imported = run("import", "--project", project, "--import-asset", args.source, "--managed-source")
    identities = re.findall(r"^imported\t([0-9a-f-]+)\r?$", imported, re.MULTILINE)
    if len(identities) != 1:
        raise ValueError("Expected one imported Scene")
    level = project.parent / "Content" / "Scenes" / "Animated.tscene"
    run("placement", "--project", project, "--place-asset", identities[0], "--save-scene", level)
    run("configure", "--project", project, "--set-render-setting", "lighting_transport", "composable",
        "--set-render-setting", "diffuse_indirect", "environment", "--set-render-setting", "reconstruction_enabled", "false",
        "--set-render-setting", "frame_generation", "false")
    listing = run("entities", "--open", level, "--list-entities")
    rows = list(csv.DictReader(io.StringIO(listing), delimiter="\t"))
    players = [row for row in rows if "animation-player" in row.get("components", "").split(",")]
    if len(players) != 1:
        raise ValueError("The workflow fixture needs exactly one native animation player")
    player = players[0]["id"]
    assets = [json.loads(fixture_io.read(path)) for path in fixture_io.paths(project.parent, "*.tasset")]
    sets = [asset["payload"] for asset in assets if asset["kind"] == "animation_set"]
    if len(sets) != 1 or not sets[0]["clips"]:
        raise ValueError("Expected one native animation set with a clip")
    duration = sets[0]["clips"][0]["duration_seconds"]
    seek_ms = max(1, min(500, int(duration * 250)))
    authored = {path: digest(path) for path in (project, *fixture_io.paths(project.parent))}

    commands = []
    def add(*fields):
        commands.append("\t".join(str(field) for field in fields))
    def perform(widget, action="activate", value=None):
        add("perform", widget, action, *([] if value is None else [value]))
    add("wait-state", "animation_players", "eq", 1)
    perform(f"outliner.entity.{player}")
    add("wait-for", "details.animation.pause", "role", "button")
    perform("details.animation.pause")
    add("wait-state", "animations_playing", "eq", 0)
    add("remember", "paused_time", "animation_time_ms")
    add("wait", 180)
    add("assert-state", "animation_time_ms", "eq", "$paused_time")
    perform("details.animation.seek")
    add("wait-for", "modal.asset_value", "role", "text-field")
    perform("modal.asset_value", "set-value", str(seek_ms / 1000))
    perform("modal.apply")
    add("wait-state", "animation_time_ms", "eq", seek_ms)
    add("snapshot", "paused_at_requested_time")
    perform("details.animation.clip")
    add("wait-for", "menu.animation.clip", "role", "menu")
    add("assert", "animation.clip.0", "role", "menu-item")
    add("key", "Escape")
    add("remember", "before_play", "scene_frames")
    perform("details.animation.play")
    add("wait-state", "animations_playing", "eq", 1)
    add("wait", 200)
    add("wait-state", "scene_frames", "gt", "$before_play")
    add("snapshot", "playing")
    perform("details.animation.pause")
    add("wait-state", "animations_playing", "eq", 0)
    add("wait", 150)
    add("remember", "paused_frames", "scene_frames")
    add("remember", "settled_time", "animation_time_ms")
    add("wait", 180)
    add("assert-state", "animation_time_ms", "eq", "$settled_time")
    add("wait-state", "scene_frames", "gt", "$paused_frames")
    add("snapshot", "paused_in_live_viewport")
    script = args.output / "workflow.tsv"
    script.write_text("\n".join(commands) + "\n", encoding="utf-8")
    output = run("editor", "--open", level, "--ui-script", script)
    events = [json.loads(line) for line in output.splitlines() if line.startswith('{"op":')]
    if not events or events[-1]["op"] != "complete":
        raise RuntimeError("The editor workflow did not complete")
    for path, expected in authored.items():
        if digest(path) != expected:
            raise RuntimeError(f"Transient preview controls rewrote authored data: {path}")
    if digest(args.source) != original:
        raise RuntimeError("The source model changed")
    run("reopen", "--open", level, "--list-entities")
    report = {"status": "passed", "source": str(args.source), "source_sha256": original,
              "scope": "Actual editor pause/seek/play/clip menu, live rendering, unchanged authored data and native reopening",
              "seek_ms": seek_ms, "events": events}
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print("Animation editor pause, seek, playback, clip menu, live rendering and unchanged authored data passed.")


if __name__ == "__main__":
    main()
