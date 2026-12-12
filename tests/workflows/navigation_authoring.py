"""Exercise Scene navigation settings, bake persistence and Walk controls."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def setting(axis, value):
    return [perform("viewport.navigation.settings"), perform(f"navigation.setting.{axis}"),
            perform("modal.asset_value", "set-value", value), perform("modal.apply")]


def walk():
    return [perform("viewport.mode"), perform("viewport.walk")]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    adapter_options = parser.add_mutually_exclusive_group()
    adapter_options.add_argument("--hardware", action="store_true", default=True, help="Use the default hardware adapter.")
    adapter_options.add_argument("--warp", dest="hardware", action="store_false", help="Use WARP for diagnostics.")
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-navigation-ui-"))
    run.mkdir(parents=True, exist_ok=True)
    project = run / "Project" / "Navigation.tproject"
    level = project.parent / "Content" / "Scenes" / "Main.tscene"
    env = dict(os.environ, LOCALAPPDATA=str(run / "profile-cli"))
    subprocess.run([args.exe, "--project", project, "--init-project", "Navigation workflow"], env=env, check=True, timeout=60)

    def execute(name, steps):
        script = run / f"{name}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        trace = run / f"{name}.jsonl"
        command = [args.exe, "--open", project, *([] if args.hardware else ["--warp"]), "--ui-script", script]
        result = subprocess.run(command, env=dict(os.environ, LOCALAPPDATA=str(run / f"profile-{name}")),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        trace.write_bytes(result.stdout)
        if result.returncode:
            print(result.stdout.decode("utf-8", errors="replace")[-7000:], flush=True)
            result.check_returncode()
        assert any(line.startswith(b'{"op":"complete"') for line in result.stdout.splitlines()), trace

    execute("author", [
        "assert-missing\tviewport.navigation.bake",
        *walk(), "wait\t200", *walk(),
        perform("outliner.more"), perform("outliner.action.add"), perform("create.primitives"), perform("create.entity.box"),
        perform("viewport.mode"), perform("mode.navigation"),
        *setting("x", "-2 2"), *setting("y", "-1 3"), *setting("z", "-2 2"), *setting("cell", "50 cm"),
        "assert\tviewport.navigation.status\tlabel\tReady to preview or bake",
        perform("viewport.navigation.exclusions"), perform("navigation.exclusion.add"),
        perform("viewport.navigation.preview"), "wait-for\tviewport.navigation.status\tlabel\tPreview · 0 samples",
        perform("viewport.navigation.bake"), "wait-for\tviewport.navigation.status\tlabel\tBaked · 0 samples",
        perform("viewport.mode"),perform("mode.select"),"assert-missing\tviewport.navigation.settings",
        perform("status.save"), perform("command.101.menu"),
    ])
    saved = json.loads(level.read_text(encoding="utf-8"))["payload"]["settings"]["navigation"]
    assert saved["cell_m"] == 0.5 and saved["bounds"]["min"] == [-2, -1, -2], saved
    assert len(saved["exclusions"]) == 1, saved
    assert saved["bake"]["column_starts"] and "source_key" in saved["bake"], saved
    data = json.loads(level.read_text(encoding="utf-8"))
    box = next(entity["id"] for entity in data["payload"]["graph"]["entities"] if entity["name"] == "Box")
    execute("reopen", [perform("viewport.mode"), perform("mode.navigation"), perform("viewport.navigation.settings"),
                       perform("navigation.setting.x"), "assert\tmodal.asset_value\tvalue\t-2 2", perform("modal.cancel"),
                       perform(f"outliner.entity.{box}"), perform("details.field.1", "set-value", "1.5"),
                       "assert\tviewport.navigation.status\tlabel\tBake out of date", *walk(), "wait\t200", *walk()])
    assert json.loads(level.read_text(encoding="utf-8"))["payload"]["settings"]["navigation"] == saved
    print(f"Navigation UI workflow passed; artifacts: {run}", flush=True)


if __name__ == "__main__":
    main()
