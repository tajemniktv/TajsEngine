"""Verify two finite path viewports through real HWNDs and renderer records."""

import project_fixture as fixture_io
import argparse
import base64
import csv
import ctypes
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import (automation_act, automation_snapshot, begin_press, cursor_position, key, left, move,
                           press_keys, user32, wait_for, windows)


def write_animation(path):
    vertices = (-.5, 0, 0, .5, 0, 0, 0, 1, 0)
    positions = (0, 0, 0, 1, 0, 0, 0, 0, 0)
    data = struct.pack("<21f", *vertices, 0, 1, 2, *positions)
    path.write_text(json.dumps({
        "asset": {"version": "2.0"},
        "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"name": "Moving triangle", "mesh": 0}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "material": 0}]}],
        "materials": [{"name": "Slide surface", "pbrMetallicRoughness": {"roughnessFactor": .5}}],
        "animations": [{"name": "Slide", "samplers": [{"input": 1, "output": 2}],
                        "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}]}],
        "buffers": [{"byteLength": len(data), "uri": "data:application/octet-stream;base64," +
                     base64.b64encode(data).decode()}],
        "bufferViews": [{"buffer": 0, "byteOffset": offset, "byteLength": size}
                        for offset, size in [(0, 36), (36, 12), (48, 36)]],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                       "min": [-.5, 0, 0], "max": [.5, 1, 0]},
                      {"bufferView": 1, "componentType": 5126, "count": 3, "type": "SCALAR", "min": [0], "max": [2]},
                      {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC3"}],
    }), encoding="utf-8")


def ticks():
    counter = ctypes.c_int64()
    assert ctypes.windll.kernel32.QueryPerformanceCounter(ctypes.byref(counter))
    return counter.value


def workflow(args, root):
    project = root / "Project" / "Dual.tproject"
    level = project.parent / "Content" / "Scenes" / "Main.tscene"
    env = dict(os.environ, LOCALAPPDATA=str(root / "profile"))
    capture = root / "session"
    samples = "2"

    def cli(*command):
        subprocess.run([args.exe, *command], env=env, check=True, timeout=60, stdout=setup, stderr=subprocess.STDOUT)

    source = root / "Slide.gltf"
    write_animation(source)
    with (root / "setup.log").open("wb") as setup:
        cli("--project", project, "--init-project", "Two viewports")
        cli("--project", project, "--import-asset", source)
        manifest = next(fixture_io.paths(project.parent, "Slide.tscene"))
        composition = json.loads(fixture_io.read(manifest))
        player = next(entity for entity in composition["payload"]["graph"]["entities"]
                      if "animation_player" in entity["components"])
        player["components"]["animation_player"].update(playing=False, loop=True)
        fixture_io.seed(manifest, json.dumps(composition))
        cli("--project", project, "--place-asset", composition["id"], "--open", level, "--save-scene", level)
        cli("--project", project,
            "--set-render-setting", "lighting_transport", "path", "--set-render-setting", "path_sample_limit", samples,
            "--set-render-setting", "path_continuous", "false", "--set-render-setting", "path_max_bounces", "1",
            "--set-render-setting", "ao_enabled", "false", "--set-render-setting", "diffuse_indirect", "environment",
            "--set-render-setting", "reconstruction_enabled", "false")
        cli("--project", project, "--set-diagnostics-setting", "enabled", "true")
        cli("--project", project, "--set-diagnostics-setting", "cpu_scopes", "false")

    material = next(json.loads(fixture_io.read(path)) for path in fixture_io.paths(project.parent, "*.tasset") if "Slide surface" in path.stem)
    saved = fixture_io.read(level)
    entities = json.loads(saved)["payload"]["graph"]["entities"]
    instance = next(entity for entity in entities if entity.get("scene_instance", {}).get("source") == composition["id"])
    regular_entity = next(entity for entity in entities if "light" in entity.get("components", {}))
    selected = f"outliner.entity.{regular_entity['id']}"
    player_name = player["name"]
    cursor = cursor_position()
    width, height = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
    with (root / "editor.log").open("wb") as log:
        process = subprocess.Popen([args.exe, "--open", project, "--diagnostics-session", capture],
                                   stdout=log, stderr=subprocess.STDOUT, env=env)
        try:
            hosts = lambda: windows(process.pid, "TajsEngineEditor")
            main = wait_for(lambda: next(iter(hosts()), None), "main viewport")
            assert user32.SetWindowPos(main, 0, 0, 20, width // 2, height - 90, 0x0014)

            def rows(host, pattern):
                return {row["id"]: row for row in automation_snapshot(host, process.pid, pattern)}

            def find(host, name):
                return wait_for(lambda: rows(host, f"^{name.replace('.', '[.]')}$").get(name), name)

            def click(host, name):
                x, y, w, h = find(host, name)["bounds"]
                begin_press(host, (round(x + w * .5), round(y + h * .5)))
                left(False)

            def settle(host):
                wait_for(lambda: rows(host, "^viewport[.]samples$").get("viewport.samples", {}).get("name") == samples + " spp",
                         "the finite path budget")

            def playback_button(host, action):
                players = rows(host, "^outliner[.]entity[.]")
                item = next(row["id"] for row in players.values() if row["name"] == player_name and row["id"] != f"outliner.entity.{instance['id']}")
                click(host, item)
                click(host, f"details.animation.{action}")

            settle(main)
            # A console launch can start behind another app. Acquire focus
            # with a verified click before invoking the menu via UI Automation.
            click(main, "status.save")
            command = wait_for(lambda: next((row["id"] for row in rows(main, "[.]menu$").values()
                                             if row["name"].split("\t", 1)[0] == "Open another viewport"), None),
                               "the project menu's Open another viewport action")
            automation_act(main, process.pid, command, "invoke")
            detached = wait_for(lambda: next((host for host in hosts() if host != main), None), "detached viewport")
            assert user32.SetWindowPos(detached, 0, width // 2 + 5, 30, width // 2 - 25, height - 140, 0x0014)
            settle(detached)
            time.sleep(.25)

            # Selection and hover after convergence should present the settled image.
            selection_start = ticks()
            click(main, selected)
            time.sleep(.35)
            selection_end = ticks()

            playback = {}
            for view, host in [("main", main), ("detached", detached)]:
                find(host, f"outliner.entity.{instance['id']}")
                playback_button(host, "play")
                time.sleep(.3)
                start = ticks()
                time.sleep(1)
                end = ticks()
                click(host, "details.animation.pause")
                settle(host)
                time.sleep(.35)
                paused_start = ticks()
                time.sleep(.5)
                playback[view] = (start, end, paused_start, ticks())

            playback_button(main, "play")
            playback_button(detached, "play")
            simultaneous_start = ticks()
            time.sleep(.8)
            simultaneous_end = ticks()
            user32.ShowWindow(detached, 6)  # SW_MINIMIZE
            wait_for(lambda: user32.IsIconic(detached), "detached viewport minimized")
            time.sleep(.3)
            minimized_start = ticks()
            time.sleep(.7)
            minimized_end = ticks()
            user32.ShowWindow(detached, 9)  # SW_RESTORE
            restored_start = ticks()
            time.sleep(.7)
            restored_end = ticks()
            click(detached, "details.animation.pause")
            click(main, "details.animation.pause")
            settle(main)
            settle(detached)
            time.sleep(.35)

            # Simulation and manual preview controls belong to one viewport.
            for host, other in [(main, detached), (detached, main)]:
                click(host, "viewport.simulate")
                wait_for(lambda: find(host, "viewport.simulate")["name"] == "Stop", "running simulation")
                assert find(other, "viewport.simulate")["name"] == "Simulate"
                controls = rows(host, "^details[.]animation[.](play|pause|seek)$")
                assert len(controls) == 3 and not any(row["enabled"] for row in controls.values())
                click(host, "viewport.simulate")
                wait_for(lambda: find(host, "viewport.simulate")["name"] == "Simulate", "stopped simulation")
                assert find(host, "details.animation.play")["enabled"]
                settle(host)
            time.sleep(.35)

            # A camera move and resize on the detached viewport leave the main scene history settled.
            before_camera = ticks()
            click(detached, "viewport.image")
            key(ord("W"), True)
            try:
                time.sleep(.45)
            finally:
                key(ord("W"), False)
            settle(detached)
            time.sleep(.3)
            before_resize = ticks()
            assert user32.SetWindowPos(detached, 0, width // 2 + 5, 30, width // 2 - 80, height - 250, 0x0014)
            settle(detached)
            time.sleep(.5)
            before_content = ticks()
            click(main, "command.126")
            settle(main)
            click(main, "content.options")
            with (root / "edit.log").open("wb") as setup:
                cli("--project", project, "--set-asset-property", material["id"], "roughness", "0.9")
            before_asset = ticks()
            click(main, "content.refresh")
            settle(main)
            settle(detached)
            time.sleep(.65)
            before_edit = ticks()

            # A committed graph edit reaches both views. Closing the dirty secondary keeps the draft alive.
            click(main, selected)
            press_keys(main, 0x11, ord("D"))
            settle(main)
            settle(detached)
            time.sleep(.5)
            before_close = ticks()
            assert user32.PostMessageW(detached, 0x0010, 0, 0)
            wait_for(lambda: hosts() == [main], "close only the dirty detached viewport")
            assert fixture_io.read(level) == saved
            press_keys(main, 0x11, ord("S"))
            wait_for(lambda: fixture_io.read(level) != saved, "save the shared draft from the remaining view")
            assert user32.PostMessageW(main, 0x0010, 0, 0)
            assert process.wait(timeout=30) == 0
        finally:
            left(False)
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)
            move(cursor)

    with (capture / "frames.csv").open(newline="", encoding="utf-8") as file:
        frames = list(csv.DictReader(file))
    scene = [row for row in frames if row["kind"] == "scene" and row["view_id"] != "0"]
    main_view, detached_view = ({row["view_id"] for row in scene if (row["host_id"] == "0") == main_host}
                                for main_host in (True, False))
    assert len(main_view) == len(detached_view) == 1 and main_view.isdisjoint(detached_view)
    view_ids = {"main": main_view.pop(), "detached": detached_view.pop()}
    assert len({row["renderer_id"] for row in scene}) == 2
    assert all(int(row["sample_end"]) <= int(samples) for row in scene)

    # A capture boundary can split a lifetime. Require a complete chain for
    # both views and check every chain whose events survived the capture.
    accepted, recorded, retired = {}, {}, {}
    ui_threads = set()
    with (capture / "events.csv").open(newline="", encoding="utf-8") as file:
        for event in csv.DictReader(file):
            if event["label"] == "Editor input poll":
                ui_threads.add(event["thread"])
            elif event["label"] == "Publication.Accepted":
                accepted[event["related_id"]] = event
            elif event["label"] == "Publication.Recorded":
                recorded[event["frame_id"]] = event
            elif event["label"] == "Publication.Retired":
                retired[event["frame_id"]] = event
    linked_views = set()
    render_threads = set()
    for frame in scene:
        image = frame["scene_image_id"]
        if image not in recorded or image not in retired:
            continue
        start, end = recorded[image], retired[image]
        render_threads.add(start["thread"])
        assert start["related_id"] == end["related_id"]
        assert start["parent_id"] == end["parent_id"] == frame["recording_id"]
        assert start["payload1"] == frame["renderer_id"]
        assert int(start["payload3"]) == (int(frame["sample_begin"]) << 32) | int(frame["sample_end"])
        if source := accepted.get(start["related_id"]):
            for field in ("payload0", "payload1", "payload2"):
                assert source[field] == start[field] == end[field]
            if frame["status"] == "valid":
                assert int(frame["submission_id"]) and int(frame["fence_value"])
                linked_views.add(frame["view_id"])
    assert linked_views == set(view_ids.values())
    assert len(ui_threads) == len(render_threads) == 1 and ui_threads.isdisjoint(render_threads)

    def between(rows, start, end):
        return [row for row in rows if start <= int(row["begin_ticks"]) < end]

    def for_view(name):
        return [row for row in scene if row["view_id"] == view_ids[name]]

    assert not between(scene, selection_start, selection_end)
    assert any(row["kind"] == "present" and row["view_id"] == view_ids["main"] and row["reused_image"] == "1"
               for row in between(frames, selection_start, selection_end))
    for name, (start, end, paused_start, paused_end) in playback.items():
        assert len({row["scene_revision"] for row in between(for_view(name), start, end)}) >= 2, name
        assert not between(for_view(name), paused_start, paused_end), name
    assert not between(for_view("main"), before_camera, before_content)
    camera = for_view("detached")
    moved = between(camera, before_camera, before_resize)
    assert moved and moved[-1]["camera_revision"] != between(camera, 0, before_camera)[-1]["camera_revision"]
    resized = between(camera, before_resize, before_content)
    assert resized and (resized[-1]["width"], resized[-1]["height"]) != (moved[-1]["width"], moved[-1]["height"])
    for name in view_ids:
        assert len(between(for_view(name), simultaneous_start, simultaneous_end)) >= 2, name
    assert between(for_view("main"), minimized_start, minimized_end)
    assert not between(for_view("detached"), minimized_start, minimized_end)
    assert between(for_view("detached"), restored_start, restored_end)
    assert all(any(row["sample_begin"] == "0" for row in between(for_view(name), before_asset, before_edit)) for name in view_ids)
    assert all(between(for_view(name), before_edit, before_close) for name in view_ids)
    assert not [row for row in for_view("detached") if int(row["begin_ticks"]) >= before_close]
    print("PASS: both finite viewport histories stay live on demand, pause, resize and close independently.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda path: Path(path).resolve(strict=True))
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    root = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-multi-viewport-"))
    if args.artifacts:
        root.mkdir(parents=True)
    print(f"Artifacts: {root}", flush=True)
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    workflow(args, root)


if __name__ == "__main__":
    main()
