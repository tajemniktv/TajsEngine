"""Exercise captured mouse drags and previews across actual editor HWNDs."""

import argparse
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import (begin_drag, begin_press, cursor_position, gui_state, key, left, move,
                           rect, user32, wait_for, widget, window_text, windows)


def wait_preview(process, action, point, foreground):
    x, y = point

    def matching():
        for handle in windows(process, "TajsDragPreview"):
            if action not in window_text(handle):
                continue
            l, t, r, b = rect(handle)
            scale = user32.GetDpiForWindow(handle) / 96
            if (cursor_position() == point and min(abs(l - x), abs(r - x)) <= 24 * scale
                    and min(abs(t - y), abs(b - y)) <= 24 * scale):
                return handle
        # Windows can coalesce queued mouse messages. Keep driving the
        # endpoint while the source owns the input, then wait for the card.
        state = gui_state(foreground)
        if state.active == foreground and foreground in (state.capture, state.move_size):
            if cursor_position() == point:
                move((x - 1, y))
            move(point)
        return None

    try:
        preview = wait_for(matching, action)
    except AssertionError as error:
        observed = [(window_text(handle), rect(handle)) for handle in windows(process, "TajsDragPreview")]
        raise AssertionError(f"Expected {action!r} near {point}, observed cursor {cursor_position()} and cards {observed}.") from error
    assert user32.GetForegroundWindow() == foreground, "Preview stole foreground activation"
    l, t, r, b = rect(preview)
    assert not (l <= x < r and t <= y < b), "Preview obscures the pointer"
    return window_text(preview)


def workflow(args, run):
    profile = dict(os.environ, LOCALAPPDATA=str(run / "profile"))
    project = run / "Project" / "Drag.tproject"
    level = project.parent / "Content" / "Scenes" / "Main.tscene"
    source = run / "DragTriangle.obj"
    source.write_text("o DragTriangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8")
    with (run / "setup.log").open("wb") as log:
        for operation in (("--init-project", "Cross-window drag workflow"), ("--import-asset", source)):
            subprocess.run([args.exe, "--project", project, *operation], env=profile, stdout=log,
                           stderr=subprocess.STDOUT, check=True, timeout=50)
    manifest = project.parent / "Content" / source.stem / "DragTriangle.tscene"
    record = json.loads(manifest.read_bytes())
    assert record["kind"] == "scene"
    manifest.rename(project.parent / "Content" / manifest.name)
    tile = "content.level." + record["id"]

    cursor = cursor_position()
    width = user32.GetSystemMetrics(0)
    height = user32.GetSystemMetrics(1)
    with (run / "editor.log").open("wb") as log:
        process = subprocess.Popen([args.exe, "--open", project, *([] if args.hardware else ["--warp"])],
                                   env=profile, stdout=log, stderr=subprocess.STDOUT)
        try:
            hosts = lambda: windows(process.pid, "TajsEngineEditor")
            cards = lambda: windows(process.pid, "TajsDragPreview")
            main = wait_for(lambda: next((host for host in hosts() if not user32.GetWindow(host, 4)), None), "main editor")
            assert user32.SetWindowPos(main, 0, 10, 10, int(width * 0.67), height - 90, 0x0014)
            get = lambda host, item: wait_for(lambda: widget(host, item), item)
            tool = lambda: wait_for(lambda: next((host for host in hosts() if host != main), None), "floating window")
            clear = lambda: wait_for(lambda: not cards(), "drag feedback to clear")

            tab = get(main, "document.tab.1")
            dock = widget(main, "workspace.documents", horizontal=0.22)
            assert dock
            outside = (int(width * 0.82), int(height * 0.26))
            begin_drag(main, tab, outside)
            assert "Main" in wait_preview(process.pid, "Float as a window", outside, main)
            left(False)
            detached = tool()
            clear()
            assert user32.SetWindowPos(detached, 0, int(width * 0.68), int(height * 0.16),
                                       int(width * 0.30), int(height * 0.66), 0x0014)
            original = rect(detached)
            tab = get(detached, "document.tab.1")
            begin_drag(detached, tab, dock)
            wait_preview(process.pid, "Dock in Documents", dock, detached)
            key(0x1B, True)
            key(0x1B, False)
            clear()
            left(False)
            wait_for(lambda: detached in hosts() and rect(detached) == original, "canceled document tab drag")

            tab = get(detached, "document.tab.1")
            begin_drag(detached, tab, dock)
            assert "Main" in wait_preview(process.pid, "Dock in Documents", dock, detached)
            wait_for(lambda: len(cards()) == 2, "native docking highlight")
            left(False)
            wait_for(lambda: hosts() == [main], "document to redock")
            tab = get(main, "document.tab.1")
            clear()
            print("PASS: A document tab floats and redocks with labeled native feedback.", flush=True)

            valid = get(main, "viewport.image")
            content = get(main, "command.126")
            begin_drag(main, content, outside)
            wait_preview(process.pid, "Float as a window", outside, main)
            left(False)
            detached = tool()
            clear()
            wait_for(lambda: window_text(detached) == "Content", "floating Content title")
            assert user32.SetWindowPos(detached, 0, int(width * 0.66), int(height * 0.15),
                                       int(width * 0.33), int(height * 0.70), 0x0014)
            asset = get(detached, tile)
            invalid = dock
            begin_drag(detached, asset, invalid)
            assert record["name"] in wait_preview(process.pid, "No compatible asset target", invalid, detached)
            move(valid)
            wait_preview(process.pid, "Place linked Scene", valid, detached)
            key(0x1B, True)
            key(0x1B, False)
            clear()
            left(False)

            # Repeated presses on the same tile otherwise open the asset on double-click.
            click_interval = user32.GetDoubleClickTime() / 1000 + 0.05
            time.sleep(click_interval)
            begin_drag(detached, asset, valid)
            wait_preview(process.pid, "Place linked Scene", valid, detached)
            assert user32.PostMessageW(detached, 0x0215, 0, main)  # WM_CAPTURECHANGED
            clear()
            left(False)

            time.sleep(click_interval)
            begin_drag(detached, asset, valid)
            wait_preview(process.pid, "Place linked Scene", valid, detached)
            left(False)
            clear()
            begin_press(main, tab)
            left(False)
            key(0x11, True)
            key(ord("S"), True)
            key(ord("S"), False)
            key(0x11, False)

            def saved_instances():
                entities = json.loads(level.read_bytes())["payload"]["graph"]["entities"]
                return [entity for entity in entities if entity.get("scene_instance", {}).get("source") == record["id"]]

            assert len(wait_for(saved_instances, "saved cross-window asset placement")) == 1
            print("PASS: The asset stays identifiable across windows, rejects an invalid target, clears on Escape and capture loss,"
                  " and saves exactly one linked Scene after drop.", flush=True)

            right_dock = get(main, "dock.pane.1")
            content_tab = get(detached, "command.126")
            assert widget(detached, "command.609") is None and widget(detached, "command.631") is None
            begin_drag(detached, content_tab, right_dock)
            wait_preview(process.pid, "Dock panel", right_dock, detached)
            wait_for(lambda: len(cards()) == 2, "native panel docking highlight")
            left(False)
            wait_for(lambda: hosts() == [main], "Content to dock at the right edge")
            get(main, "dock.content")
            clear()

            outliner = get(main, "dock.pane.0")
            bottom = get(main, "dock.tabs.2")
            begin_drag(main, outliner, bottom)
            wait_preview(process.pid, "Dock in drawer", bottom, main)
            left(False)
            wait_for(lambda: get(main, "dock.pane.0")[1] > bottom[1] - 400, "Outliner to dock at bottom")
            clear()
            output_log = get(main, "command.609")
            begin_drag(main, output_log, outside)
            wait_preview(process.pid, "Float as a window", outside, main)
            left(False)
            detached = tool()
            wait_for(lambda: window_text(detached) == "Output Log", "floating Output Log title")
            saved_geometry = rect(detached)
            assert user32.PostMessageW(main, 0x0010, 0, 0)  # WM_CLOSE
            assert process.wait(timeout=15) == 0
            settings = (Path(profile["LOCALAPPDATA"]) / "Programs" / "TajemnikTV" / "TajsEngine" / "settings.ini").read_text()
            assert "content_dock=right" in settings and "outliner_dock=bottom" in settings
            assert "floating.output-log=" in settings
            process = subprocess.Popen([args.exe, "--open", project, *([] if args.hardware else ["--warp"])],
                                       env=profile, stdout=log, stderr=subprocess.STDOUT)
            main = wait_for(lambda: next((host for host in hosts() if not user32.GetWindow(host, 4)), None), "reopened editor")
            detached = tool()
            wait_for(lambda: window_text(detached) == "Output Log" and rect(detached) == saved_geometry, "restored floating panel bounds")
            assert user32.PostMessageW(main, 0x0010, 0, 0)
            assert process.wait(timeout=15) == 0
            print("PASS: Content docks right, Outliner docks at bottom, and the floating Output Log restores its bounds after restart.",
                  flush=True)
        finally:
            left(False)
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)
            move(cursor)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    adapter_options = parser.add_mutually_exclusive_group()
    adapter_options.add_argument("--hardware", action="store_true", default=True, help="Use the default hardware adapter.")
    adapter_options.add_argument("--warp", dest="hardware", action="store_false", help="Use WARP for diagnostics.")
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-cross-window-drag-"))
    if args.artifacts:
        run.mkdir(parents=True)
    print(f"Artifacts: {run}", flush=True)
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # PER_MONITOR_AWARE_V2
    workflow(args, run)


if __name__ == "__main__":
    main()
