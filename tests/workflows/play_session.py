"""Verify standalone input and repeatable Play/Stop from a dirty editor Scene."""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import user32, wait_for, windows, window_text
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
    # Editor script diagnostics can fill a pipe while we wait for the modal window.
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


def two_sessions(process):
    for close in (False, True):
        title = "TajsEngine - Play  |  F1  Controls"
        hwnd = play_window(process, title)
        owner = user32.GetWindow(hwnd, 4)  # GW_OWNER
        assert owner and not user32.IsWindowEnabled(owner)
        if not close:
            assert user32.PostMessageW(hwnd, 0x100, 0x70, 0)  # F1
            panel = "TajsEngine - Play  |  Play controls"
            assert play_window(process, panel) == hwnd
            assert user32.PostMessageW(hwnd, 0x100, 0x74, 0)  # F5
            assert play_window(process, panel + "  |  State saved") == hwnd
            assert user32.PostMessageW(hwnd, 0x100, 0x78, 0)  # F9
            assert play_window(process, panel + "  |  State restored") == hwnd
            assert user32.PostMessageW(hwnd, 0x100, 0x1B, 0)  # Escape dismisses the HUD first.
            assert play_window(process, title) == hwnd
        exercise(hwnd, close=close)
        wait_for(lambda: not user32.IsWindow(hwnd), "Play window to close")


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
        camera = load_json(scene)["payload"]["settings"]["active_camera"]
        saved = {path: path.read_bytes() for path in project.parent.rglob("*") if path.is_file()}
        state = ("editor_camera_x", "editor_camera_y", "editor_camera_z", "editor_camera_yaw", "editor_camera_pitch")
        script = root / "play.tsv"
        script.write_text("\n".join([
            "camera-step\t1\t2\t3\t0.1\t-0.1",
            *[f"remember\tbefore_{key}\t{key}" for key in state],
            perform(f"outliner.entity.{camera}"),
            perform("details.field.0", "set-value", "Draft camera"),
            "key\tF5\tctrl",
            node_value("details.field.0", "Draft camera"),
            *[test_state(key, "eq", f"$before_{key}") for key in state],
            perform("command.665"),
            node_value("details.field.0", "Draft camera"),
            *[test_state(key, "eq", f"$before_{key}") for key in state],
            perform("status.save"), perform("command.109.menu"),
            node_value("details.field.0", "Camera"),
            perform("status.save"), perform("command.110.menu"),
            node_value("details.field.0", "Draft camera"),
        ]) + "\n", encoding="utf-8")
        result = run([editor, "--open", project, "--ui-script", script], environment, two_sessions)
        assert '{"op":"complete"' in result, result[-4000:]
        assert saved == {path: path.read_bytes() for path in project.parent.rglob("*") if path.is_file()}


if __name__ == "__main__":
    main(*sys.argv[1:])
