"""Run resumable hardware render smoke checks from a pinned glTF corpus inventory.

One native probe reuses the engine Device/Renderer across the selected sources.
Completion, valid artifacts, finite radiance, and provider fallbacks are reported
separately. This does not qualify visual fidelity, animation, material variants,
or extension semantics. The original sources and user projects are read-only.
"""

import argparse
from array import array
from collections import Counter
from datetime import datetime, timezone
import fnmatch
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import struct
import subprocess
import sys
import time
import zlib

from gltf_samples import CORPUS_REVISION, digest, git_output, semantic_obligations


def utc_now():
    return datetime.now(timezone.utc).isoformat()


def finite_json_number(text):
    value = float(text)
    if not math.isfinite(value):
        raise ValueError("Nonfinite JSON number")
    return value


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"), parse_float=finite_json_number,
                      parse_constant=finite_json_number)


def write_json(path, value):
    pending = path.with_suffix(path.suffix + ".pending")
    pending.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    # A Windows reader can briefly deny replacement while inspecting a report.
    # Keep atomic publication, retry only sharing/access conflicts, and retain
    # the completed pending file if the bounded retry still cannot publish it.
    for attempt in range(8):
        try:
            pending.replace(path)
            return
        except PermissionError as error:
            if getattr(error, "winerror", None) not in (5, 32, 33) or attempt == 7:
                raise
            time.sleep(min(.05 * 2 ** attempt, .5))


def object_digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def check_corpus(corpus, revision):
    actual = git_output(corpus, "rev-parse", "HEAD")
    status = git_output(corpus, "status", "--porcelain", "--untracked-files=all")
    if actual != revision or status:
        raise ValueError(f"Render qualification requires clean corpus revision {revision}; got {actual}, dirty={bool(status)}")
    return {"path": str(corpus), "expected_revision": revision, "actual_revision": actual, "clean": True, "pinned": True}


def inventory_records(inventory, corpus, revision):
    expected = inventory.get("corpus", {}).get("expected_revision", inventory.get("revision"))
    if expected != revision:
        raise ValueError("Inventory revision differs from the requested corpus pin")
    entries = inventory.get("results", inventory.get("samples"))
    if not isinstance(entries, list) or not entries:
        raise ValueError("Expected a gltf_samples.py report or the checked-in compact corpus inventory")
    records, seen = [], set()
    models = (corpus / "Models").resolve(strict=True)
    for entry in entries:
        relative = PurePosixPath(entry["path"])
        if relative.is_absolute() or ".." in relative.parts or relative.suffix.lower() not in (".gltf", ".glb"):
            raise ValueError(f"Unsafe or unsupported source path in inventory: {relative}")
        source = (models / Path(*relative.parts)).resolve(strict=True)
        if models not in source.parents or relative.as_posix() in seen:
            raise ValueError(f"Duplicate or external corpus source: {relative}")
        seen.add(relative.as_posix())
        record = dict(entry)
        record.update(path=relative.as_posix(), source=str(source), model=relative.parts[0],
                      variant=relative.parts[1] if len(relative.parts) > 2 else "(root)")
        records.append(record)
    return records


def runtime_identity(args):
    # A shader-only change need not change the executable. Resume therefore
    # keys completed samples by the staged shader/runtime bytes as well.
    shader_paths = sorted(args.assets.rglob("*.dxil"))
    if not shader_paths:
        raise ValueError("The shader assets directory contains no staged DXIL")
    files = [{"path": str(path), "sha256": digest(path)} for path in shader_paths]
    runtime_paths = sorted(set(args.probe_exe.parent.glob("*.dll")) |
                           set((args.probe_exe.parent / "D3D12").glob("*.dll")))
    files.extend({"path": str(path), "sha256": digest(path)} for path in runtime_paths)
    result = {"probe": {"path": str(args.probe_exe), "sha256": digest(args.probe_exe)}, "runtime_files": files,
              "driver_script_sha256": digest(Path(__file__))}
    if args.exe:
        result["editor"] = {"path": str(args.exe), "sha256": digest(args.exe)}
    return result


def inspect_png(path, expected_size):
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("Invalid PNG signature")
    cursor, header, payload, ended = 8, None, bytearray(), False
    while cursor < len(data):
        if cursor + 12 > len(data):
            raise ValueError("Truncated PNG chunk")
        length, = struct.unpack_from(">I", data, cursor)
        kind = data[cursor + 4:cursor + 8]
        chunk = data[cursor + 8:cursor + 8 + length]
        if cursor + length + 12 > len(data):
            raise ValueError("Truncated PNG payload")
        crc, = struct.unpack_from(">I", data, cursor + 8 + length)
        if zlib.crc32(kind + chunk) != crc:
            raise ValueError("PNG chunk checksum mismatch")
        if kind == b"IHDR":
            if header is not None or length != 13 or cursor != 8:
                raise ValueError("Invalid PNG image header")
            header = struct.unpack(">IIBBBBB", chunk)
        elif kind == b"IDAT":
            payload.extend(chunk)
        elif kind == b"IEND":
            ended = length == 0 and cursor + 12 == len(data)
            break
        cursor += length + 12
    if not header or not ended or list(header[:2]) != expected_size:
        raise ValueError("PNG dimensions or completion marker do not match the capture")
    width, height, bits, color, compression, filtering, interlace = header
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color)
    if not channels or bits not in (1, 2, 4, 8, 16) or compression or filtering or interlace:
        raise ValueError("Unexpected PNG capture encoding")
    row_bytes = (width * channels * bits + 7) // 8 + 1
    decoder = zlib.decompressobj()
    decoded = decoder.decompress(payload, row_bytes * height + 1)
    if not decoder.eof or decoder.unused_data or len(decoded) != row_bytes * height:
        raise ValueError("PNG scanlines are incomplete or have an unexpected size")
    if any(decoded[row * row_bytes] > 4 for row in range(height)):
        raise ValueError("Invalid PNG scanline filter")
    return {"status": "passed", "width": width, "height": height, "sha256": digest(path), "bytes": len(data)}


def inspect_pfm(path, expected_size):
    with path.open("rb") as source:
        if source.readline().strip() != b"PF":
            raise ValueError("Expected RGB PFM radiance")
        size = list(map(int, source.readline().split()))
        scale = float(source.readline())
        if size != expected_size or not math.isfinite(scale) or scale == 0:
            raise ValueError("PFM extent or scale does not match the capture")
        values = array("f")
        try:
            values.fromfile(source, size[0] * size[1] * 3)
        except EOFError as error:
            raise ValueError("Incomplete PFM pixel payload") from error
        if source.read(1):
            raise ValueError("Unexpected trailing PFM data")
    if (scale < 0) != (sys.byteorder == "little"):
        values.byteswap()
    nonfinite = sum(not math.isfinite(value) for value in values)
    result = {"status": "failed" if nonfinite else "passed", "width": size[0], "height": size[1],
              "components": len(values), "nonfinite_components": nonfinite, "sha256": digest(path),
              "bytes": path.stat().st_size}
    if not nonfinite:
        result.update(minimum=min(values) * abs(scale), maximum=max(values) * abs(scale),
                      mean=math.fsum(values) * abs(scale) / len(values),
                      negative_components=sum(value < 0 for value in values), nonzero_components=sum(value != 0 for value in values))
    return result


def capture_result(entry, native, settings):
    if native.get("key") != entry["key"] or Path(native.get("source", "")).resolve() != Path(entry["source"]):
        raise ValueError("Probe result identity does not match its inventory source")
    result = {"native_probe": native, "render_completion": {"status": native.get("status", "failed")},
              "artifacts": {"status": "not_run"}, "finite_linear_pixels": {"status": "not_run"},
              "provider_fallbacks": {"status": "not_run"},
              "visual_fidelity": {"status": "not_run"}, "semantic_fidelity": {"status": "not_run"}}
    if native.get("status") != "passed":
        result.update(status="failed", reason=native.get("error", "Native capture failed"))
        return result
    if native.get("backend", {}).get("hardware") is not True:
        raise ValueError("The probe did not verify a hardware DXGI adapter")
    report_path = Path(entry["directory"]) / "capture.json"
    report = read_json(report_path)
    if report.get("schema_version") != 1 or report.get("status") != "success" or report.get("resolution") != settings["size"]:
        raise ValueError("Invalid capture report version, status or extent")
    scene, = report["scenes"]
    captured, = scene["captures"]
    if Path(scene["path"]).resolve() != Path(entry["source"]):
        raise ValueError("Capture report refers to a different source")
    expected_output = "path-reference" if settings["mode"] == "path" else "lighting"
    if captured["output"] != expected_output:
        raise ValueError(f"Expected capture output {expected_output}, got {captured['output']}")
    if settings["mode"] == "path" and (captured["requested_samples_per_pixel"] != 1 or captured["samples_per_pixel"] != 1):
        raise ValueError("The path smoke capture did not complete exactly one requested sample")
    artifacts = {}
    for kind, suffix in (("display", ".png"), ("linear", ".pfm")):
        path = Path(captured["artifacts"][kind]).resolve(strict=True)
        if path.parent != Path(entry["directory"]) or path.suffix.lower() != suffix:
            raise ValueError("Capture artifact is outside the isolated sample attempt")
        artifacts[kind] = {"path": str(path), **(inspect_png(path, settings["size"]) if kind == "display"
                                                else inspect_pfm(path, settings["size"]))}
    fallback_rows = [{"provider": name, **choice} for name, choice in captured["providers"].items() if choice.get("fallback")]
    finite = artifacts["linear"]
    result.update(status="passed" if finite["status"] == "passed" else "failed",
                  capture_report={"path": str(report_path), "sha256": digest(report_path)},
                  artifacts={"status": "passed", **artifacts}, finite_linear_pixels=finite,
                  providers=captured["providers"], stages=captured["stages"],
                  provider_fallbacks={"status": "reported", "entries": fallback_rows},
                  camera=captured["camera"], linear_product=captured["linear_product"],
                  samples_per_pixel=captured["samples_per_pixel"], scene_uploads=scene["uploads"])
    return result


def cache_valid(attempt, fingerprint):
    if attempt.get("fingerprint") != fingerprint or attempt.get("status") != "passed":
        return False
    try:
        for artifact in (attempt["capture_report"], attempt["artifacts"]["display"], attempt["artifacts"]["linear"]):
            if digest(Path(artifact["path"])) != artifact["sha256"]:
                return False
        return True
    except (OSError, KeyError, TypeError):
        return False


def summary(records, fingerprint):
    current = [next((attempt for attempt in reversed(record["attempts"]) if attempt.get("fingerprint") == fingerprint), {})
               for record in records]
    return {"selected": len(records), "models": len({record["model"] for record in records}),
            "render_smoke": dict(Counter(attempt.get("status", "not_run") for attempt in current)),
            "finite_linear_pixels": dict(Counter(attempt.get("finite_linear_pixels", {}).get("status", "not_run") for attempt in current)),
            "fallback_reasons": dict(Counter(row["fallback"] for attempt in current
                                               for row in attempt.get("provider_fallbacks", {}).get("entries", []))),
            "visual_fidelity_verified": 0, "semantic_fidelity_verified": 0}


def run_batch(args, records, report, settings, fingerprint):
    batches = args.output / "batches"
    batches.mkdir(exist_ok=True)
    batch = batches / f"{len(list(batches.iterdir())) + 1:04d}"
    batch.mkdir()
    entries = []
    attempts = {}
    for record in records:
        folder = args.output / "samples" / record["key"] / f"attempt-{len(record['attempts']) + 1:03d}"
        folder.mkdir(parents=True)
        entry = {"key": record["key"], "source": record["source"], "relative_path": record["path"], "directory": str(folder)}
        entries.append(entry)
        attempt = {"fingerprint": fingerprint, "status": "running", "started_utc": utc_now(), "directory": str(folder),
                   "source": record["source"], "source_sha256": record["source_sha256"],
                   "executable": report["runs"][-1]["runtime"]["probe"],
                   "render_completion": {"status": "not_run"}, "artifacts": {"status": "not_run"},
                   "finite_linear_pixels": {"status": "not_run"}, "provider_fallbacks": {"status": "not_run"},
                   "visual_fidelity": {"status": "not_run"}, "semantic_fidelity": {"status": "not_run"}}
        record["attempts"].append(attempt)
        attempts[record["key"]] = (record, attempt)
    manifest_path = batch / "manifest.json"
    command = [str(args.probe_exe), *([] if args.legacy_probe else ["--gltf-render-probe"]), str(manifest_path)]
    manifest = {"schema_version": 1, "batch_directory": str(batch), "shader_assets": str(args.assets),
                "derived_cache": str(args.output / "DerivedData"), "width": settings["size"][0], "height": settings["size"][1],
                "mode": settings["mode"], "gpu_validation": args.validate, "samples": entries}
    write_json(manifest_path, manifest)
    environment_overrides = {"LOCALAPPDATA": str(args.output / "Profile"), "TAJSENGINE_DERIVED_DATA": str(args.output / "DerivedData")}
    for record, attempt in attempts.values():
        attempt.update(executed_command=command, manifest_sha256=digest(manifest_path),
                       environment_overrides=environment_overrides, batch_log=str(batch / "process.log"))
        if args.exe:
            equivalent = [str(args.exe), "--open", record["source"], "--capture-dir", attempt["directory"],
                          "--capture-report", str(Path(attempt["directory"]) / "capture.json"), "--size", args.size, "--no-ao"]
            equivalent.extend(["--path-samples", "1", "--path-bounces", "1"] if args.mode == "path"
                              else ["--technique", "hard", "--output", "lighting", "--linear"])
            if args.validate:
                equivalent.append("--validate")
            attempt["equivalent_editor_command_not_executed"] = equivalent
    completed = set()
    next_result = 0

    def harvest():
        nonlocal next_result
        while next_result < len(entries):
            entry = entries[next_result]
            path = Path(entry["directory"]) / "probe-result.json"
            if not path.is_file():
                break
            record, attempt = attempts[entry["key"]]
            try:
                native = read_json(path)
                attempt.update(native_probe=native, render_completion={"status": native.get("status", "failed")})
                attempt.update(capture_result(entry, native, settings))
            except (OSError, ValueError, KeyError, TypeError) as error:
                attempt.update(status="failed", reason=f"Capture validation failed: {error}",
                               artifacts={"status": "failed", "reason": str(error)})
            attempt["finished_utc"] = utc_now()
            write_json(Path(entry["directory"]) / "result.json", {"source": {k: record[k] for k in ("path", "model", "variant", "source_sha256")},
                                                                    **attempt})
            completed.add(entry["key"])
            next_result += 1
            report["summary"] = summary(report["selected_records"], fingerprint)
            write_json(args.output / "report.json", {k: v for k, v in report.items() if k != "selected_records"})
            print(f"[{report['summary']['render_smoke'].get('passed', 0)}/{len(report['selected_records'])} passed] "
                  f"{record['path']}: {attempt['status']}", flush=True)

    write_json(args.output / "report.json", {k: v for k, v in report.items() if k != "selected_records"})
    started, active_since, active_key, state, timeout = time.monotonic(), time.monotonic(), None, {}, None
    process = None

    def observe_state():
        nonlocal state, active_key, active_since
        try:
            state = read_json(batch / "state.json")
        except (OSError, ValueError):
            return
        key = state.get("key")
        if key and key != active_key:
            if key not in attempts:
                raise ValueError("Native probe reported a sample outside its manifest")
            active_key, active_since = key, time.monotonic()
            print(f"Rendering {attempts[key][0]['path']} ({state.get('phase', 'unknown')})", flush=True)

    try:
        with (batch / "process.log").open("wb") as log:
            process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT,
                                       cwd=batch, env=dict(os.environ, **environment_overrides))
            report["runs"][-1].setdefault("batches", []).append({"directory": str(batch), "command": command, "pid": process.pid})
            while process.poll() is None:
                harvest()
                observe_state()
                elapsed = time.monotonic() - (active_since if active_key else started)
                budget = args.timeout if active_key else args.startup_timeout
                if elapsed > budget:
                    timeout = {"seconds": round(elapsed, 3), "budget_seconds": budget, "state": state}
                    process.kill()
                    break
                time.sleep(.25)
            process.wait(timeout=30)
            observe_state()
            harvest()
    finally:
        if process is not None and process.poll() is None:
            process.kill()
            process.wait(timeout=30)
        if process is not None:
            write_json(batch / "execution.json", {"command": command, "exit_code": process.returncode,
                                                    "seconds": round(time.monotonic() - started, 3), "timeout": timeout})
    if timeout and active_key and active_key not in completed:
        record, attempt = attempts[active_key]
        attempt.update(status="timeout", finished_utc=utc_now(), reason="Native sample exceeded its bounded timeout", timeout=timeout,
                       render_completion={"status": "timeout"})
        write_json(Path(attempt["directory"]) / "result.json", {"path": record["path"], **attempt})
        completed.add(active_key)
    elif process.returncode and next_result < len(entries) and active_key and active_key not in completed:
        record, attempt = attempts[active_key]
        attempt.update(status="failed", finished_utc=utc_now(), reason="Native probe exited before completing this sample",
                       exit_code=process.returncode, render_completion={"status": "failed"})
        write_json(Path(attempt["directory"]) / "result.json", {"path": record["path"], **attempt})
        completed.add(active_key)
    for record, attempt in attempts.values():
        if record["key"] not in completed:
            attempt.update(status="not_run", reason="Probe stopped before this sample completed")
    return [record for record in records if record["key"] not in completed], bool(active_key or completed)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inventory", type=Path, required=True)
    parser.add_argument("--corpus", type=Path, help="Defaults to the inventory report's recorded corpus path")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--probe-exe", type=Path, help="Standalone probe for validating historical builds")
    parser.add_argument("--exe", type=Path, help="TajsEngine executable with the render-probe mode")
    parser.add_argument("--assets", type=Path, help="Staged shaders, defaulting to assets next to the executable")
    parser.add_argument("--revision", default=CORPUS_REVISION)
    parser.add_argument("--model", action="append", default=[])
    parser.add_argument("--variant", action="append", default=[])
    parser.add_argument("--limit", type=int)
    parser.add_argument("--size", default="128x96")
    parser.add_argument("--mode", choices=("lighting", "path"), default="lighting")
    parser.add_argument("--timeout", type=float, default=180, help="Maximum seconds per source import/upload/render/readback")
    parser.add_argument("--startup-timeout", type=float, default=180)
    parser.add_argument("--max-restarts", type=int, default=8)
    parser.add_argument("--resume", action="store_true")
    parser.add_argument("--retry-failed", action="store_true")
    parser.add_argument("--validate", action="store_true", help="Enable the engine's D3D12 GPU validation mode")
    args = parser.parse_args(argv)
    if (not re.fullmatch(r"[0-9a-f]{40}", args.revision) or not re.fullmatch(r"[1-9][0-9]*x[1-9][0-9]*", args.size)
            or args.timeout <= 0 or args.startup_timeout <= 0 or args.max_restarts < 0 or (args.limit is not None and args.limit <= 0)):
        parser.error("Expected a reviewed full SHA-1, positive extents/timeouts/limit, and a nonnegative restart count")
    size = list(map(int, args.size.split("x")))
    if max(size) > 4096:
        parser.error("Smoke capture dimensions must not exceed 4096")
    args.inventory = args.inventory.resolve(strict=True)
    inventory = read_json(args.inventory)
    corpus_path = args.corpus or inventory.get("corpus", {}).get("path")
    if not corpus_path:
        parser.error("This compact inventory requires --corpus")
    args.corpus = Path(corpus_path).resolve(strict=True)
    args.output = args.output.resolve()
    if not (args.exe or args.probe_exe):
        parser.error("Specify --exe.")
    args.legacy_probe = args.probe_exe is not None
    args.probe_exe = (args.probe_exe or args.exe).resolve(strict=True)
    args.assets = (args.assets or args.probe_exe.parent / "assets").resolve(strict=True)
    if args.exe:
        args.exe = args.exe.resolve(strict=True)
    if args.output == args.corpus or args.corpus in args.output.parents:
        parser.error("Render artifacts must be outside the source corpus")
    corpus = check_corpus(args.corpus, args.revision)
    sources = inventory_records(inventory, args.corpus, args.revision)
    sources = [record for record in sources if (not args.model or any(fnmatch.fnmatchcase(record["model"], pat) for pat in args.model))
               and (not args.variant or any(fnmatch.fnmatchcase(record["variant"], pat) for pat in args.variant))]
    if args.limit:
        sources = sources[:args.limit]
    if not sources or any("inventory_error" in record for record in sources):
        raise ValueError("The selection is empty or includes an inventory error")
    for record in sources:
        actual = digest(Path(record["source"]))
        if record.get("source_sha256", actual) != actual:
            raise ValueError(f"Source bytes changed since inventory: {record['path']}")
        record["source_sha256"] = actual
    runtime = runtime_identity(args)
    settings = {"size": size, "mode": args.mode, "gpu_validation": args.validate, "hardware": True,
                "frames": 1, "path_samples": 1 if args.mode == "path" else None, "path_bounces": 1 if args.mode == "path" else None,
                "ambient_occlusion": False, "source_camera": "engine automatic model framing", "animation_time": "default pose"}
    fingerprint = object_digest({"runtime": runtime, "settings": settings, "corpus_revision": args.revision})
    report_path = args.output / "report.json"
    if args.resume:
        report = read_json(report_path)
        if report.get("schema_version") != 1 or report.get("kind") != "gltf_hardware_render_smoke" or report["corpus"] != corpus:
            raise ValueError("Resume output belongs to a different corpus or report schema")
    else:
        args.output.mkdir(parents=True, exist_ok=False)
        report = {"schema_version": 1, "kind": "gltf_hardware_render_smoke", "created_utc": utc_now(), "corpus": corpus,
                  "inventory": {"path": str(args.inventory), "sha256": digest(args.inventory)}, "runs": [], "results": [],
                  "acceptance": "Successful rendering and finite artifacts are smoke evidence only; visual fidelity, animated poses, "
                                "material variants, and extension semantics remain unverified."}
    existing = {record["path"]: record for record in report["results"]}
    selected = []
    for source in sources:
        record = existing.get(source["path"])
        if record is None:
            record = {key: source[key] for key in ("path", "source", "model", "variant", "source_sha256")}
            record.update(key=re.sub(r"[^A-Za-z0-9_-]", "_", source["model"])[:48] + "-" + object_digest(source["path"])[:12],
                          features=source.get("features", []), extensions=source.get("extensions_used", []), attempts=[],
                          prior_import_status=source.get("import", {}).get("status", "not_recorded"),
                          semantic_obligations=semantic_obligations(source.get("features", []), source.get("extensions_used", [])))
            record["non_triangle_raster_primary_limit"] = any(f"primitive_mode:{mode}" in record["features"] for mode in range(4))
            report["results"].append(record)
        if record["source_sha256"] != source["source_sha256"]:
            raise ValueError(f"Saved render output has a different source hash: {source['path']}")
        selected.append(record)
    report["selected_records"] = selected  # Internal references; excluded from serialized reports.
    report["selection"] = {"models": args.model, "variants": args.variant, "limit": args.limit, "documents": len(selected)}
    report["runs"].append({"started_utc": utc_now(), "fingerprint": fingerprint, "runtime": runtime, "settings": settings,
                           "timeout_seconds": args.timeout, "startup_timeout_seconds": args.startup_timeout, "max_restarts": args.max_restarts})
    pending = []
    for record in selected:
        current = next((attempt for attempt in reversed(record["attempts"]) if attempt.get("fingerprint") == fingerprint), {})
        if cache_valid(current, fingerprint):
            continue
        if current.get("status") in ("failed", "timeout") and not args.retry_failed:
            continue
        pending.append(record)
    interrupted = False
    try:
        for restart in range(args.max_restarts + 1):
            if not pending:
                break
            pending, progressed = run_batch(args, pending, report, settings, fingerprint)
            if not progressed:
                break
    except KeyboardInterrupt:
        interrupted = True
    finally:
        report["summary"] = summary(selected, fingerprint)
        report["runs"][-1].update(finished_utc=utc_now(), interrupted=interrupted, summary=report["summary"])
        report.pop("selected_records", None)
        # Corpus cleanliness covers external images/buffers as well as the source
        # documents. Source hashes independently guard the inventoried inputs.
        report["source_preservation"] = {"status": "passed"}
        try:
            check_corpus(args.corpus, args.revision)
            for record in selected:
                if digest(Path(record["source"])) != record["source_sha256"]:
                    raise ValueError(f"Source changed during capture: {record['path']}")
        except (OSError, RuntimeError, ValueError) as error:
            report["source_preservation"] = {"status": "failed", "reason": str(error)}
        write_json(report_path, report)
    print(json.dumps(report["summary"], indent=2))
    print(f"Report: {report_path}")
    if interrupted:
        return 130
    return 0 if report["summary"]["render_smoke"] == {"passed": len(selected)} and report["source_preservation"]["status"] == "passed" else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError, KeyError, TypeError) as error:
        print(f"glTF render smoke validation failed: {error}", file=sys.stderr)
        sys.exit(2)
