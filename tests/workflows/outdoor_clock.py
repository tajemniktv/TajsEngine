"""Exercise the outdoor sky clock through the native editor's UI script entry point."""

import project_fixture as fixture_io
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [str(value)]))


def test_state(counter, comparison, value, wait=False):
    return f"{'wait' if wait else 'assert'}-state\t{counter}\t{comparison}\t{value}"


def node_value(widget, expected):
    return f"assert\t{widget}\tvalue\t{expected}"


def load_json(path):
    return json.loads(fixture_io.read(path))


def sha256(path):
    if path.suffix in (".tasset", ".tscene", ".tproject"):
        return hashlib.sha256(fixture_io.read(path)).hexdigest()
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda path: Path(path).resolve(strict=True))
    parser.add_argument("--artifacts", type=Path, help="Create a directory for the project, UI traces, and report.")
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-outdoor-clock-"))
    if args.artifacts:
        run.mkdir(parents=True)
    print(f"Artifacts: {run}", flush=True)
    project = run / "Project" / "SkyClock.tproject"
    level = project.parent / "Content" / "Scenes" / "Main.tscene"
    phases = []

    def cli(*arguments):
        command = [str(args.exe), "--project", str(project), *map(str, arguments)]
        log = subprocess.run(command, capture_output=True, text=True, timeout=90,
                             env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")))
        if log.returncode:
            print(log.stdout + log.stderr)
            log.check_returncode()

    def execute(name, steps):
        script = run / f"{name}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        trace = run / f"{name}.jsonl"
        command = [str(args.exe), "--open", str(project), "--ui-script", str(script)]
        started = time.monotonic()
        with trace.open("wb") as log:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=120,
                                    env=dict(os.environ, LOCALAPPDATA=str(run / f"profile-{name}")))
        lines = trace.read_text(encoding="utf-8", errors="replace").splitlines()
        if result.returncode:
            print("\n".join(line for line in lines if not line.startswith('{"op":"snapshot"'))[-7000:], flush=True)
            result.check_returncode()
        events = [json.loads(line) for line in lines if line.startswith('{"op":')]
        assert any(event["op"] == "complete" for event in events), trace
        phases.append({"name": name, "command": command, "seconds": time.monotonic() - started,
                       "script_sha256": sha256(script), "trace_sha256": sha256(trace)})
        print(f"{name}: passed", flush=True)
        return {event["label"]: event for event in events if event["op"] == "snapshot"}

    cli("--init-project", "Outdoor clock")
    for key, setting in [("lighting_transport", "composable"), ("ao_enabled", "false"),
                         ("diffuse_indirect", "environment"), ("reconstruction_enabled", "false")]:
        cli("--set-render-setting", key, setting)
    save = [perform("status.save"), perform("command.101.menu")]
    lamp = next(entity["id"] for entity in load_json(level)["payload"]["graph"]["entities"]
                if entity["components"].get("light", {}).get("kind") == "directional")
    execute("create-sky", [
        perform(f"outliner.entity.{lamp}"), "assert-missing\tdetails.component.directional-light.active",
        perform("command.126"), perform("content.asset_search", "set-value", "__create_clock_sky__"),
        "click\tcontent.entries\tright", perform("content.asset_new.sky"),
        perform("modal.asset_value", "set-value", "Clock Sky"), perform("modal.apply"),
        perform("status.save"), perform("command.659.menu"),
    ])
    asset = next(load_json(path) for path in fixture_io.paths(project.parent, "*.tasset") if load_json(path)["name"] == "Clock Sky")
    sky_tile = f"content.asset.{asset['id']}"
    execute("assign-sky", [
        perform("command.126"), perform("content.asset_search", "set-value", "Clock Sky"), perform(sky_tile),
        perform("asset_inspector.procedural.cloud_coverage", "set-value", .37),
        perform("asset_inspector.procedural.cloud_drift_mps", "set-value", -6),
        perform("asset_inspector.procedural.mie_density", "set-value", 1.7),
        perform("command.109"), "assert\tasset_inspector.procedural.mie_density\tvalue\t1",
        perform("command.110"), "assert\tasset_inspector.procedural.mie_density\tvalue\t1.7",
        "key\tS\tctrl", perform("document.tab.1"),
        f"click\t{sky_tile}\tright", perform("asset.environment"), *save,
    ])
    assigned = next(load_json(path) for path in fixture_io.paths(project.parent, "*.tasset") if load_json(path)["name"] == "Clock Sky")
    assert "image" not in assigned["payload"]
    for key, expected in [("cloud_coverage", .37), ("cloud_drift_mps", -6), ("mie_density", 1.7)]:
        assert abs(assigned["payload"]["sky"][key] - expected) < 1e-5
    environment = load_json(level)["payload"]["settings"]["active_environment"]
    authored = f"outliner.entity.{environment}"
    clock = "details.environment.clock."
    editor_clock = "sky_clock_seconds"
    preview_clock = "sky_clock_preview_seconds"
    active = [perform(authored)]
    steps = [*active, perform(clock + "enabled"), *[perform(clock + key, "set-value", setting) for key, setting in [
        ("date", "2026-04-02"), ("latitude", 34.25), ("longitude", -1.5), ("utc_offset", 1), ("minutes_per_second", 240),
    ]], *save, test_state(editor_clock, "eq", 43200, True), "snapshot\tClock setup"]
    setup = execute("author-clock", steps)["Clock setup"]
    nodes = {node["id"]: node for node in setup["nodes"]}
    field = clock + "hours"
    # Scroll to the bottom if the Details panel has a scrollbar. The clock rows
    # follow the environment fields and remain in its body after this scroll.
    scroll = [perform("details.scroll", "set-value", 1000)] if "details.scroll" in nodes else []

    def pointer(action, u):
        return f"pointer\t{action}\t{field}\t{u}\t0.5"

    day_field = clock + "date"
    execute("scrub-step-play-and-save", [
        *active, *scroll, test_state(editor_clock, "eq", 43200, True), "remember\tbase_frames\tscene_frames",
        pointer("down", .2), pointer("move", .47), test_state(preview_clock, "gt", 43200, True),
        "remember\tfirst_preview\t" + preview_clock,
        # Leave room for the following five-minute step before the separate midnight check.
        pointer("move", .60), test_state(preview_clock, "gt", "$first_preview", True),
        "remember\tlast_preview\t" + preview_clock,
        test_state("scene_frames", "gt", "$base_frames", True), "assert\tdocument.tab.1\tlabel\tMain",
        "snapshot\tTwo preview sky states published without changing the saved Level",
        pointer("up", .60), "assert\tdocument.tab.1\tlabel\tMain *",
        test_state(editor_clock, "eq", "$last_preview", True), test_state(preview_clock, "eq", 0),
        perform("command.109"), "assert\tdocument.tab.1\tlabel\tMain", test_state(editor_clock, "eq", 43200, True),
        perform("command.110"), test_state(editor_clock, "eq", "$last_preview", True),
        perform(clock + "next"), test_state(editor_clock, "gt", "$last_preview", True),
        "remember\tbefore_play\t" + editor_clock, perform(clock + "playing"),
        test_state(editor_clock, "gt", "$before_play", True), perform(clock + "playing"),
        f"wait-for\t{clock}playing\tlabel\tPlay sky clock", "remember\tpaused\t" + editor_clock,
        "wait\t500", test_state(editor_clock, "eq", "$paused"),
        "snapshot\tPlayback advanced and paused at the displayed clock time",
        perform(field, "set-value", "23.9375"), perform(clock + "next"),
        test_state(editor_clock, "eq", 75, True), node_value(day_field, "2026-04-03"), *save,
        "assert\tdocument.tab.1\tlabel\tMain", "snapshot\tStep crossed midnight and saved the new date",
    ])
    saved = fixture_io.read(level)

    def saved_clock():
        return next(entity["components"]["environment"]["sky_clock"] for entity in load_json(level)["payload"]["graph"]["entities"]
                    if entity["id"] == environment)

    native = saved_clock()
    assert native["date"] == 20260403 and abs(native["hours"] * 3600 - 75) < .001 and not native["playing"], native
    assert (native["latitude_degrees"], native["longitude_degrees"], native["utc_offset_hours"], native["minutes_per_second"]) == (34.25, -1.5, 1, 240)
    previews = [perform("viewport.mode"), perform("mode.previews")]
    execute("reopen-clock", [
        *active, node_value(day_field, "2026-04-03"), node_value(clock + "latitude", "34.25"),
        node_value(clock + "longitude", "-1.5"), node_value(clock + "utc_offset", "1"),
        test_state(editor_clock, "eq", 75, True), "assert\tdocument.tab.1\tlabel\tMain",
        "snapshot\tReopened authoring state and scene match the saved clock",
        *previews, perform("preview.sky"), test_state(editor_clock, "gt", 75, True),
        *previews, perform("preview.sky"), "wait\t200", "remember\tpaused_preview\t" + editor_clock,
        "wait\t250", test_state(editor_clock, "eq", "$paused_preview"),
        *previews, perform("preview.reset"), test_state(editor_clock, "eq", 75, True),
        "assert\tdocument.tab.1\tlabel\tMain", "assert\tstatus.save\tlabel\tSaved",
    ])
    assert fixture_io.read(level) == saved
    at_end = [f"wait-for\t{clock}playing\tlabel\tUse final clock time", test_state(editor_clock, "eq", 86400, True)]
    execute("stop-at-calendar-end", [
        *active, perform(day_field, "set-value", "2100-12-31"), perform(field, "set-value", "23.99"),
        perform(clock + "playing"), *at_end, *save, "assert\tdocument.tab.1\tlabel\tMain",
        "wait\t300", "remember\tstopped_frames\tscene_frames", "wait\t500",
        test_state("scene_frames", "gt", "$stopped_frames", True), test_state(editor_clock, "eq", 86400),
        "snapshot\tPlayback stopped at the calendar endpoint while the viewport stayed live",
    ])
    start = saved_clock()
    assert start["date"] == 21001231 and abs(start["hours"] - 23.99) < .00001 and start["playing"], start
    execute("keep-calendar-end", [
        *active, *at_end, "assert\tdocument.tab.1\tlabel\tMain", perform(clock + "playing"),
        f"wait-for\t{clock}playing\tlabel\tPlay sky clock", "assert\tdocument.tab.1\tlabel\tMain *", *save,
        "snapshot\tKeeping the final time is an explicit authoring edit",
    ])
    endpoint = saved_clock()
    assert endpoint["date"] == 21001231 and 23.999 < endpoint["hours"] < 24 and not endpoint["playing"], endpoint
    (run / "report.json").write_text(json.dumps({"exe_sha256": sha256(args.exe), "backend": "hardware",
                                                "level_sha256": sha256(level), "clock": native,
                                                "endpoint_clock": endpoint, "phases": phases}, indent=2) + "\n")


if __name__ == "__main__":
    main()
