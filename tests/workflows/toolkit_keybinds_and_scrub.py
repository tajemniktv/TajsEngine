"""Verify editor shortcut persistence and transactional transform scrubbing."""
import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile


def step(*fields):
    return "\t".join(str(field) for field in fields)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--warp", action="store_true")
    args = parser.parse_args()
    run = Path(tempfile.mkdtemp(prefix="tajs-toolkit-"))
    print(f"Artifacts: {run}", flush=True)
    env = dict(os.environ, LOCALAPPDATA=str(run / "profile"))
    project = run / "Project" / "Toolkit.tproject"
    subprocess.run([args.exe, "--project", project, "--init-project", "Toolkit workflow"], env=env, check=True, timeout=30)
    level = project.parent / "Content" / "Levels" / "Main.tlevel"
    before_bytes = level.read_bytes()
    before = json.loads(before_bytes)
    entity = before["graph"]["entities"][0]["id"]
    number = "details.field.1"

    def execute(name, steps):
        script = run / f"{name}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        output = run / f"{name}.jsonl"
        with output.open("wb") as stream:
            result = subprocess.run(
                [args.exe, "--open", project, *(["--warp"] if args.warp else []), "--ui-script", script],
                env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=90,
            )
        text = output.read_text(encoding="utf-8", errors="replace")
        if result.returncode:
            print(text[-6500:], flush=True)
            result.check_returncode()
        return [json.loads(line) for line in text.splitlines() if line.startswith("{")]

    def transform(snapshot, label):
        node = next(node for event in snapshot if event.get("label") == label
                    for node in event["nodes"] if node["id"] == number)
        return float(node["value"].split()[0])

    steps = [
        step("perform", f"outliner.entity.{entity}", "activate"),
        step("perform", number, "set-value", "-2 m"),
        step("assert", number, "value", "-2 m"),
        step("pointer", "down", number, ".2", ".5"),
        step("pointer", "move", number, ".9", ".5"),
        step("snapshot", "preview"),
        step("key", "Escape"),
        step("assert", number, "value", "-2 m"),
        step("pointer", "down", number, ".2", ".5"),
        step("pointer", "move", number, ".9", ".5"),
        step("pointer", "up", number, ".9", ".5"),
        step("snapshot", "committed"),
        step("key", "Z", "ctrl"),
        step("assert", number, "value", "-2 m"),
        step("perform", "dock.pane.1", "focus"),
        step("key", "F10", "shift"),
        step("perform", "dock.detach_pane", "activate"),
        step("host", "details"),
        step("assert", "dock.return_panel", "focused", "true"),
        step("pointer", "down", number, ".65", ".5"),
        step("pointer", "move", number, ".15", ".5"),
        step("pointer", "up", number, ".15", ".5"),
        step("snapshot", "detached"),
        step("perform", "dock.return_panel", "activate"),
        step("host", "main"),
        step("assert", "dock.pane.1", "focused", "true"),
        step("key", "Z", "ctrl"),
        step("assert", number, "value", "-2 m"),
        step("perform", "title.preferences", "activate"),
        step("perform", "settings.editor.keybinds", "activate"),
        step("perform", "keybinds.search", "set-value", "Save All"),
        step("perform", "keybind.save.capture", "activate"),
        step("key", "O", "ctrl"),
        step("assert", "settings.status", "label", "Already assigned to Open..."),
        step("key", "F6"),
        step("assert", "keybind.save.capture", "label", "F6"),
        step("perform", "settings.apply", "activate"),
        step("perform", "settings.close", "activate"),
        step("key", "F6"),
        step("assert", "status.save", "label", "Saved"),
    ]
    report = execute("capture-and-scrub", steps)
    assert -2 < transform(report, "preview") < 0, "Scrub preview did not move from the typed negative value"
    assert math.isclose(transform(report, "preview"), transform(report, "committed"), abs_tol=0.00001), (
        "Release changed the previewed value"
    )
    assert transform(report, "detached") < -2, "Detached Details did not commit the scrub"
    saved = level.read_bytes()
    assert saved != before_bytes

    reopened = execute("reopen", [
        step("perform", f"outliner.entity.{entity}", "activate"),
        step("assert", number, "value", "-2 m"),
        step("perform", number, "set-value", "-3 m"),
        step("perform", "title.preferences", "activate"),
        step("perform", "command.100", "activate"),
        step("perform", "command.656.menu", "activate"),
        step("host", "preferences"),
        step("snapshot", "detached-settings-focus"),
        step("key", "F6"),
        step("assert", "status.save", "label", "Saved"),
        step("perform", "command.657", "activate"),
        step("host", "main"),
        step("snapshot", "redocked-settings-focus"),
    ])
    for label in ("detached-settings-focus", "redocked-settings-focus"):
        snapshot = next(event for event in reopened if event.get("label") == label)
        assert any(node["id"].startswith("document.tab.") and node["focused"] for node in snapshot["nodes"]), label
    assert level.read_bytes() != saved, "The new shortcut did not save from the detached Settings host"
    execute("read-back", [
        step("perform", f"outliner.entity.{entity}", "activate"),
        step("assert", number, "value", "-3 m"),
    ])
    print("PASS: live and canceled scrubs, one-step undo, keyboard panel rehosting, shortcut conflict, persistence and detached dispatch.")


if __name__ == "__main__":
    main()
