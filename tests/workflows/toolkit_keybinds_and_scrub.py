"""Verify editor shortcut persistence and transactional transform scrubbing."""
import project_fixture as fixture_io
import argparse
import ctypes
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile

from native_editor import user32, wait_for, windows


def step(*fields):
    return "\t".join(str(field) for field in fields)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-toolkit-"))
    if args.artifacts:
        run.mkdir(parents=True)
    print(f"Artifacts: {run}", flush=True)
    env = dict(os.environ, LOCALAPPDATA=str(run / "profile"))
    project = run / "Project" / "Toolkit.tproject"
    subprocess.run([args.exe, "--project", project, "--init-project", "Toolkit workflow"], env=env, check=True, timeout=30)
    level = project.parent / "Content" / "Scenes" / "Main.tscene"
    descriptor = fixture_io.read(project)
    before_bytes = fixture_io.read(level)
    before = json.loads(before_bytes)
    entity = before["payload"]["graph"]["entities"][0]
    number = "details.field.1"
    rotation = "details.field.11"
    scale = "details.field.16"
    row = f"outliner.entity.{entity['id']}"

    motion_sent = run / "motion.sent"

    def interrupt_scrub(process, output):
        def preview_window():
            if process.poll() is not None:
                raise RuntimeError("Editor exited before the scrub preview")
            for line in output.read_text(encoding="utf-8", errors="replace").splitlines(keepends=True):
                if line.startswith('{"op":"snapshot"') and line.endswith("\n"):
                    event = json.loads(line)
                    if event.get("label") == "preview":
                        return event["window_handle"]

        host = wait_for(preview_window, "scripted scrub preview")
        # Send a client mouse move only to the fixture window. Leave the
        # desktop cursor alone and require delivery before resuming the script.
        if host not in windows(process.pid, "TajsEngineEditor"):
            raise RuntimeError("The scrub window no longer belongs to the test editor")
        result = ctypes.c_size_t()
        if not user32.SendMessageTimeoutW(host, 0x0200, 0, (200 << 16) | 324, 2, 2000, ctypes.byref(result)):
            raise RuntimeError("Could not deliver WM_MOUSEMOVE during the scripted drag")
        motion_sent.touch()

    def execute(name, steps, intervene=None):
        script = run / f"{name}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        output = run / f"{name}.jsonl"
        with output.open("wb") as stream:
            with subprocess.Popen(
                [args.exe, "--open", project, "--ui-script", script],
                env=env, stdout=stream, stderr=subprocess.STDOUT,
            ) as process:
                try:
                    if intervene:
                        intervene(process, output)
                    process.wait(timeout=90)
                finally:
                    if process.poll() is None:
                        process.kill()
        text = output.read_text(encoding="utf-8", errors="replace")
        if process.returncode:
            print(text[-6500:], flush=True)
            raise subprocess.CalledProcessError(process.returncode, process.args)
        return [json.loads(line) for line in text.splitlines() if line.startswith("{")]

    def observed(trace, label, widget):
        event = next(event for event in trace if event.get("label") == label)
        return next(node for node in event["nodes"] if node["id"] == widget)

    def transform(trace, label, widget=number):
        return float(observed(trace, label, widget)["value"].split()[0])

    steps = [
        step("perform", row, "activate"),
        step("perform", number, "set-value", "-2"),
        step("assert", number, "value", "-2"),
        step("pointer", "down", number, ".2", ".5"),
        step("pointer", "move", number, ".9", ".5"),
        step("snapshot", "preview"),
        step("wait-file", motion_sent),
        step("snapshot", "after-native-motion"),
        step("key", "Escape"),
        step("assert", number, "value", "-2"),
        step("pointer", "down", number, ".2", ".5"),
        step("pointer", "move", number, ".9", ".5"),
        step("pointer", "cancel", number, ".9", ".5"),
        step("assert", number, "value", "-2"),
        step("pointer", "down", number, ".2", ".5"),
        step("pointer", "move", number, ".9", ".5"),
        step("pointer", "up", number, ".9", ".5"),
        step("snapshot", "committed"),
        step("key", "Z", "ctrl"),
        step("assert", number, "value", "-2"),
        step("perform", "dock.pane.1", "focus"),
        step("key", "F10", "shift"),
        step("perform", "dock.detach_pane", "activate"),
        step("host", "details"),
        step("assert", "dock.pane.1", "focused", "true"),
        step("pointer", "down", number, ".65", ".5"),
        step("pointer", "move", number, ".15", ".5"),
        step("pointer", "up", number, ".15", ".5"),
        step("snapshot", "detached"),
        step("perform", "dock.pane.1", "focus"),
        step("key", "F10", "shift"),
        step("perform", "dock.right", "activate"),
        step("host", "main"),
        step("assert", "dock.pane.1", "focused", "true"),
        step("key", "Z", "ctrl"),
        step("assert", number, "value", "-2"),
        step("edit-activate", rotation, "-23.125", "status.save"),
        step("perform", "command.101.menu", "activate"),
        step("snapshot", "typed-rotation"),
        step("pointer", "down", rotation, ".2", ".5"),
        step("pointer", "move", rotation, ".9", ".5"),
        step("snapshot", "rotation-preview"),
        step("pointer", "up", rotation, ".9", ".5"),
        step("key", "Z", "ctrl"),
        step("snapshot", "rotation-undone"),
        step("edit-activate", scale, "-12.125", "status.save"),
        step("perform", "command.101.menu", "activate"),
        step("snapshot", "typed-scale"),
        step("pointer", "down", scale, ".2", ".5"),
        step("pointer", "move", scale, ".9", ".5"),
        step("snapshot", "scale-preview"),
        step("pointer", "up", scale, ".9", ".5"),
        step("key", "Z", "ctrl"),
        step("snapshot", "scale-undone"),
        step("perform", number, "set-value", "-2.25"),
        step("perform", "title.preferences", "activate"),
        step("perform", "settings.editor.search", "set-value", "camera_speed_mps"),
        step("assert-missing", "prefs.vsync.value"),
        step("assert", "prefs.speed.value", "label", "Movement speed (m/s)"),
        step("perform", "settings.editor.search", "set-value", ""),
        step("perform", "settings.editor.keybinds", "activate"),
        step("perform", "settings.editor.search", "set-value", "Viewport"),
        step("assert", "keybind.move-tool.name", "label", "Move tool · Viewport"),
        step("perform", "settings.editor.search", "set-value", "Save"),
        step("assert", "keybind.save.default", "label", "Default Ctrl+S"),
        step("perform", "keybind.save.capture", "activate"),
        step("assert", "keybind.save.capture", "focused", "true"),
        step("key", "Tab"),
        step("assert", "keybind.save.capture", "label", "Ctrl+S"),
        step("assert", "keybind.save.clear", "focused", "true"),
        step("perform", "keybind.save.capture", "activate"),
        step("key", "O", "ctrl"),
        step("assert", "settings.status", "label", "Already assigned to Open..."),
        step("key", "F4", "alt", "unhandled"),
        step("assert", "settings.status", "label", "Choose a shortcut available to the editor."),
        step("key", "F6"),
        step("assert", "keybind.save.capture", "label", "F6"),
        step("perform", "settings.apply", "activate"),
        step("perform", "settings.close", "activate"),
        step("perform", "status.save", "activate"),
        step("snapshot", "updated-file-menu"),
        step("key", "Escape"),
        step("key", "S", "ctrl", "unhandled"),
        step("key", "F6"),
        step("assert", "status.save", "label", "Saved"),
    ]
    report = execute("capture-and-scrub", steps, interrupt_scrub)
    assert transform(report, "after-native-motion") == transform(report, "preview"), (
        "Native pointer motion changed a scripted drag", transform(report, "preview"), transform(report, "after-native-motion")
    )
    assert -2 < transform(report, "preview") < 0, "Scrub preview did not move from the typed negative value"
    assert math.isclose(transform(report, "preview"), transform(report, "committed"), abs_tol=0.00001), (
        "Release changed the previewed value"
    )
    assert transform(report, "detached") < -2, "Detached Details did not commit the scrub"
    for field, name, expected in ((rotation, "rotation", -23.125), (scale, "scale", -12.125)):
        typed = transform(report, f"typed-{name}", field)
        assert math.isclose(typed, expected, abs_tol=.0001), (name, typed)
        assert transform(report, f"{name}-preview", field) > typed, f"{name} did not preview"
        assert math.isclose(transform(report, f"{name}-undone", field), typed, abs_tol=.0001), name
    assert observed(report, "updated-file-menu", "command.101.menu")["label"] == "Save Scene"
    assert observed(report, "updated-file-menu", "command.659.menu")["label"] == "Save All"
    saved = fixture_io.read(level)
    assert saved != before_bytes

    reopened = execute("reopen", [
        step("perform", row, "activate"),
        step("assert", number, "value", "-2.25"),
        step("perform", number, "set-value", "-3"),
        step("perform", "title.preferences", "activate"),
        step("perform", "document.tab.2", "focus"),
        step("key", "F10", "shift"),
        step("perform", "document.detach", "activate"),
        step("host", "preferences"),
        step("snapshot", "detached-settings-focus"),
        step("key", "F6"),
        step("assert", "status.save", "label", "Unsaved (1)"),
        step("key", "D", "ctrl+shift"),
        step("host", "main"),
        step("snapshot", "redocked-settings-focus"),
    ])
    for label in ("detached-settings-focus", "redocked-settings-focus"):
        snapshot = next(event for event in reopened if event.get("label") == label)
        assert any(node["id"].startswith("document.tab.") and node["focused"] for node in snapshot["nodes"]), label
    assert fixture_io.read(level) == saved, "Save from detached Settings wrote an unrelated Scene"
    execute("detached-scene-save", [
        step("perform", row, "activate"),
        step("assert", number, "value", "-2.25"),
        step("perform", number, "set-value", "-3"),
        step("perform", "document.tab.1", "focus"),
        step("key", "F10", "shift"),
        step("perform", "document.detach", "activate"),
        step("host", before["id"]),
        step("key", "F6"),
        step("assert", "status.save", "label", "Saved"),
    ])
    assert fixture_io.read(level) != saved, "The remapped shortcut did not save the detached Scene"
    validation = execute("clear-reset-and-text-priority", [
        step("perform", row, "activate"),
        step("assert", number, "value", "-3"),
        step("perform", "outliner.search", "set-value", entity["name"]),
        step("perform", "outliner.search", "focus"),
        step("key", "F2", "", "unhandled"),
        step("key", "D", "ctrl", "unhandled"),
        step("assert", "outliner.search", "focused", "true"),
        step("assert", "outliner.search", "value", entity["name"]),
        step("assert", "status.save", "label", "Saved"),
        step("key", "Escape"),
        step("perform", "outliner.search", "set-value", ""),
        step("perform", row, "focus"),
        step("key", "D", "ctrl"),
        step("assert", "status.save", "label", "Unsaved (1)"),
        step("key", "Z", "ctrl"),
        step("assert", "status.save", "label", "Saved"),
        step("perform", row, "activate"),
        step("perform", "title.preferences", "activate"),
        step("perform", "settings.editor.keybinds", "activate"),
        step("perform", "settings.editor.search", "set-value", "Save"),
        step("assert", "keybind.save.capture", "label", "F6"),
        step("perform", "keybind.save.clear", "activate"),
        step("assert", "keybind.save.capture", "label", "Unbound"),
        step("perform", "keybind.save.reset", "activate"),
        step("assert", "keybind.save.capture", "label", "Ctrl+S"),
        step("perform", "keybind.save.capture", "activate"),
        step("key", "A", "ctrl"),
        step("perform", "settings.editor.search", "set-value", "Delete selection"),
        step("perform", "keybind.delete-object.capture", "activate"),
        step("key", "F8"),
        step("perform", "settings.apply", "activate"),
        step("perform", "settings.close", "activate"),
        step("click", row, "right"),
        step("snapshot", "updated-outliner-menu"),
        step("key", "Escape"),
        step("perform", number, "set-value", "-4"),
        step("perform", number, "focus"),
        step("key", "A", "ctrl"),
        step("assert", number, "focused", "true"),
        step("assert", "status.save", "label", "Unsaved (1)"),
        step("key", "Escape"),
        step("perform", row, "focus"),
        step("key", "A", "ctrl"),
        step("assert", "status.save", "label", "Saved"),
        step("perform", "title.preferences", "activate"),
        step("perform", "settings.editor.keybinds", "activate"),
        step("perform", "keybinds.reset_all", "activate"),
        step("perform", "settings.editor.search", "set-value", "Save"),
        step("assert", "keybind.save.capture", "label", "Ctrl+S"),
        step("perform", "settings.editor.search", "set-value", "Delete selection"),
        step("assert", "keybind.delete-object.capture", "label", "Delete"),
        step("perform", "settings.apply", "activate"),
        step("perform", "settings.close", "activate"),
    ])
    assert observed(validation, "updated-outliner-menu", "outliner.context.delete")["label"].endswith("\tF8")
    distance_units = execute("distance-units", [
        step("perform", row, "activate"),
        step("assert", "transform.row.1", "label", "Position (m)"),
        step("edit-activate", number, "-0.25", "status.save"),
        step("perform", "command.101.menu", "activate"),
        step("assert", number, "value", "-0.25"),
        step("assert", "status.save", "label", "Saved"),
        step("perform", "title.preferences", "activate"),
        step("perform", "prefs.distance_unit.value", "activate"),
        step("perform", "prefs.distance_unit.choice.cm", "activate"),
        step("perform", "settings.apply", "activate"),
        step("perform", "settings.close", "activate"),
        step("assert", number, "value", "-25"),
        step("assert", "transform.row.1", "label", "Position (cm)"),
        step("assert", "status.save", "label", "Saved"),
        step("assert", scale, "value", "-12.125"),
        step("pointer", "down", number, ".2", ".5"),
        step("pointer", "move", number, ".9", ".5"),
        step("snapshot", "centimeter-scrub"),
        step("pointer", "up", number, ".9", ".5"),
        step("key", "Z", "ctrl"),
        step("assert", number, "value", "-25"),
        step("assert", "status.save", "label", "Saved"),
    ])
    assert transform(distance_units, "centimeter-scrub") > -25
    before_unit_edit = fixture_io.read(level)
    execute("distance-units-after-restart", [
        step("perform", row, "activate"),
        step("assert", number, "value", "-25"),
        step("assert", "transform.row.1", "label", "Position (cm)"),
        step("perform", number, "focus"),
        step("assert", number, "value", "-25"),
        step("key", "Escape"),
        step("perform", number, "set-value", "-25"),
        step("assert", "status.save", "label", "Saved"),
    ])
    assert fixture_io.read(level) == before_unit_edit
    assert fixture_io.read(project) == descriptor, "Personal shortcut changes modified the project descriptor"
    exposure = "project.render.exposure_ev.value"
    execute("settings-draft-lifetime", [
        step("assert-missing", "command.100"),
        step("assert-missing", "command.101"),
        step("assert-missing", "title.add"),
        step("assert-missing", "document.browse_levels"),
        step("perform", "title.preferences", "activate"),
        step("edit-activate", "prefs.speed.value", "7.25", "settings.close"),
        step("assert-missing", "modal.title"),
        step("perform", "title.preferences", "activate"),
        step("assert", "prefs.speed.value", "value", "7.25"),
        step("assert", "document.tab.3", "label", "Settings *"),
        step("perform", "settings.tab.project", "activate"),
        step("perform", "project.settings.group.8", "activate"),
        step("edit-activate", exposure, "1.25", "document.close.3"),
        step("assert-missing", "modal.title"),
        step("assert", "status.save", "label", "Unsaved (1)"),
        step("perform", "status.save", "activate"),
        step("perform", "command.646.menu", "activate"),
        step("perform", "project.settings.group.8", "activate"),
        step("assert", exposure, "value", "1.25"),
        step("perform", "document.close.4", "activate"),
        step("perform", "status.save", "activate"),
        step("perform", "command.659.menu", "activate"),
        step("assert", "status.save", "label", "Saved"),
        step("perform", "title.close", "activate"),
        step("wait-for", "modal.save", "label", "Apply"),
        step("perform", "modal.cancel", "activate"),
        step("perform", "title.preferences", "activate"),
        step("assert", "prefs.speed.value", "value", "7.25"),
        step("perform", "settings.apply", "activate"),
        step("assert", "settings.status", "label", "Preferences applied"),
    ])
    execute("reopen-both-settings-scopes", [
        step("perform", "title.preferences", "activate"),
        step("assert", "prefs.speed.value", "value", "7.25"),
        step("perform", "settings.tab.project", "activate"),
        step("perform", "project.settings.group.8", "activate"),
        step("assert", exposure, "value", "1.25"),
    ])
    print("PASS: Transform previews, capture loss, exact keyboard edits, signed values, undo and detached Details.")
    print("PASS: Search, capture, conflicts, clear, resets, hints, text priority, persistence and docked/detached dispatch.")
    print("PASS: Fixed distance units, signed keyboard entry, focus and restart persistence.")


if __name__ == "__main__":
    main()
