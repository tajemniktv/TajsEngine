"""Verify standalone input and repeatable Play/Stop from a dirty editor Scene."""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import automation_snapshot, user32, wait_for, windows, window_text
from outdoor_clock import load_json, node_value, perform, test_state


def play_window(process, title):
    def find():
        if process.poll() is not None:
            raise RuntimeError(f"Exited before {title} appeared")
        return next((hwnd for hwnd in windows(process.pid, "TajsEngineEditor") if window_text(hwnd) == title), None)

    return wait_for(find, title, timeout=60)


def exercise(hwnd, *, close=False):
    # Route events through the target window without sending global desktop input.
    def post(message, key=0, position=0):
        assert user32.PostMessageW(hwnd, message, key, position)

    assert user32.SetWindowPos(hwnd, 0, 0, 0, 840, 520, 0x0016)  # Keep position, Z order and activation.
    post(0x100, ord("W"))  # WM_KEYDOWN
    post(0x204, 2, (80 << 16) | 80)  # WM_RBUTTONDOWN
    post(0x200, 2, (100 << 16) | 130)  # WM_MOUSEMOVE
    post(0x205, 0, (100 << 16) | 130)  # WM_RBUTTONUP
    time.sleep(.5)
    post(0x101, ord("W"))
    if close:
        post(0x10)  # WM_CLOSE
    else:
        post(0x100, 0x1B)  # Escape


def run(command, environment, interact=None):
    # Editor script diagnostics can fill a pipe while we exercise the viewport.
    with tempfile.TemporaryFile() as log, subprocess.Popen(command, env=environment, stdout=log, stderr=subprocess.STDOUT) as process:
        try:
            if interact:
                interact(process)
            process.wait(timeout=60)
        except BaseException:
            if process.poll() is None:
                process.kill()
                process.wait()
            log.seek(0)
            print(log.read().decode(errors="replace")[-4000:])
            raise
        log.seek(0)
        output = log.read().decode(errors="replace")
        assert process.returncode == 0, output[-4000:]
        return output


def pose(output):
    match = re.search(r"TajsPlayer frames=(\d+) camera=\(([^)]+)\) yaw=(\S+) pitch=(\S+)", output)
    assert match, output
    return int(match[1]), tuple(map(float, match[2].split(","))), float(match[3]), float(match[4])


def embedded_host(process, widget="play.stop", label="Stop"):
    """Play must be in the enabled editor, with its normal workspace still present."""
    def find():
        if process.poll() is not None:
            raise RuntimeError(f"Exited before {widget} became {label}")
        for hwnd in windows(process.pid, "TajsEngineEditor"):
            if not user32.IsWindowEnabled(hwnd):
                continue
            rows = {item["id"]: item for item in automation_snapshot(hwnd, process.pid, r"^play\.|^document\.tab\.")}
            if rows.get(widget, {}).get("name") == label:
                assert any(key.startswith("document.tab.") for key in rows), rows
                assert not any(window_text(other).startswith("TajsEngine - Play") for other in windows(process.pid, "TajsEngineEditor"))
                return hwnd
        return None

    return wait_for(find, f"embedded {widget}", timeout=60)


def move_both(process, moved, released):
    hwnd = embedded_host(process, "play.observer", "Return")
    # Keep both keys down together while the simulation and render workers run.
    # The script checks actual movement independently of the observer switch.
    for key in (ord("W"), 0x27):  # VK_RIGHT
        assert user32.PostMessageW(hwnd, 0x100, key, 0)
    time.sleep(.8)
    assert user32.PostMessageW(hwnd, 0x101, 0x27, 0)
    moved.touch()
    # Keep W held through F8. Changing which button steers the player
    # must not require another key press to continue moving.
    embedded_host(process, "play.observer", "Detach view")
    time.sleep(.8)
    assert user32.PostMessageW(hwnd, 0x101, ord("W"), 0)
    released.touch()


def main(editor, player, fixture):
    with tempfile.TemporaryDirectory(prefix="tajs-play-") as directory:
        root = Path(directory)
        environment = dict(os.environ, LOCALAPPDATA=str(root / "profile"))
        start = [player, "--open", fixture]
        frames, position, yaw, pitch = pose(run([*start, "--frames", "3"], environment))
        assert frames == 3
        moved = pose(run(start, environment, lambda p: exercise(play_window(p, "TajsPlayer"))))
        assert moved[0] > 0 and moved[1] != position and moved[2] != yaw and moved[3] != pitch, moved

        project = root / "Project" / "Play.tproject"
        run([editor, "--project", project, "--init-project", "Play"], environment)
        scene = project.parent / "Content" / "Scenes" / "Main.tscene"
        document = load_json(scene)
        data = document["payload"]
        camera = data["settings"]["active_camera"]
        lamp = next(e for e in data["graph"]["entities"] if "light" in e["components"])
        light = lamp["id"]
        intensity = f"Intensity   {lamp['components']['light']['intensity']:.5g}"
        moved = root / "moved.done"
        released = root / "released.done"
        saved = {path: path.read_bytes() for path in project.parent.rglob("*") if path.is_file()}
        state = ("editor_camera_x", "editor_camera_y", "editor_camera_z", "editor_camera_yaw", "editor_camera_pitch")
        script = root / "play.tsv"
        edit = [
            test_state("viewport_playing", "eq", 0, True),
            node_value("details.field.0", "Draft camera"),
            f"assert\toutliner.visibility.{light}\tlabel\tShow {lamp['name']}",
            *[test_state(key, "eq", f"$before_{key}") for key in state],
        ]
        play = [
            test_state("play_ticks", "gt", 0, True),
            test_state("viewport_playing", "eq", 1),
            test_state("play_presented", "eq", 1),
            test_state("play_has_player", "eq", 1),
            test_state("play_checkpoint", "eq", 0),
            test_state("play_observing", "eq", 0),
            test_state("viewport_camera_x", "ne", "$before_editor_camera_x"),
            "assert-missing\tdetails.field.0",
            "assert\tlive.inspector.title\tlabel\tPlay World · Read-only",
        ]
        observer_only = [
            test_state("play_ticks", "gt", 0, True),
            test_state("play_has_player", "eq", 0), test_state("play_observing", "eq", 1),
            "assert-missing\tplay.observer", "assert-missing\tplay.controls",
            "key\tF1\t\tunhandled", test_state("play_hud", "eq", 0),
            test_state("play_checkpoint", "eq", 0),
        ]
        script.write_text("\n".join([
            "camera-step\t1\t2\t3\t0.1\t-0.1",
            *[f"remember\tbefore_{key}\t{key}" for key in state],
            perform(f"outliner.visibility.{light}"), perform(f"outliner.entity.{camera}"),
            "edit-activate\tdetails.field.0\tDraft camera\tcommand.665", *play,
            "remember\tfirst\tplay_epoch",
            "remember\tplayer_z\tplay_player_z", "remember\tobserver_x\tviewport_camera_x",
            "key\tF8", test_state("play_observing", "eq", 1, True),
            test_state("play_player_z", "ne", "$player_z", True),
            test_state("viewport_camera_x", "ne", "$observer_x", True),
            f"wait-file\t{moved}", "wait\t100",
            test_state("viewport_camera_z", "eq", "$player_z"),
            "key\tF8", test_state("play_observing", "eq", 0, True),
            "remember\treturned_z\tplay_player_z", f"wait-file\t{released}", "wait\t100",
            test_state("play_player_z", "ne", "$returned_z"),
            "remember\tmoved_player\tplay_player_z",
            "key\tF8", test_state("play_observing", "eq", 1, True),
            test_state("viewport_camera_z", "eq", "$moved_player"),
            perform("play.observer"), test_state("play_observing", "eq", 0, True),
            test_state("viewport_camera_z", "eq", "$moved_player"),
            perform(f"live.entity.{camera}"), "wait-for\tlive.inspector.name\tlabel\tDraft camera",
            "key\tZ\tctrl", "key\tDelete", "assert-missing\tdetails.field.0",
            perform(f"live.entity.{light}"), f"wait-for\tlive.inspector.intensity\tlabel\t{intensity}",
            "key\tF1", test_state("play_hud", "eq", 1, True),
            "key\tF5", test_state("play_checkpoint", "eq", 1, True),
            "key\tSpace", "wait-for\tlive.inspector.intensity\tlabel\tIntensity   0",
            "key\tF9", test_state("play_epoch", "ne", "$first", True),
            f"wait-for\tlive.inspector.intensity\tlabel\t{intensity}",
            "remember\trestored\tplay_epoch",
            "key\tEscape", test_state("play_hud", "eq", 0, True), test_state("viewport_playing", "eq", 1),
            "key\tEscape", *edit,
            "key\tF5\tctrl", *play,
            test_state("play_epoch", "ne", "$first"), test_state("play_epoch", "ne", "$restored"),
            test_state("play_player_z", "eq", "$player_z"),
            perform(f"live.entity.{light}"), f"wait-for\tlive.inspector.intensity\tlabel\t{intensity}",
            # A sibling Edit view can change the source draft. Its rename must
            # not replace the running World, affect inspection, or disappear on Stop.
            "remember\trunning\tplay_epoch", perform("status.save"),
            "assert\tcommand.109.menu\tenabled\tfalse", perform("command.658.menu"),
            f"host\t{document['id']}", perform(f"outliner.entity.{camera}"),
            perform("details.field.0", "set-value", "Sibling camera"),
            "wait-for\tdetails.field.0\tvalue\tSibling camera", "close-host",
            test_state("play_epoch", "eq", "$running"),
            perform(f"live.entity.{camera}"), "wait-for\tlive.inspector.name\tlabel\tDraft camera",
            perform("play.stop"), test_state("viewport_playing", "eq", 0, True),
            node_value("details.field.0", "Sibling camera"),
            perform("status.save"), perform("command.109.menu"), *edit,
            perform("status.save"), perform("command.109.menu"),
            node_value("details.field.0", "Camera"),
            perform("status.save"), perform("command.110.menu"),
            node_value("details.field.0", "Draft camera"),
            # A Camera is also useful to observe from without any gameplay.
            perform("status.save"), "key\tEnd", perform("command.672.menu"), *observer_only,
            test_state("viewport_camera_z", "eq", "$player_z"),
            perform(f"live.entity.{camera}"), "wait-for\tlive.inspector.name\tlabel\tDraft camera",
            perform("play.stop"), *edit,
            # Removing the last Camera leaves no implicit player. Simulate still
            # advances in its own mode and neither session writes the draft.
            perform(f"outliner.entity.{camera}", "focus"), "key\tDelete",
            f"assert-missing\toutliner.entity.{camera}",
            "key\tF5\tctrl", *observer_only,
            f"assert-missing\tlive.entity.{camera}", perform("play.stop"),
            test_state("viewport_playing", "eq", 0, True),
            # Simulate keeps the local hide and permits editor navigation.
            # Stop restores the original editing pose and visibility controls.
            "remember\tsim_start_x\tviewport_camera_x",
            f"assert\toutliner.visibility.{light}\tlabel\tShow {lamp['name']}",
            perform("viewport.simulate"), test_state("viewport_simulating", "eq", 1, True),
            test_state("viewport_playing", "eq", 0),
            "assert\tlive.inspector.title\tlabel\tSimulation World · Read-only",
            f"assert-missing\tlive.entity.{light}",
            "camera-step\t0\t1\t0\t0\t0", test_state("viewport_camera_x", "ne", "$sim_start_x"),
            perform("viewport.simulate"), test_state("viewport_simulating", "eq", 0, True),
            test_state("viewport_camera_x", "eq", "$sim_start_x"),
            f"assert\toutliner.visibility.{light}\tlabel\tShow {lamp['name']}",
            perform("status.save"), perform("command.109.menu"),
            perform(f"outliner.entity.{camera}"), node_value("details.field.0", "Draft camera"),
        ]) + "\n", encoding="utf-8")
        result = run([editor, "--open", project, "--ui-script", script], environment,
                     lambda p: move_both(p, moved, released))
        assert '{"op":"complete"' in result, result[-4000:]
        assert saved == {path: path.read_bytes() for path in project.parent.rglob("*") if path.is_file()}


if __name__ == "__main__":
    main(*sys.argv[1:])
