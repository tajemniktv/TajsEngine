"""Verify keyboard access to item actions through the editor's workspace input route."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def focused(widget):
    return f"assert\t{widget}\tfocused\ttrue"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    adapter_options = parser.add_mutually_exclusive_group()
    adapter_options.add_argument("--hardware", action="store_true", default=True, help="Use the default hardware adapter.")
    adapter_options.add_argument("--warp", dest="hardware", action="store_false", help="Use WARP for diagnostics.")
    args = parser.parse_args()
    run = Path(tempfile.mkdtemp(prefix="tajs-content-keyboard-"))
    print(f"Artifacts: {run}", flush=True)
    env = dict(os.environ, LOCALAPPDATA=str(run / "profile"))
    project = run / "Project" / "Keyboard.tproject"
    source = run / "KeyboardTriangle.obj"
    source.write_text("o KeyboardTriangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8")

    def execute(name, *arguments):
        output = run / f"{name}.log"
        with output.open("wb") as log:
            result = subprocess.run([args.exe, *arguments], env=env, stdout=log, stderr=subprocess.STDOUT, timeout=100)
        if result.returncode:
            print(output.read_text(encoding="utf-8", errors="replace")[-5000:], flush=True)
            result.check_returncode()
        return output

    execute("init", "--project", project, "--init-project", "Content keyboard workflow")
    level_file = project.parent / "Content" / "Scenes" / "Main.tscene"
    before = json.loads(level_file.read_bytes())
    level_tile = f"content.level.{before['id']}"
    execute("import", "--project", project, "--import-asset", source)
    record, = (record for file in project.parent.rglob("*.tscene") if (record := json.loads(file.read_bytes())).get("source"))
    asset_tile = f"content.level.{record['id']}"
    script = run / "keyboard.tsv"
    steps = [
        perform("command.126"),
        perform("content.asset_search", "set-value", "Main"),
        "assert\tcontent.actions\tlabel\tActions",
        "assert\tcontent.actions\tenabled\tfalse",
        perform("content.asset_search", "focus"),
        "key\tF10\tshift\tunhandled",
        "assert-missing\tmenu.browser",
        perform(level_tile, "focus"),
        focused(level_tile),
        "key\tSpace",
        "assert\tcontent.actions\tenabled\ttrue",
        perform("content.asset_search", "set-value", "__no_matching_items__"),
        "assert\tcontent.actions\tenabled\tfalse",
        perform("content.asset_search", "set-value", "Main"),
        "assert\tcontent.actions\tenabled\ttrue",
        perform("content.actions", "focus"),
        "key\tEnter",
        "assert\tmenu.browser\trole\tmenu",
        focused("browser.open"),
        "assert\tbrowser.rename\tenabled\ttrue",
        "key\tEscape",
        focused("content.actions"),
        perform(level_tile, "focus"),
        "key\tF10\tshift",
        "assert\tmenu.browser\trole\tmenu",
        focused("browser.open"),
        "key\tEscape",
        "assert-missing\tmenu.browser",
        focused(level_tile),
        "key\tF10\tshift",
        "key\tDown",
        focused("browser.rename"),
        "key\tEnter",
        focused("modal.asset_value"),
        "assert\tmodal.title\tlabel\tRename",
        "key\tEnd",
        "key\tBackspace",
        "assert\tmodal.asset_value\tvalue\tMai",
        "key\tTab",
        focused("modal.apply"),
        "key\tEnter",
        "assert-missing\tmodal.title",
        perform("content.asset_search", "set-value", record["name"]),
        perform(asset_tile, "focus"),
        "key\tMenu",
        focused("browser.open"),
        "key\tEscape",
        "assert-missing\tmenu.browser",
        focused(asset_tile),
        "key\tMenu",
        "key\tDown",
        *["key\tDown"]*3,focused("browser.place_scene"),
        "key\tEnter",
        "assert-missing\tmenu.browser",
        "key\tS\tctrl",
        "assert\tstatus.save\tlabel\tSaved",
    ]
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = execute("editor", "--open", project, *([] if args.hardware else ["--warp"]), "--ui-script", script)
    events = [json.loads(line) for line in output.read_text(encoding="utf-8").splitlines() if line.startswith('{"op":')]
    assert any(event["op"] == "complete" for event in events), output
    assert not level_file.exists(), "Rename did not relocate the old Level file"
    after = json.loads(level_file.with_name("Mai.tscene").read_bytes())
    assert after["id"] == before["id"], "Rename changed the Level ID"
    instances = [entity for entity in after["payload"]["graph"]["entities"]
                 if entity.get("scene_instance", {}).get("source") == record["id"]]
    assert len(instances) == 1, "Place did not save exactly one linked instance of the focused asset"
    print("PASS: Actions, Shift+F10, Menu, Escape focus restore, Rename and Place", flush=True)


if __name__ == "__main__":
    main()
