"""Exercise Scene navigation settings, bake persistence and Walk controls."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--hardware", action="store_true")
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-navigation-ui-"))
    run.mkdir(parents=True, exist_ok=True)
    project = run / "Project" / "Navigation.tproject"
    level = project.parent / "Content" / "Levels" / "Main.tlevel"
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
        perform("viewport.mode"), perform("mode.navigation"), perform("viewport.navigation.settings"),
        perform("modal.asset_value", "set-value", "-2 -1 -2  2 3 2  0.5 1.8 0.3 0.3 45"),
        perform("modal.apply"), perform("viewport.navigation.bake"),
        perform("command.663"), "wait\t200", perform("command.663"),
        perform("viewport.mode"),perform("mode.select"),"assert-missing\tviewport.navigation.settings",
        perform("command.100"), perform("command.101.menu"),
    ])
    saved = json.loads(level.read_text(encoding="utf-8"))["settings"]["navigation"]
    assert saved["cell_m"] == 0.5 and saved["bounds"]["min"] == [-2, -1, -2], saved
    assert saved["bake"]["column_starts"] and "source_key" in saved["bake"], saved
    execute("reopen", [perform("viewport.mode"), perform("mode.navigation"), perform("viewport.navigation.settings"),
                       "assert\tmodal.asset_value\tvalue\t-2 -1 -2  2 3 2  0.5 1.8 0.3 0.3 45",
                       perform("modal.cancel"), perform("command.663"), "wait\t200", perform("command.663")])
    assert json.loads(level.read_text(encoding="utf-8"))["settings"]["navigation"] == saved
    print(f"Navigation UI workflow passed; artifacts: {run}", flush=True)


if __name__ == "__main__":
    main()
