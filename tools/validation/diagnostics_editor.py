"""Exercise the native Diagnostics window with semantic assertions and real client screenshots.

Creates an isolated project, profile, cache and capture directory. The actual run
opens editor windows and uses the selected GPU backend; --plan-only does neither.
Screenshots copy only the verified editor client area from the visible desktop.
Requires Python 3.11 or newer (hashlib.file_digest).
"""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import queue
import struct
import subprocess
import threading
import time
import uuid
import zlib


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def workflow(second_level_id, adlx=False, screenshot_acks=Path("ScreenshotAcks")):
    commands = []

    def add(*fields):
        commands.append("\t".join(str(value) for value in fields))

    def perform(widget, action="activate", value=None):
        add("perform", widget, action, *([] if value is None else [value]))

    def shot(name):
        add("snapshot", "shot:" + name)
        # The editor continues presenting but cannot advance or exit until the
        # monitor verifies and saves this screenshot, then atomically acknowledges it.
        add("wait-file", screenshot_acks / (name + ".ack"))

    def output(index):
        perform("command.608")
        perform(f"output.{index}")

    def select_main_view():
        perform("diagnostics.filter.host")
        perform("diagnostics.filter.host.0")
        perform("diagnostics.filter.view")
        perform("diagnostics.filter.view.1")
        add("wait-state", "diagnostics_selected_view", "eq", 1)

    def settings_search(key):
        perform("project.settings.search", "set-value", key)

    add("wait-state", "scene_frames", "ge", 1)
    add("remember", "main_view", "active_view")
    output(12)
    add("wait-state", "path_samples", "ge", 2)
    perform("command.631")
    add("drag", "command.631", "workspace.title")
    add("wait-state", "diagnostics_open", "eq", 1)
    add("host", "diagnostics")
    add("wait-for", "diagnostics.workspace", "role", "panel")
    shot("diagnostics_opened")
    add("wait-state", "diagnostics_selected_frame", "gt", 0)
    add("wait", 250)
    select_main_view()
    perform("diagnostics.page.0")
    shot("overview")
    perform("diagnostics.freeze")
    add("wait-state", "diagnostics_frozen", "eq", 1)
    for variable, field in (("frozen_tick", "diagnostics_snapshot_tick"),
                            ("frozen_frame", "diagnostics_selected_frame"),
                            ("live_tick", "diagnostics_live_tick"),
                            ("completion", "diagnostics_completion_sequence")):
        add("remember", variable, field)
    add("host", "main")
    add("camera-step", 0, .03, 0, .005, 0)
    add("wait-state", "diagnostics_completion_sequence", "gt", "$completion")
    add("wait-state", "path_samples", "ge", 2)
    add("host", "diagnostics")
    add("wait-state", "diagnostics_live_tick", "gt", "$live_tick")
    add("assert-state", "diagnostics_snapshot_tick", "eq", "$frozen_tick")
    add("assert-state", "diagnostics_selected_frame", "eq", "$frozen_frame")
    shot("frozen_while_collection_progressed")
    perform("diagnostics.freeze")
    add("wait-state", "diagnostics_frozen", "eq", 0)
    add("wait-state", "diagnostics_selected_frame", "gt", "$frozen_frame")
    perform("diagnostics.frame")
    add("assert", "diagnostics.frame.latest", "role", "menu-item")
    shot("completed_frame_picker")
    perform("diagnostics.frame.latest")
    for index, name in ((1, "timeline"), (2, "cpu"), (3, "gpu"), (4, "presentation"),
                        (5, "startup"), (6, "memory"), (7, "shaders"), (8, "messages"), (10, "device")):
        perform(f"diagnostics.page.{index}")
        shot(name)
    if adlx:
        perform("diagnostics.scroll", "set-value", "100000")
        shot("device_adlx_sensors")
    add("close-host")
    add("wait-state", "diagnostics_open", "eq", 0)
    perform("status.save")
    perform("command.646.menu")
    perform("project.settings.diagnostics")
    settings_search("spike_threshold_ms")
    add("assert", "project.diagnostics.spike_threshold_ms.value", "value", "50")
    add("assert-missing", "project.diagnostics.spike_threshold_ms.reset")
    perform("project.diagnostics.spike_threshold_ms.value", "set-value", "73.5")
    add("assert", "project.diagnostics.spike_threshold_ms.value", "value", "73.5")
    add("assert", "project.diagnostics.spike_threshold_ms.reset", "label", "Reset Spike threshold")
    shot("settings_modified")
    perform("project.diagnostics.spike_threshold_ms.reset")
    add("assert", "project.diagnostics.spike_threshold_ms.value", "value", "50")
    add("assert-missing", "project.diagnostics.spike_threshold_ms.reset")
    perform("status.save")
    perform("command.109.menu")
    add("assert", "project.diagnostics.spike_threshold_ms.value", "value", "73.5")
    perform("status.save")
    perform("command.110.menu")
    add("assert", "project.diagnostics.spike_threshold_ms.value", "value", "50")
    perform("project.diagnostics.spike_threshold_ms.value", "set-value", "73.5")
    perform("status.save")
    perform("command.101.menu")
    settings_search("show_hud")
    perform("project.diagnostics.show_hud.value")
    add("assert", "project.diagnostics.show_hud.value", "value", "Off")
    perform("status.save")
    perform("command.101.menu")
    perform("document.tab.1")
    add("assert-missing", "viewport.gpu_timing")
    add("assert-missing", "viewport.timing")
    add("assert-missing", "viewport.metrics")
    add("wait-state", "path_samples", "ge", 2)
    add("assert-missing", "viewport.metrics")
    shot("hud_disabled_with_diagnostics_closed")
    perform("document.tab.2")
    perform("project.diagnostics.show_hud.value")
    perform("status.save")
    perform("command.101.menu")
    perform("document.tab.1")
    add("wait-for", "viewport.gpu_timing", "label-prefix", "Scene GPU")
    perform("document.tab.2")
    settings_search("enabled")
    perform("project.diagnostics.enabled.value")
    perform("document.tab.1")
    add("assert-missing", "viewport.gpu_timing")
    add("wait-for", "viewport.timing", "label-prefix", "Host CPU")
    perform("document.tab.2")
    perform("project.diagnostics.enabled.value")
    perform("title.preferences")
    perform("settings.editor.search", "set-value", "gpu_timings")
    perform("prefs.timings.value")
    perform("settings.apply")
    perform("document.tab.1")
    add("assert-missing", "viewport.gpu_timing")
    add("wait-for", "viewport.timing", "label-prefix", "Host CPU")
    perform("document.tab.2")
    perform("prefs.timings.value")
    perform("settings.apply")
    perform("settings.tab.project")
    perform("document.tab.1")
    add("wait-for", "viewport.gpu_timing", "label-prefix", "Scene GPU")
    add("drag", "command.631", "workspace.title")
    add("wait-state", "diagnostics_open", "eq", 1)
    add("host", "diagnostics")
    perform("diagnostics.page.0")
    select_main_view()
    add("wait-state", "diagnostics_worker_busy", "eq", 0)
    perform("diagnostics.record")
    add("wait-state", "diagnostics_capture_state", "eq", 1)
    add("remember", "manual_capture", "diagnostics_capture_id")
    add("remember", "manual_completion", "diagnostics_completion_sequence")
    add("close-host")
    add("wait-state", "diagnostics_open", "eq", 0)
    add("camera-step", 0, -.02, 0, -.004, 0)
    add("wait-state", "diagnostics_completion_sequence", "gt", "$manual_completion")
    if adlx:
        add("wait", 700)
    add("wait-state", "diagnostics_capture_frames", "gt", 0)
    add("drag", "command.631", "workspace.title")
    add("wait-state", "diagnostics_open", "eq", 1)
    add("host", "diagnostics")
    add("assert-state", "diagnostics_capture_id", "eq", "$manual_capture")
    perform("diagnostics.stop")
    add("wait-state", "diagnostics_capture_state", "eq", 4)
    add("wait-state", "diagnostics_worker_busy", "eq", 0)
    perform("diagnostics.page.9")
    shot("manual_capture_after_window_reopen")
    add("host", "main")
    add("wait-state", "path_samples", "ge", 2)
    add("wait", 200)
    add("remember", "settled_frames", "scene_frames")
    add("host", "diagnostics")
    perform("diagnostics.next_frame")
    add("wait-state", "diagnostics_capture_state", "eq", 1)
    add("wait", 300)
    add("assert-state", "scene_frames", "eq", "$settled_frames")
    add("assert-state", "diagnostics_capture_state", "eq", 1)
    add("host", "main")
    add("camera-step", 0, .02, 0, .004, 0)
    add("wait-state", "diagnostics_capture_state", "eq", 4)
    add("wait-state", "diagnostics_worker_busy", "eq", 0)
    add("assert-state", "diagnostics_capture_id", "ne", "$manual_capture")
    add("host", "diagnostics")
    shot("next_completed_frame_capture")
    add("host", "main")
    perform("command.126")
    perform("content.asset_search", "set-value", "Second")
    perform("content.level." + second_level_id)
    add("wait-state", "active_view", "ne", "$main_view")
    add("assert-state", "active_view", "eq", 3)
    output(12)
    add("wait-state", "path_samples", "ge", 2)
    add("host", "diagnostics")
    # Filter choices come from the periodically published analysis snapshot.
    # Completing a render does not imply that this snapshot has refreshed yet.
    add("remember", "second_view_snapshot", "diagnostics_live_tick")
    add("wait-state", "diagnostics_live_tick", "gt", "$second_view_snapshot")
    perform("diagnostics.filter.view")
    perform("diagnostics.filter.view.3")
    add("wait-state", "diagnostics_selected_view", "eq", 3)
    perform("diagnostics.page.3")
    shot("second_scene_view")
    add("host", "main")
    perform("document.tab.1")
    add("wait-state", "active_view", "eq", "$main_view")
    add("camera-step", 0, -.01, 0, -.002, 0)
    add("wait-state", "path_samples", "ge", 2)
    add("host", "diagnostics")
    select_main_view()
    shot("returned_main_scene_view")
    add("close-host")
    add("wait-state", "diagnostics_open", "eq", 0)
    perform("document.tab.2")
    settings_search("spike_threshold_ms")
    add("assert", "project.diagnostics.spike_threshold_ms.value", "value", "73.5")
    shot("saved_diagnostics_settings")
    return "\n".join(commands) + "\n"


def capture_client(hwnd_value, process_id, destination):
    """Copy verified visible client pixels, with no PIL or nonstandard dependency."""
    user = ctypes.WinDLL("user32", use_last_error=True)
    gdi = ctypes.WinDLL("gdi32", use_last_error=True)
    handle = ctypes.c_void_p

    class MonitorInfo(ctypes.Structure):
        _fields_ = [("size", wintypes.DWORD), ("monitor", wintypes.RECT), ("work", wintypes.RECT), ("flags", wintypes.DWORD)]

    signatures = {
        "GetWindowThreadProcessId": ([handle, ctypes.POINTER(wintypes.DWORD)], wintypes.DWORD),
        "GetWindowRect": ([handle, ctypes.POINTER(wintypes.RECT)], wintypes.BOOL),
        "GetClientRect": ([handle, ctypes.POINTER(wintypes.RECT)], wintypes.BOOL),
        "ClientToScreen": ([handle, ctypes.POINTER(wintypes.POINT)], wintypes.BOOL),
        "MonitorFromWindow": ([handle, wintypes.DWORD], handle),
        "GetMonitorInfoW": ([handle, ctypes.POINTER(MonitorInfo)], wintypes.BOOL),
        "SetWindowPos": ([handle, handle, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.UINT], wintypes.BOOL),
        "GetDC": ([handle], handle), "ReleaseDC": ([handle, handle], ctypes.c_int),
        "SetForegroundWindow": ([handle], wintypes.BOOL), "BringWindowToTop": ([handle], wintypes.BOOL),
        "GetForegroundWindow": ([], handle),
        "WindowFromPoint": ([wintypes.POINT], handle), "GetAncestor": ([handle, wintypes.UINT], handle),
        "IsWindowVisible": ([handle], wintypes.BOOL),
    }
    for name, (arguments, result) in signatures.items():
        function = getattr(user, name)
        function.argtypes, function.restype = arguments, result
    user.SetProcessDpiAwarenessContext.argtypes = [handle]
    user.SetProcessDpiAwarenessContext.restype = wintypes.BOOL
    user.SetProcessDpiAwarenessContext(handle(-4))
    hwnd = handle(hwnd_value)
    owner = wintypes.DWORD()
    user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
    if owner.value != process_id or not user.IsWindowVisible(hwnd):
        raise RuntimeError("Screenshot target is not a visible window owned by the test editor")
    outer = wintypes.RECT()
    monitor = MonitorInfo(size=ctypes.sizeof(MonitorInfo))
    if not user.GetWindowRect(hwnd, ctypes.byref(outer)) or not user.GetMonitorInfoW(
            user.MonitorFromWindow(hwnd, 2), ctypes.byref(monitor)):
        raise ctypes.WinError(ctypes.get_last_error())
    margin = 16
    work = monitor.work
    available_width, available_height = work.right - work.left - 2 * margin, work.bottom - work.top - 2 * margin
    if available_width < 64 or available_height < 64:
        raise RuntimeError("Monitor work area is too small for verified editor screenshot evidence")
    outer_width = min(outer.right - outer.left, available_width)
    outer_height = min(outer.bottom - outer.top, available_height)
    left = min(max(outer.left, work.left + margin), work.right - margin - outer_width)
    top = min(max(outer.top, work.top + margin), work.bottom - margin - outer_height)
    before = [outer.left, outer.top, outer.right, outer.bottom]
    requested = [left, top, left + outer_width, top + outer_height]
    placement = {"outer_before": before, "outer_requested": requested,
                 "work_area": [work.left, work.top, work.right, work.bottom], "changed": before != requested,
                 "resized": outer_width != outer.right - outer.left or outer_height != outer.bottom - outer.top}
    # Only the PID-verified test window is moved. Keep it above reserved taskbar
    # space while preserving its client size whenever the full window fits.
    if placement["changed"] and not user.SetWindowPos(hwnd, None, left, top, outer_width, outer_height, 0x0004 | 0x0010):
        raise ctypes.WinError(ctypes.get_last_error())
    visibility_attempts = []
    for attempt in range(4):
        raised = bool(user.BringWindowToTop(hwnd))
        foreground = bool(user.SetForegroundWindow(hwnd))
        # Foreground activation and compositor updates are asynchronous. Bound
        # retries to four attempts; this delay never replaces ownership checks.
        time.sleep(.12)
        rect, origin = wintypes.RECT(), wintypes.POINT()
        if not user.GetClientRect(hwnd, ctypes.byref(rect)) or not user.ClientToScreen(hwnd, ctypes.byref(origin)):
            raise ctypes.WinError(ctypes.get_last_error())
        width, height = rect.right - rect.left, rect.bottom - rect.top
        if not 64 <= width <= 8192 or not 64 <= height <= 8192:
            raise RuntimeError(f"Unexpected screenshot dimensions {width}x{height}")
        # Windows can leave the rounded corners transparent. Probe inside that
        # region, including edge midpoints and the center, without accepting
        # another top-level window merely because it shares the editor PID.
        inset = min(32, width // 4, height // 4)
        probes = []
        for x in (inset, width // 2, width - inset - 1):
            for y in (inset, height // 2, height - inset - 1):
                covering = user.WindowFromPoint(wintypes.POINT(origin.x + x, origin.y + y))
                covering_root = user.GetAncestor(covering, 2)
                covering_pid = wintypes.DWORD()
                user.GetWindowThreadProcessId(covering, ctypes.byref(covering_pid))
                probes.append({"client": [x, y], "screen": [origin.x + x, origin.y + y],
                               "window_handle": int(covering or 0), "root_window_handle": int(covering_root or 0),
                               "process_id": covering_pid.value})
        visibility_attempts.append({"attempt": attempt + 1, "raised": raised, "foreground_requested": foreground,
                                    "foreground_window_handle": int(user.GetForegroundWindow() or 0), "probes": probes})
        if all(probe["root_window_handle"] == hwnd_value and probe["process_id"] == process_id for probe in probes):
            break
    else:
        raise RuntimeError("Editor client remains obscured; screenshot rejected: " + json.dumps({
            "target_window_handle": hwnd_value, "target_process_id": process_id,
            "client_origin": [origin.x, origin.y], "client_size": [width, height], "placement": placement,
            "attempts": visibility_attempts}))

    class BitmapInfo(ctypes.Structure):
        _fields_ = [("size", wintypes.DWORD), ("width", wintypes.LONG), ("height", wintypes.LONG),
                    ("planes", wintypes.WORD), ("bits", wintypes.WORD), ("compression", wintypes.DWORD),
                    ("image_size", wintypes.DWORD), ("xppm", wintypes.LONG), ("yppm", wintypes.LONG),
                    ("colors", wintypes.DWORD), ("important", wintypes.DWORD), ("color", wintypes.DWORD)]

    gdi.CreateCompatibleDC.argtypes, gdi.CreateCompatibleDC.restype = [handle], handle
    gdi.CreateDIBSection.argtypes = [handle, ctypes.POINTER(BitmapInfo), wintypes.UINT, ctypes.POINTER(handle), handle, wintypes.DWORD]
    gdi.CreateDIBSection.restype = handle
    gdi.SelectObject.argtypes, gdi.SelectObject.restype = [handle, handle], handle
    gdi.BitBlt.argtypes = [handle, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                          handle, ctypes.c_int, ctypes.c_int, wintypes.DWORD]
    gdi.BitBlt.restype = wintypes.BOOL
    gdi.DeleteObject.argtypes, gdi.DeleteObject.restype = [handle], wintypes.BOOL
    gdi.DeleteDC.argtypes, gdi.DeleteDC.restype = [handle], wintypes.BOOL
    screen, memory, bitmap, previous = user.GetDC(None), None, None, None
    try:
        if not screen:
            raise ctypes.WinError(ctypes.get_last_error())
        memory = gdi.CreateCompatibleDC(screen)
        info = BitmapInfo(size=40, width=width, height=-height, planes=1, bits=32)
        pixels = handle()
        bitmap = gdi.CreateDIBSection(screen, ctypes.byref(info), 0, ctypes.byref(pixels), None, 0)
        if not memory or not bitmap or not pixels:
            raise ctypes.WinError(ctypes.get_last_error())
        previous = gdi.SelectObject(memory, bitmap)
        if not gdi.BitBlt(memory, 0, 0, width, height, screen, origin.x, origin.y, 0x40CC0020):
            raise ctypes.WinError(ctypes.get_last_error())
        raw = ctypes.string_at(pixels, width * height * 4)
    finally:
        if previous and memory:
            gdi.SelectObject(memory, previous)
        if bitmap:
            gdi.DeleteObject(bitmap)
        if memory:
            gdi.DeleteDC(memory)
        if screen:
            user.ReleaseDC(None, screen)
    rgb = bytearray(width * height * 3)
    rgb[0::3], rgb[1::3], rgb[2::3] = raw[2::4], raw[1::4], raw[0::4]
    if len(set(rgb)) < 4:
        raise RuntimeError("Screenshot is effectively blank")
    stride = width * 3
    payload = b"".join(b"\0" + rgb[start:start + stride] for start in range(0, len(rgb), stride))

    def chunk(kind, value):
        return struct.pack(">I", len(value)) + kind + value + struct.pack(">I", zlib.crc32(kind + value) & 0xFFFFFFFF)

    destination.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                            + chunk(b"IDAT", zlib.compress(payload, 6)) + chunk(b"IEND", b""))
    return {"path": str(destination), "sha256": digest(destination), "width": width, "height": height,
            "window_handle": hwnd_value, "process_id": process_id, "client_origin": [origin.x, origin.y],
            "placement": placement,
            "visibility_attempts": visibility_attempts,
            "source": "visible desktop BitBlt of verified editor client; no image synthesis"}


def run_editor(command, environment, log, screenshots, screenshot_acks, timeout, report):
    events, images = [], []
    report.update(events=events, screenshots=images, command=command)
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=environment,
                               text=True, encoding="utf-8", errors="replace", bufsize=1)
    output = queue.Queue()

    def read_output():
        try:
            for line in process.stdout:
                output.put(line)
        finally:
            output.put(None)

    reader = threading.Thread(target=read_output, daemon=True)
    reader.start()
    deadline = time.monotonic() + timeout
    try:
        with log.open("w", encoding="utf-8") as target:
            while True:
                if time.monotonic() >= deadline:
                    raise TimeoutError("Diagnostics editor workflow timed out")
                try:
                    line = output.get(timeout=.1)
                except queue.Empty:
                    continue
                if line is None:
                    break
                target.write(line)
                target.flush()
                if not line.startswith('{"op":'):
                    continue
                event = json.loads(line)
                events.append(event)
                if event["op"] == "error":
                    raise RuntimeError(event["message"])
                if event["op"] == "snapshot" and event.get("label", "").startswith("shot:"):
                    name = event["label"][5:]
                    path = screenshots / (name + ".png")
                    captured = capture_client(event["window_handle"], process.pid, path)
                    captured.update(label=name, script_line=event["line"], script_host=event["script_host"])
                    images.append(captured)
                    acknowledgment = screenshot_acks / (name + ".ack")
                    temporary = acknowledgment.with_suffix(".tmp")
                    if acknowledgment.exists():
                        raise RuntimeError(f"Screenshot acknowledgment already exists: {acknowledgment}")
                    with temporary.open("x", encoding="utf-8") as target_ack:
                        target_ack.write(json.dumps({"screenshot_sha256": captured["sha256"], "script_line": event["line"]}) + "\n")
                    temporary.replace(acknowledgment)
                    captured["acknowledgment"] = str(acknowledgment)
        code = process.wait(timeout=max(1, deadline - time.monotonic()))
        if code or not events or events[-1]["op"] != "complete":
            raise RuntimeError(f"Diagnostics editor did not complete successfully (exit {code}); see {log}")
        acknowledgments = [event["path"] for event in events if event["op"] == "wait-file"]
        if acknowledgments != [image["acknowledgment"] for image in images]:
            raise RuntimeError("The editor did not consume every screenshot acknowledgment in order")
        return events, images
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=10)
        reader.join(timeout=2)
        process.stdout.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path)
    parser.add_argument("--output", type=Path)
    adapter_options = parser.add_mutually_exclusive_group()
    adapter_options.add_argument("--hardware", action="store_true", default=True, help="Use the default hardware adapter.")
    adapter_options.add_argument("--warp", dest="hardware", action="store_false", help="Use WARP for diagnostics.")
    parser.add_argument("--adlx", action="store_true", help="Enable isolated-project ADLX telemetry at a requested 500 ms interval")
    parser.add_argument("--timeout", type=float, default=240)
    parser.add_argument("--plan-only", action="store_true", help="Print the workflow without files or processes")
    args = parser.parse_args()
    if args.plan_only:
        print(workflow("00000000-0000-4000-8000-000000000003", args.adlx), end="")
        return
    if os.name != "nt" or not args.exe or not args.output or args.timeout <= 0:
        parser.error("A Windows interactive desktop, --exe, --output and a positive timeout are required")
    executable, root = args.exe.resolve(strict=True), args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    screenshots = root / "screenshots"
    screenshots.mkdir()
    screenshot_acks = root / "ScreenshotAcks"
    screenshot_acks.mkdir()
    project = root / "Project" / "Diagnostics.tproject"
    environment = dict(os.environ, LOCALAPPDATA=str(root / "Profile"), TAJSENGINE_DERIVED_DATA=str(root / "DerivedData"))
    report = {"schema_version": 1, "status": "running", "exe": str(executable), "exe_sha256": digest(executable),
              "backend": "hardware" if args.hardware else "warp", "adlx_requested": args.adlx,
              "performance_benchmark": False, "runs": []}

    def run(name, *arguments):
        command = [str(executable), *(str(value) for value in arguments)]
        path = root / (name + ".log")
        with path.open("wb") as stream:
            completed = subprocess.run(command, env=environment, stdout=stream, stderr=subprocess.STDOUT, timeout=args.timeout)
        report["runs"].append({"command": command, "log": str(path), "exit_code": completed.returncode})
        if completed.returncode:
            raise RuntimeError(f"{name} exited {completed.returncode}; see {path}")

    try:
        run("initialize", "--project", project, "--init-project", "Diagnostics validation")
        run("configure", "--project", project, "--set-render-setting", "lighting_transport", "composable",
            "--set-render-setting", "ao_enabled", "false", "--set-render-setting", "diffuse_indirect", "environment",
            "--set-render-setting", "reconstruction_method", "none", "--set-render-setting", "path_sample_limit", "2",
            "--set-render-setting", "path_max_bounces", "1", "--set-render-setting", "path_samples_per_frame", "1")
        if args.adlx:
            run("configure-adlx", "--project", project, "--set-diagnostics-setting", "adlx_telemetry", "true",
                "--set-diagnostics-setting", "telemetry_interval_ms", "500")
        level = project.parent / "Content" / "Scenes" / "Main.tscene"
        second = level.with_name("Second.tscene")
        fixture = json.loads(level.read_bytes())
        fixture["id"], fixture["name"] = str(uuid.uuid4()), "Second"
        second.write_text(json.dumps(fixture, indent=2) + "\n", encoding="utf-8")
        authored = {path: digest(path) for path in (level, second)}
        before = json.loads(project.read_bytes())
        script = root / "workflow.tsv"
        script.write_text(workflow(fixture["id"], args.adlx, screenshot_acks), encoding="utf-8")
        command = [str(executable), "--open", str(project), *([] if args.hardware else ["--warp"]), "--ui-script", str(script)]
        events, images = run_editor(command, environment, root / "editor.log", screenshots, screenshot_acks, args.timeout, report)
        report.update(events=events, screenshots=images, command=command, script_sha256=digest(script))
        saved = json.loads(project.read_bytes())
        expected = dict(before["diagnostics_settings"], spike_threshold_ms=73.5)
        if saved["diagnostics_settings"] != expected or saved["render_settings"] != before["render_settings"]:
            raise RuntimeError("Saved diagnostics values differ from UI edits or rendering settings changed")
        if any(digest(path) != value for path, value in authored.items()):
            raise RuntimeError("Transient camera/view controls changed authored Level files")
        modified = next(event for event in events if event.get("label") == "shot:settings_modified")
        nodes = {node["id"]: node for node in modified["nodes"]}
        prefix = "project.diagnostics.spike_threshold_ms"
        reset, label, value = (nodes[prefix + suffix]["bounds"] for suffix in (".reset", ".label", ".value"))
        if not (reset[2] > 0 and reset[0] + reset[2] <= label[0] and label[0] + label[2] <= value[0]):
            raise RuntimeError("Modified diagnostics setting must show its reset to the left without overlap")
        captures = []
        for path in sorted((root / "Profile").rglob("session.json")):
            data = json.loads(path.read_bytes())
            if not data["complete"] or data["truncated"] or not data["frames"] or (path.parent / "incomplete.json").exists():
                raise RuntimeError(f"UI capture is incomplete, truncated or empty: {path}")
            if data["dropped_events"] != 0 or data["dropped_frames"] != 0 or any(
                    data["manifest"]["metadata"].get(key) != "0"
                    for key in ("pending_event_reservations", "pending_frame_reservations")):
                raise RuntimeError(f"UI capture has losses or unresolved producer reservations: {path}")
            scene = [frame for frame in data["frames"] if frame["kind"] in (1, "scene")]
            if not scene:
                raise RuntimeError(f"UI capture did not retain an actual scene render: {path}")
            if any(frame["status"] != 0 or frame["gpu_status"] != 0 or frame["view_id"] != 1 or frame["host_id"] != 0
                   or any(frame[key] <= 0 for key in ("renderer_id", "recording_id", "submission_id", "fence_value", "scene_image_id"))
                   for frame in scene):
                raise RuntimeError(f"Captured Scene timing or native submission/view lineage is invalid: {path}")
            manifest = data["manifest"]
            if manifest["metadata"].get("completed_workload_populations") != "1" or any(
                    manifest["workload"].get(key) in (None, "", "unknown", "unavailable")
                    for key in ("camera", "settings", "extent", "integrator")):
                raise RuntimeError(f"Exact retained Scene workload was not resolved for the UI capture: {path}")
            for required in ("frames.csv", "events.csv", "timeline.pftrace"):
                if not (path.parent / required).is_file() or (path.parent / required).stat().st_size == 0:
                    raise RuntimeError(f"Missing capture artifact {path.parent / required}")
            vendor = [event for event in data["events"] if event["kind"] == 10 and event["status"] == 0
                      and event["label"].startswith("ADLX ")]
            alignment = [event for event in data["events"] if event["label"] == "ADLX source clock alignment"]
            captures.append({"path": str(path), "sha256": digest(path), "frames": len(data["frames"]),
                             "scene_frames": len(scene), "events": len(data["events"]), "manifest": data["manifest"],
                             "adlx_sensor_records": vendor, "adlx_alignment_diagnostics": alignment})
        if len(captures) != 2:
            raise RuntimeError(f"Expected manual and next-frame captures, found {len(captures)}")
        if args.adlx and not any(capture["adlx_sensor_records"] for capture in captures):
            raise RuntimeError("Requested ADLX produced no valid retained sensor records; inspect Device-page screenshot and provider status")
        run("reopen-settings", "--open", project, "--list-diagnostics-settings")
        report.update(status="passed", captures=captures, saved_diagnostics=expected, project_sha256=digest(project),
                      authored_levels_unchanged=True, reset_bounds=reset, label_bounds=label, value_bounds=value)
    except Exception as error:
        report.update(status="failed", error=str(error))
        raise
    finally:
        (root / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"status": report["status"], "report": str(root / "report.json"),
                      "screenshots": len(report["screenshots"]), "captures": len(report["captures"])}))


if __name__ == "__main__":
    main()
