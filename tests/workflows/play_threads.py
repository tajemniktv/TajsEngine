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

from play_session import embedded_host, run, user32


def busy(process):
    hwnd = embedded_host(process)
    for i in range(160):
        # Show controls, save, restore while rendering, then resume camera input.
        if i in (38, 50, 80, 96):
            key = {38: 0x70, 50: 0x74, 80: 0x78, 96: 0x70}[i]
            assert user32.PostMessageW(hwnd, 0x100, key, 0)
            assert user32.PostMessageW(hwnd, 0x101, key, 0)
        assert user32.PostMessageW(hwnd, 0x100 if i % 2 == 0 else 0x101, ord("W"), 0)
        time.sleep(.025)
    assert user32.SetWindowPos(hwnd, 0, 0, 0, 840, 520, 0x0016)
    time.sleep(.6)
    assert user32.PostMessageW(hwnd, 0x100, 0x1B, 0)  # Stop Play, leave the editor running.


def workflow(editor, fixture, root):
    project = root / "Project" / fixture.name
    shutil.copytree(fixture.parent, project.parent)
    descriptor = json.loads(fixture_io.read(project))
    winter = project.parent / "Content" / "Levels" / "WinterCourtyard.tscene"
    descriptor["startup_scene"] = json.loads(fixture_io.read(winter))["id"]
    fixture_io.set_descriptor(project, descriptor)
    script = root / "play.tsv"
    script.write_text("key\tF5\tctrl\nwait-state\tplay_ticks\tgt\t0\nwait-state\tviewport_playing\teq\t0\n", encoding="utf-8")
    capture = root / "session"
    run([editor, "--open", project, "--diagnostics-session", capture, "--ui-script", script],
        dict(os.environ, LOCALAPPDATA=str(root / "profile")), busy)
    verify_capture(capture)


def verify_capture(capture):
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
    lifetimes = list(dict.fromkeys(row["payload0"] for row in ticks))
    assert len(lifetimes) == 2, "Restore must start a new World lifetime"
    for lifetime in lifetimes:
        steps = [row for row in ticks if row["payload0"] == lifetime]
        assert steps[0]["payload1"] == "0"
        assert all(a["payload2"] == b["payload1"] for a, b in zip(steps, steps[1:]))
    publications = rows("Play.Published")
    submissions = rows("Play.Submitted")
    assert publications and submissions, "Missing Play publication and reader evidence"
    assert owner("Play.Published") == simulation and owner("Play.Submitted") == render
    assert list(dict.fromkeys(row["payload0"] for row in submissions)) == lifetimes
    published = {row["id"]: row for row in publications}
    updates = {row["id"]: row for row in ticks}
    for lifetime in lifetimes:
        versions = [row for row in publications if row["payload0"] == lifetime]
        assert [int(row["payload1"]) for row in versions] == list(range(1, len(versions) + 1))
        for row in versions:
            if row["related_id"] != "0":
                update = updates[row["related_id"]]
                for field in ("payload0", "payload2", "payload3"):
                    assert row[field] == update[field], (field, row, update)
    last_epoch = 0
    last_sequence = 0
    for row in submissions:
        source = published[row["related_id"]]
        epoch, sequence, tick, skipped = (int(row[f"payload{i}"]) for i in range(4))
        assert (epoch, sequence, tick) == tuple(int(source[f"payload{i}"]) for i in range(3))
        assert epoch >= last_epoch and sequence > 0
        if epoch != last_epoch:
            last_sequence = 0
        assert sequence >= last_sequence
        assert skipped == max(0, sequence - last_sequence - 1)
        assert row["unit"] == "ms" and float(row["value"]) >= 0
        assert int(row["begin_ticks"]) >= int(source["begin_ticks"])
        if skipped:
            assert row["detail"], "A skipped observation needs a reason"
        last_epoch, last_sequence = epoch, sequence
    # Play belongs to the editor project. Its renderer has an independent
    # lifetime, identified by the publications that actually reached the GPU.
    retired = {row["frame_id"]: row for row in rows("Publication.Retired") if row["related_id"] in published}
    with (capture / "frames.csv").open(newline="", encoding="utf-8") as file:
        frames = {row["id"]: row for row in csv.DictReader(file) if row["kind"] == "scene"}
    renderers = {frames[key]["renderer_id"] for key in retired}
    assert renderers, "No retired Play publications"
    scenes = [row for row in frames.values() if row["renderer_id"] in renderers]
    reported = {row["frame_id"] for row in submissions}
    assert len(reported) == len(submissions), "Each submission needs its own recorded frame"
    submitted = {row["id"] for row in scenes if int(row["submission_id"])}
    assert submitted == reported, ("Unmatched Play submissions", submitted - reported, reported - submitted)
    for row in submissions:
        frame = frames[row["frame_id"]]
        completion = retired[frame["id"]]
        assert completion["related_id"] == row["related_id"]
        assert completion["payload0"] == row["payload0"]
        assert completion["payload1"] == frame["view_id"]
        assert completion["payload2"] == row["payload1"]
        assert int(frame["submission_id"]) > 0
        assert frame["update_id"] == published[row["related_id"]]["related_id"]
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
