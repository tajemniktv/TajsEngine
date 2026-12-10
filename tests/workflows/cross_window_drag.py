"""Exercise captured mouse drags and previews across actual editor HWNDs."""

import argparse
import base64
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time


user32 = ctypes.windll.user32
user32.GetForegroundWindow.restype = wintypes.HWND
user32.GetWindow.restype = wintypes.HWND
user32.WindowFromPoint.argtypes = (wintypes.POINT,)
user32.WindowFromPoint.restype = wintypes.HWND
user32.GetAncestor.restype = wintypes.HWND
user32.SetWindowPos.argtypes = (wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int,
                                ctypes.c_int, ctypes.c_int, wintypes.UINT)
window_callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


class GuiThreadInfo(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("flags", wintypes.DWORD),
                ("active", wintypes.HWND), ("focus", wintypes.HWND), ("capture", wintypes.HWND),
                ("menu_owner", wintypes.HWND), ("move_size", wintypes.HWND), ("caret", wintypes.HWND),
                ("caret_bounds", wintypes.RECT)]


def gui_state(handle):
    state = GuiThreadInfo()
    state.size = ctypes.sizeof(state)
    thread = user32.GetWindowThreadProcessId(handle, None)
    assert user32.GetGUIThreadInfo(thread, ctypes.byref(state))
    return state


def wait_for(check, description, timeout=20):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if result := check():
            return result
        time.sleep(0.08)
    raise AssertionError(f"Timed out waiting for {description}")


def windows(process, kind):
    result = []

    @window_callback
    def visit(handle, _):
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(handle, ctypes.byref(pid))
        if pid.value == process and user32.IsWindowVisible(handle):
            name = ctypes.create_unicode_buffer(80)
            user32.GetClassNameW(handle, name, len(name))
            if name.value == kind:
                result.append(handle)
        return True

    user32.EnumWindows(visit, 0)
    return result


def window_text(handle):
    text = ctypes.create_unicode_buffer(256)
    user32.GetWindowTextW(handle, text, len(text))
    return text.value


def rect(handle):
    area = wintypes.RECT()
    assert user32.GetWindowRect(handle, ctypes.byref(area))
    return area.left, area.top, area.right, area.bottom


def widget(handle, automation_id, horizontal=0.5):
    # Query the same screen-space UIA bounds exposed to accessibility clients.
    command = f"""
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::FromHandle([IntPtr]{handle})
$condition = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::AutomationIdProperty, '{automation_id}')
$item = $root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $condition)
if ($item -eq $null) {{ exit 2 }}
$r = $item.Current.BoundingRectangle
if ($r.IsEmpty -or $r.Width -le 0 -or $r.Height -le 0) {{ exit 2 }}
"""
    command += f'Write-Output ("{{0}},{{1}}" -f [int]($r.X + $r.Width * {horizontal}), [int]($r.Y + $r.Height * 0.5))'
    encoded = base64.b64encode(command.encode("utf-16-le")).decode()
    result = subprocess.run(["powershell.exe", "-NoProfile", "-EncodedCommand", encoded],
                            capture_output=True, timeout=15, check=False, creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode == 2:
        return None
    assert result.returncode == 0, result.stderr.decode(errors="replace")
    return tuple(map(int, result.stdout.strip().split(b",")))


def move(point):
    assert user32.SetCursorPos(*point)


def cursor_position():
    cursor = wintypes.POINT()
    assert user32.GetCursorPos(ctypes.byref(cursor))
    return cursor.x, cursor.y


def left(down):
    user32.mouse_event(0x0002 if down else 0x0004, 0, 0, 0, 0)


def key(code, down):
    user32.keybd_event(code, 0, 0 if down else 0x0002, 0)


def begin_press(host, point):
    # An editor launched by an unattended console can start behind another app.
    # Raise only the test window and make sure the click really targets it.
    raised = user32.GetForegroundWindow() != host
    if raised:
        assert user32.SetWindowPos(host, wintypes.HWND(-1), 0, 0, 0, 0, 0x0013)  # HWND_TOPMOST, preserve bounds and activation
    try:
        move(point)
        target = user32.GetAncestor(user32.WindowFromPoint(wintypes.POINT(*point)), 2)  # GA_ROOT
        assert target == host, f"Another window covers the drag source at {point} (expected {host}, found {target})."
        left(True)
        wait_for(lambda: user32.GetForegroundWindow() == host, "source window focus")
    finally:
        if raised:
            assert user32.SetWindowPos(host, wintypes.HWND(-2), 0, 0, 0, 0, 0x0013)  # HWND_NOTOPMOST


def begin_drag(host, source, after):
    begin_press(host, source)
    wait_for(lambda: gui_state(host).capture == host, "native pointer capture")
    move(tuple((start + end) // 2 for start, end in zip(source, after)))
    move(after)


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
    level = project.parent / "Content" / "Levels" / "Main.tlevel"
    source = run / "DragTriangle.obj"
    source.write_text("o DragTriangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8")
    with (run / "setup.log").open("wb") as log:
        for operation in (("--init-project", "Cross-window drag workflow"), ("--import-asset", source)):
            subprocess.run([args.exe, "--project", project, *operation], env=profile, stdout=log,
                           stderr=subprocess.STDOUT, check=True, timeout=50)
    manifest = project.parent / "Content" / "Compositions" / "DragTriangle.tasset"
    record = json.loads(manifest.read_bytes())
    assert record["kind"] == "composition"
    manifest.rename(project.parent / "Content" / manifest.name)
    tile = "content.asset." + record["id"]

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
            scale = user32.GetDpiForWindow(detached) / 96
            caption = (original[0] + round(150 * scale), original[1] + round(17 * scale))
            begin_press(detached, caption)
            wait_for(lambda: gui_state(detached).move_size == detached, "native window move loop")
            move(dock)
            wait_preview(process.pid, "Dock in Documents", dock, detached)
            key(0x1B, True)
            key(0x1B, False)
            clear()
            left(False)
            wait_for(lambda: detached in hosts() and rect(detached) == original, "canceled native window move")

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
            wait_preview(process.pid, "Place linked Composition", valid, detached)
            key(0x1B, True)
            key(0x1B, False)
            clear()
            left(False)

            # Repeated presses on the same tile otherwise open the asset on double-click.
            click_interval = user32.GetDoubleClickTime() / 1000 + 0.05
            time.sleep(click_interval)
            begin_drag(detached, asset, valid)
            wait_preview(process.pid, "Place linked Composition", valid, detached)
            assert user32.PostMessageW(detached, 0x0215, 0, main)  # WM_CAPTURECHANGED
            clear()
            left(False)

            time.sleep(click_interval)
            begin_drag(detached, asset, valid)
            wait_preview(process.pid, "Place linked Composition", valid, detached)
            left(False)
            clear()
            begin_press(main, tab)
            left(False)
            key(0x11, True)
            key(ord("S"), True)
            key(ord("S"), False)
            key(0x11, False)

            def saved_instances():
                entities = json.loads(level.read_bytes())["graph"]["entities"]
                return [entity for entity in entities if entity.get("composition", {}).get("source") == record["id"]]

            assert len(wait_for(saved_instances, "saved cross-window asset placement")) == 1
            print("PASS: The asset stays identifiable across windows, rejects an invalid target, clears on Escape and capture loss,"
                  " and saves exactly one linked Composition after drop.", flush=True)
            assert user32.PostMessageW(main, 0x0010, 0, 0)  # WM_CLOSE
            assert process.wait(timeout=15) == 0
        finally:
            left(False)
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)
            move(cursor)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--hardware", action="store_true", help="Use the default adapter instead of WARP.")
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
