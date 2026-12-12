"""Local external-profiler workflows. No elevation, driver tuning or implicit capture."""

import argparse
import csv
import hashlib
import io
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

TOOLS = {
    "tracy": ("tracy-profiler.exe", "tracy-profiler"),
    "tracy-capture": ("tracy-capture.exe", "tracy-capture"),
    "pix": ("WinPix.exe", "PIX.exe"),
    "rgp": ("RadeonGPUProfiler.exe",),
    "rga": ("rga.exe", "rga"),
    "rmv": ("RadeonMemoryVisualizer.exe",),
    "presentmon": ("PresentMon.exe",),
    "wpa": ("wpa.exe",),
    "uprof": ("AMDuProf.exe", "AMDuProfCLI.exe"),
    "gpu-reshape": ("GPUReshape.exe",),
}
LIMIT = 128 * 1024 * 1024


def sha256(path):
    path = Path(path)
    before = path.stat()
    with path.open("rb") as source:
        result = hashlib.file_digest(source, "sha256").hexdigest()
    after = path.stat()
    identity = lambda value: (value.st_dev, value.st_ino, value.st_size, value.st_mtime_ns, value.st_ctime_ns)
    if identity(before) != identity(after):
        raise ValueError(f"Artifact changed while hashing: {path}")
    return result


def read_json(path, limit=LIMIT):
    path = Path(path)
    # Bound the read itself: the file may grow after stat (including a live
    # collector's partially written artifact).
    with path.open("rb") as source:
        contents = source.read(limit + 1)
    if len(contents) > limit:
        raise ValueError(f"Input exceeds {limit} bytes: {path}")

    def unique_object(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"Duplicate JSON key: {key}")
            result[key] = value
        return result

    return json.loads(contents.decode("utf-8-sig"), object_pairs_hook=unique_object,
                      parse_constant=lambda value: (_ for _ in ()).throw(ValueError(f"Nonfinite JSON: {value}")))


def write_new(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("x", encoding="utf-8", newline="\n") as output:
        json.dump(value, output, indent=2, allow_nan=False)
        output.write("\n")


def default_config():
    base = Path(os.environ.get("LOCALAPPDATA", Path.home() / ".config"))
    return base / "TajemnikTV" / "TajsEngine" / "diagnostics-tools.json"


def load_config(path):
    if not Path(path).exists():
        return {"schema_version": 1, "tools": {}}
    config = read_json(path, 1024 * 1024)
    if not isinstance(config, dict) or config.get("schema_version") != 1 or not isinstance(config.get("tools"), dict):
        raise ValueError("Unsupported tool preference schema")
    if any(not isinstance(value, str) or not value.strip() for value in config["tools"].values()):
        raise ValueError("Configured tool paths must be nonempty strings")
    return config


def resolve_tool(name, config):
    configured = config["tools"].get(name)
    if configured is not None and (not isinstance(configured, str) or not configured.strip()):
        raise ValueError(f"Configured {name} executable must be a nonempty path string")
    if configured:
        path = Path(configured)
        if not path.is_absolute() or not path.is_file():
            raise ValueError(f"Configured {name} executable is unavailable: {path}")
        return path
    for candidate in TOOLS[name]:
        found = shutil.which(candidate)
        if found:
            return Path(found).resolve()
    return None


def inspect_tools(config):
    result = {}
    for name in TOOLS:
        try:
            executable = resolve_tool(name, config)
            result[name] = {"available": executable is not None, "path": str(executable) if executable else None,
                            "capture_qualified": False}
        except ValueError as error:
            result[name] = {"available": False, "reason": str(error), "capture_qualified": False}
    return result


def run_external(command, log, timeout):
    """Drain the child's output continuously, retaining at most 4 MiB locally."""
    import threading
    stop = threading.Event()
    state = {"log_bytes": 0, "log_truncated": False}
    output = Path(log).open("xb", buffering=0)
    started = time.monotonic()
    try:
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, shell=False, bufsize=0)
    except BaseException:
        output.close()
        raise

    def drain():
        try:
            fd = process.stdout.fileno()
            if os.name == "nt":
                import ctypes
                from ctypes import wintypes
                import msvcrt
                kernel = ctypes.WinDLL("kernel32", use_last_error=True)
                peek = kernel.PeekNamedPipe
                peek.argtypes = (wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                                 ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD))
                peek.restype = wintypes.BOOL
                handle = wintypes.HANDLE(msvcrt.get_osfhandle(fd))
            else:
                import select
            while not stop.is_set():
                if os.name == "nt":
                    available = wintypes.DWORD()
                    if not peek(handle, None, 0, None, ctypes.byref(available), None):
                        error = ctypes.get_last_error()
                        if error in (109, 232):  # broken pipe / no data after close
                            break
                        raise ctypes.WinError(error)
                    if not available.value:
                        stop.wait(0.02)
                        continue
                    size = min(available.value, 65536)
                else:
                    if not select.select([fd], [], [], 0.05)[0]:
                        continue
                    size = 65536
                block = os.read(fd, size)
                if not block:
                    break
                remaining = max(0, 4 * 1024 * 1024 - state["log_bytes"])
                if remaining and "log_error" not in state:
                    try:
                        kept = block[:remaining]
                        written = output.write(kept)
                        state["log_bytes"] += written
                        if written != len(kept):
                            raise OSError("Incomplete diagnostics log write")
                    except OSError as error:
                        state["log_error"] = str(error)
                state["log_truncated"] |= len(block) > remaining or "log_error" in state
        except (OSError, ValueError) as error:
            state["log_error"] = str(error)
        finally:
            # The pump owns these handles, so a late descendant's inherited
            # stdout can never write into a log already closed by the caller.
            process.stdout.close()
            output.close()

    reader = threading.Thread(target=drain, daemon=True)
    reader.start()
    process_ended = None
    try:
        code = process.wait(timeout=timeout)
        process_ended = time.monotonic()
        state.update(exit_code=code, timed_out=False)
    except subprocess.TimeoutExpired:
        # Only terminate this explicitly launched collector; never stop an
        # existing system trace session or unrelated tool instance.
        process.kill()
        process.wait()
        process_ended = time.monotonic()
        state.update(exit_code=process.returncode, timed_out=True)
    except BaseException:
        if process.poll() is None:
            process.kill()
            process.wait()
        process_ended = time.monotonic()
        raise
    finally:
        process_ended = process_ended or time.monotonic()
        reader.join(timeout=5)
        inherited_pipe = reader.is_alive()
        stop.set()
        reader.join(timeout=1)
        state["log_incomplete"] = inherited_pipe or reader.is_alive() or "log_error" in state
        state["wall_seconds"] = process_ended - started
        state["collector_cleanup_seconds"] = time.monotonic() - process_ended
    return state


def numeric(value, field):
    if value is None or value.strip() in ("", "NA", "N/A"):
        return None
    number = float(value)
    if not math.isfinite(number) or number < 0:
        raise ValueError(f"Invalid {field}: {value!r}")
    return number


def address(value):
    if not value:
        raise ValueError("Missing swapchain address")
    # PresentMon uses hexadecimal swapchain addresses, with or without 0x.
    return hex(int(value, 16))


def import_presentmon(source, process_id=None, anchors=(), max_rows=1_000_000):
    if process_id is not None and (type(process_id) is not int or process_id <= 0):
        raise ValueError("PID must be positive")
    if not isinstance(anchors, (list, tuple)):
        raise ValueError("Host/swapchain lifetime anchors must be an array")
    source = Path(source)
    with source.open("rb") as file:
        contents = file.read(LIMIT + 1)
    if len(contents) > LIMIT:
        raise ValueError("PresentMon CSV exceeds the import limit")
    normalized_anchors = []
    for anchor in anchors:
        required = {"process_id", "swapchain_address", "host_id", "swapchain_generation", "begin_qpc", "end_qpc"}
        if not isinstance(anchor, dict) or not required.issubset(anchor):
            raise ValueError("Host/swapchain lifetime anchor is missing required fields")
        item = dict(anchor)
        if not isinstance(item["swapchain_address"], str):
            raise ValueError("Host/swapchain address must be a hexadecimal string")
        item["swapchain_address"] = address(item["swapchain_address"])
        integer_fields = required - {"swapchain_address"}
        if any(type(item[key]) is not int for key in integer_fields):
            raise ValueError("Host/swapchain lifetime anchor fields must be integers")
        # EditorWindows uses host zero for its main window. Missing association
        # is represented by None, so zero must remain a valid explicit identity.
        if (item["process_id"] <= 0 or item["host_id"] < 0 or item["swapchain_generation"] <= 0
                or item["begin_qpc"] < 0 or item["end_qpc"] <= item["begin_qpc"]):
            raise ValueError("Invalid host/swapchain lifetime anchor")
        normalized_anchors.append(item)
    records = []
    unmatched = ambiguous = 0
    with io.StringIO(contents.decode("utf-8-sig"), newline="") as input_file:
        csv.field_size_limit(1024 * 1024)
        reader = csv.DictReader(input_file)
        required = {"ProcessID", "SwapChainAddress", "CPUStartQPC"}
        if not required.issubset(reader.fieldnames or []):
            raise ValueError("Expected PresentMon CSV captured with --qpc_time; relative time is not QPC")
        fields = list(reader.fieldnames)
        if len(set(fields)) != len(fields):
            raise ValueError("Duplicate PresentMon CSV columns")
        for line, row in enumerate(reader, 2):
            if line - 2 >= max_rows:
                raise ValueError("PresentMon row limit exceeded")
            if None in row or any(value is None for value in row.values()):
                raise ValueError(f"Malformed PresentMon row {line}")
            pid = int(row["ProcessID"])
            if process_id is not None and pid != process_id:
                continue
            start = int(row["CPUStartQPC"])
            if start < 0:
                raise ValueError("Negative QPC value")
            swapchain = address(row["SwapChainAddress"])
            matches = [item for item in normalized_anchors if int(item["process_id"]) == pid
                       and item["swapchain_address"] == swapchain
                       and int(item["begin_qpc"]) <= start < int(item["end_qpc"])]
            match = matches[0] if len(matches) == 1 else None
            unmatched += len(matches) == 0
            ambiguous += len(matches) > 1
            record = {"source_line": line, "process_id": pid, "swapchain_address": swapchain,
                      "cpu_start_qpc": start, "host_id": match.get("host_id") if match else None,
                      "swapchain_generation": match.get("swapchain_generation") if match else None,
                      "scene_frame_id": None, "source": row}
            # Preserve metric names/units from the tool. A displayed duration is
            # not a timestamp, and CPUStartQPC is not a Present-entry timestamp.
            for key in ("DisplayedTime", "DisplayLatency", "MsBetweenDisplayChange", "MsUntilDisplayed",
                        "MsBetweenPresents", "MsInPresentAPI", "MsGPUBusy", "MsGPUTime"):
                if key in row:
                    record[key + "_ms"] = numeric(row[key], key)
            record["frame_type_observed"] = row.get("FrameType") or None
            # PresentMon v2 metrics use DisplayedTime; current metrics use
            # MsUntilDisplayed. Both writers emit NA when there is no display
            # observation. A numeric zero can be a positive value rounded for CSV.
            # MsBetweenDisplayChange describes the preceding frame's interval,
            # so it cannot substitute for either current-frame observation.
            display_column = next((key for key in ("DisplayedTime", "MsUntilDisplayed") if key in row), None)
            record["display_status_source"] = display_column
            if display_column is None or row[display_column].strip() in ("", "N/A"):
                record["display_status"] = "unavailable"
            else:
                record["display_status"] = "not_displayed" if record[display_column + "_ms"] is None else "observed"
            records.append(record)
    return {"schema_version": 1, "kind": "tajs_presentmon_import", "source": str(source.resolve()),
            "source_sha256": hashlib.sha256(contents).hexdigest(), "source_columns": fields, "clock_domain": "QPC",
            "association": "process + swapchain address + explicit lifetime; no guessed scene-frame or generated lineage",
            "unmatched_hosts": unmatched, "ambiguous_hosts": ambiguous, "records": records}


def artifact_identity(path, root=None):
    path = Path(path).resolve()
    return {"path": str(path.relative_to(root)) if root and path.is_relative_to(root) else str(path),
            "bytes": path.stat().st_size, "sha256": sha256(path)}


def bundle_identity(executable, shaders=None, project=None, artifacts=()):
    result = {"schema_version": 1, "kind": "tajs_artifact_identity", "executable": artifact_identity(executable),
              "shaders": [], "project": [], "external_artifacts": [], "gpu_measurements_performed": False}
    if shaders:
        root = Path(shaders).resolve()
        for path in sorted(root.rglob("*.dxil")):
            result["shaders"].append(artifact_identity(path, root))
    if project:
        root = Path(project).resolve()
        if not root.is_dir():
            root = root.parent
        for path in sorted(root.rglob("*")):
            if path.is_file() and (path.suffix.lower() in (".tproject", ".tscene", ".tasset", ".tbulk") or
                                   (path.suffix.lower() == ".bin" and path.parent.name == "Bulk")):
                result["project"].append(artifact_identity(path, root))
    for path in artifacts:
        result["external_artifacts"].append(artifact_identity(path))
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=default_config())
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("info")
    register = commands.add_parser("register")
    register.add_argument("tool", choices=TOOLS)
    register.add_argument("executable", type=Path)
    launch = commands.add_parser("launch")
    launch.add_argument("tool", choices=TOOLS)
    launch.add_argument("arguments", nargs=argparse.REMAINDER)
    present = commands.add_parser("presentmon")
    present.add_argument("--pid", type=int, required=True)
    present.add_argument("--seconds", type=int, default=10)
    present.add_argument("--output", type=Path, required=True)
    present.add_argument("--track-frame-type", action="store_true")
    imported = commands.add_parser("import-presentmon")
    imported.add_argument("source", type=Path)
    imported.add_argument("--pid", type=int)
    imported.add_argument("--anchors", type=Path)
    imported.add_argument("--output", type=Path, required=True)
    identity = commands.add_parser("identity")
    identity.add_argument("--executable", type=Path, required=True)
    identity.add_argument("--shaders", type=Path)
    identity.add_argument("--project", type=Path)
    identity.add_argument("--artifact", action="append", type=Path, default=[])
    identity.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    config = load_config(args.config)
    if args.command == "info":
        print(json.dumps(inspect_tools(config), indent=2))
    elif args.command == "register":
        executable = args.executable.resolve(strict=True)
        if not executable.is_file():
            raise ValueError("Expected an executable file")
        config["tools"][args.tool] = str(executable)
        args.config.parent.mkdir(parents=True, exist_ok=True)
        temporary = args.config.with_suffix(".writing")
        with temporary.open("w", encoding="utf-8") as file:
            json.dump(config, file, indent=2)
        os.replace(temporary, args.config)
    elif args.command == "launch":
        executable = resolve_tool(args.tool, config)
        if executable is None:
            raise ValueError(f"Register a local {args.tool} executable first")
        arguments = args.arguments[1:] if args.arguments[:1] == ["--"] else args.arguments
        child = subprocess.Popen([str(executable), *arguments], shell=False)
        print(json.dumps({"pid": child.pid, "tool": args.tool, "capture_verified": False}))
    elif args.command == "presentmon":
        if args.pid <= 0 or not 1 <= args.seconds <= 3600:
            raise ValueError("PID must be positive and capture duration must be 1..3600 seconds")
        executable = resolve_tool("presentmon", config)
        if executable is None:
            raise ValueError("Register a local PresentMon executable first")
        if args.output.exists():
            raise ValueError("Capture output already exists")
        args.output.parent.mkdir(parents=True, exist_ok=True)
        command = [str(executable), "--process_id", str(args.pid), "--qpc_time", "--timed", str(args.seconds),
                   "--terminate_after_timed", "--no_console_stats", "--output_file", str(args.output.resolve()),
                   "--session_name", f"TajsEngine-{os.getpid()}-{time.time_ns()}"]
        if args.track_frame_type:
            command.append("--track_frame_type")
        status = run_external(command, Path(str(args.output) + ".log"), args.seconds + 30)
        status.update(command=command, executable_sha256=sha256(executable), elevated_by_engine=False,
                      frame_type_qualification="provider dependent; no classification is guessed")
        status["artifact_exists"] = args.output.is_file() and args.output.stat().st_size > 0
        write_new(Path(str(args.output) + ".capture.json"), status)
        if status["exit_code"] or not status["artifact_exists"]:
            raise RuntimeError("PresentMon did not produce a successful nonempty capture; inspect its log")
    elif args.command == "import-presentmon":
        anchors = read_json(args.anchors) if args.anchors else []
        write_new(args.output, import_presentmon(args.source, args.pid, anchors))
    elif args.command == "identity":
        write_new(args.output, bundle_identity(args.executable, args.shaders, args.project, args.artifact))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError) as error:
        print(f"Diagnostics tools: {error}", file=sys.stderr)
        raise SystemExit(1)
