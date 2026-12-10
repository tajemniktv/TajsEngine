"""Change the startup Level through the native editor and verify a clean reopen."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import uuid


def read(path):
    return json.loads(path.read_bytes())


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run(
            [args.exe, "--open", project, "--warp", "--ui-script", script],
            env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=70,
        )
    trace = output.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        print(trace[-6500:], flush=True)
        result.check_returncode()
    assert any(line.startswith('{"op":"complete"') for line in trace.splitlines()), output


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-startup-level-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)

project = run / "Project" / "Startup.tproject"
subprocess.run(
    [args.exe, "--project", project, "--init-project", "Startup Level workflow"],
    env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
    stdout=subprocess.DEVNULL, check=True, timeout=40,
)
first_path = project.parent / "Content" / "Levels" / "Main.tlevel"
second_path = first_path.with_name("Second.tlevel")
first = read(first_path)
second = {**first, "id": str(uuid.uuid4()), "name": "Second"}
second_path.write_text(json.dumps(second), encoding="utf-8")
first_tile = f"content.level.{first['id']}"
second_tile = f"content.level.{second['id']}"
saved_contents = [path.read_bytes() for path in (first_path, second_path)]
initial_descriptor = read(project)
browse = "perform\tcommand.126\tactivate"


def search(value):
    return f"perform\tcontent.asset_search\tset-value\t{value}"


execute("choose-startup", [
    "assert\tdocument.tab.1\tlabel\tMain",
    browse,
    search("Main"),
    f"assert\t{first_tile}\tvalue\tStartup Level",
    search("Second"),
    f"assert\t{second_tile}\tvalue\tLevel",
    f"click\t{second_tile}\tright",
    "assert\tbrowser.set_startup\tlabel\tSet as Startup Level",
    "key\tEscape",
    f"perform\t{second_tile}\tfocus",
    "key\tSpace",
    "assert-missing\tmenu.browser",
    "key\tF10\tshift",
    "assert\tbrowser.set_startup\tlabel\tSet as Startup Level",
    "perform\tbrowser.set_startup\tactivate",
    f"assert\t{second_tile}\tvalue\tStartup Level",
    "assert\tdocument.tab.1\tlabel\tMain",
    search("Main"),
    f"assert\t{first_tile}\tvalue\tLevel",
    "snapshot\tStartup designation changed without opening a different Level",
])
assert read(project) == {**initial_descriptor, "startup_level": second["id"]}
assert [path.read_bytes() for path in (first_path, second_path)] == saved_contents

execute("reopen", [
    "assert\tdocument.tab.1\tlabel\tSecond",
    browse,
    search("Second"),
    f"assert\t{second_tile}\tvalue\tStartup Level",
    "snapshot\tReopened project opens Second by default",
])
assert [path.read_bytes() for path in (first_path, second_path)] == saved_contents
print("PASS: Startup selection changed only the descriptor; the real editor reopened the selected Level.", flush=True)
