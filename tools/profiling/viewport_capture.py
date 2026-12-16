"""Launch an editor under Radeon Developer Panel CLI 3.5.1 for requested viewport traces.

python tools/profiling/viewport_capture.py --out .codex/temp/rgp-1 -- cmake-build-clang-development/TajsEngine.exe --editor --open FILE.tproject

Use a fresh session directory. Profile one editor at a time, without other RDP
sessions. The driver connects during device creation. This is an instrumented
session, including possible clock changes, not a normal throughput benchmark.
Keep the launcher running until the editor exits. Each request saves a raw RGP
trace and a JSON summary for offline inspection. No editor edits are replayed.
"""

import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import time

from rgp_cache import viewport_submissions


def publish(path, status, message, request_id=0, view_id=0, **extra):
    result = dict(status=status, message=message, id=request_id, view_id=view_id, **extra)
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(result, indent=2), encoding="utf-8")
    # Windows readers may briefly hold the destination without FILE_SHARE_DELETE.
    for attempt in range(20):
        try:
            temp.replace(path)
            return
        except PermissionError:
            if attempt == 19:
                raise
            time.sleep(.025)


def wait_log(log, marker, service, editor=None, timeout=60):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if service.poll() is not None:
            raise RuntimeError("RDP stopped. Check rdp.log and close other profiling sessions.")
        if editor is not None and editor.poll() is not None:
            raise RuntimeError("Editor exited before capture completed.")
        while line := log.readline():
            if marker in line:
                return line
        time.sleep(.1)
    raise RuntimeError("RDP timed out. Check rdp.log and relaunch the profiling session.")


def capture(directory, service, editor, log):
    pid = editor.pid
    connection = wait_log(log, b"Process connected:", service, editor)
    if f"(PID: {pid})".encode() not in connection:
        raise RuntimeError("RDP connected to a different process. Start a single profiled editor.")
    wait_log(log, b"is ready for capture", service, editor)
    result = directory / "result.json"
    publish(result, "ready", "Radeon GPU Profiler connected.")
    request = directory / "request.json"
    last = 0
    while editor.poll() is None:
        if service.poll() is not None:
            raise RuntimeError("RDP disconnected. Check rdp.log.")
        time.sleep(.1)
        try:
            params = json.loads(request.read_bytes())
        except (FileNotFoundError, UnicodeDecodeError, json.JSONDecodeError, PermissionError):
            continue
        if not isinstance(params, dict):
            continue
        number, view = params.get("id"), params.get("view_id")
        if type(number) is not int or type(view) is not int or not last < number < 2**64 or not 0 <= view < 2**64:
            continue
        last = number
        publish(result, "capturing", "Collecting hardware counters.", number, view)
        service.stdin.write(b"c\n")
        service.stdin.flush()
        wait_log(log, b"Trace saved to:", service, editor)
        trace = directory / f"capture-{number}.rgp"
        (directory / "profile.rgp").rename(trace)
        try:
            summary = viewport_submissions(trace, pid)
        except (ValueError, KeyError, struct.error) as error:
            publish(result, "error", f"Unsupported trace: {error}", number, view)
            continue
        publish(result, "complete", "Device samples during GPU submissions.", number, view,
                trace=trace.name, **summary)
        shutil.copyfile(result, trace.with_suffix(".json"))
    return editor.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("editor", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.editor[1:] if args.editor[:1] == ["--"] else args.editor
    if not command or "--editor" not in command:
        parser.error("Pass -- <TajsEngine.exe> --editor [--open PROJECT]")
    cli = shutil.which("RadeonDeveloperPanelCLI")
    if not cli:
        parser.error("RadeonDeveloperPanelCLI must be on PATH")
    command[0] = Path(command[0]).resolve(strict=True)
    directory = args.out.resolve()
    directory.mkdir(parents=True)
    result = directory / "result.json"
    publish(result, "capturing", "Connecting to Radeon GPU Profiler.")
    logfile = directory / "rdp.log"
    with logfile.open("wb") as output, logfile.open("rb") as log:
        service = subprocess.Popen(
            [cli, "--process", command[0].stem, "--mode", "profiling", "--output", directory / "profile.rgp",
             "--rgp-capture-mode=frame", "--rgp-counter-collection", "--verbose"],
            stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            # Interactive RDP buffers its initial banner until the first client
            # connects. Allow startup, then verify the exact client PID.
            time.sleep(2)
            if service.poll() is not None:
                raise RuntimeError("RDP startup failed. See rdp.log.")
            editor = subprocess.Popen(command, env=dict(os.environ, TAJS_VIEWPORT_CAPTURE=str(directory)))
            return capture(directory, service, editor, log)
        except (RuntimeError, OSError, KeyboardInterrupt) as error:
            publish(result, "error", str(error) or "Profiling interrupted.")
            print(error)
            return 1
        finally:
            if service.poll() is None:
                try:
                    service.communicate(b"q\n", timeout=15)
                except subprocess.TimeoutExpired:
                    # RDP ignores stdin while waiting for the first client.
                    # Never terminate it while a capture may be restoring clocks.
                    if b"Process connected:" not in logfile.read_bytes():
                        service.terminate()
                    else:
                        print("RDP shutdown delayed. Check clock restoration in rdp.log.")
                    service.wait()


if __name__ == "__main__":
    raise SystemExit(main())
