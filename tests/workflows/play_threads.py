"""Exercise Play ownership, tick continuity and input during slow GPU frames."""

import project_fixture as fixture_io
import argparse
import csv
import json
import os
from pathlib import Path
import shutil
import tempfile
import time

from play_session import exercise, play_window, run, user32


def busy(process):
    hwnd = play_window(process, "TajsEngine - Play  |  F1  Controls")
    for i in range(160):
        assert user32.PostMessageW(hwnd, 0x100 if i % 2 == 0 else 0x101, ord("W"), 0)
        time.sleep(.025)
    exercise(hwnd, close=True)


def workflow(editor, fixture, root):
    project = root / "Project" / fixture.name
    shutil.copytree(fixture.parent, project.parent)
    descriptor = json.loads(fixture_io.read(project))
    winter = project.parent / "Content" / "Levels" / "WinterCourtyard.tscene"
    descriptor["startup_scene"] = json.loads(fixture_io.read(winter))["id"]
    fixture_io.set_descriptor(project, descriptor)
    script = root / "play.tsv"
    script.write_text("key\tF5\tctrl\n", encoding="utf-8")
    capture = root / "session"
    run([editor, "--open", project, "--diagnostics-session", capture, "--ui-script", script],
        dict(os.environ, LOCALAPPDATA=str(root / "profile")), busy)

    with (capture / "events.csv").open(newline="", encoding="utf-8") as file:
        events = [row for row in csv.DictReader(file) if row["status"] == "valid"]

    def rows(label):
        return [row for row in events if row["label"] == label]

    def owner(label):
        thread, = {row["thread"] for row in rows(label)}
        return thread

    ui, simulation, render = map(owner, ("Play input poll", "Play.Simulation", "Play render"))
    assert len({ui, simulation, render}) == 3
    assert owner("Physics step") == simulation
    for label in ("Renderer.Record", "GPU.Device.Submit"):
        assert any(row["thread"] == render for row in rows(label)), label
    # Reusing a busy command slot may block. Retiring the frame we just
    # submitted must leave its fence in flight instead of draining the queue.
    retirements = {row["id"] for row in rows("GPU.Queue.Retire") if row["thread"] == render}
    assert retirements, "Play render submission retirement missing"
    waits = [row for row in rows("GPU.Fence.CpuWait") if row["parent_id"] in retirements]
    assert not waits, waits[:3]
    ticks = rows("Play.Simulation")
    assert int(ticks[-1]["payload2"]) > 0
    assert all(a["payload2"] == b["payload1"] for a, b in zip(ticks, ticks[1:]))
    with (capture / "frames.csv").open(newline="", encoding="utf-8") as file:
        scenes = [row for row in csv.DictReader(file) if row["kind"] == "scene" and row["project_generation"] == "0"]
    assert len({row["scene_revision"] for row in scenes}) > 1
    assert len({row["width"] for row in scenes}) >= 2
    print(f"UI {ui}, simulation {simulation}, render {render}, {ticks[-1]['payload2']} ticks, {len(scenes)} frames")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    if args.artifacts:
        args.artifacts.mkdir(parents=True)
        workflow(args.editor, args.fixture, args.artifacts.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="tajs-play-threads-") as directory:
            workflow(args.editor, args.fixture, Path(directory))


if __name__ == "__main__":
    main()
