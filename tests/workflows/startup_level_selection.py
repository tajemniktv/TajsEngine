"""Exercise startup Level selection, recovery and strict explicit Level opens."""

import project_fixture as fixture_io
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "validation"))
from native_editor import submit_fixture_path, wait_for


def read(path):
    return json.loads(fixture_io.read(path))


def execute(phase, steps, intervene=None):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        command = [args.exe, "--open", project, "--ui-script", script]
        with subprocess.Popen(command, env=environment, stdout=log, stderr=subprocess.STDOUT) as process:
            try:
                if intervene:
                    intervene(process, output)
                returncode = process.wait(timeout=70)
                if returncode:
                    raise subprocess.CalledProcessError(returncode, command)
            except Exception:
                print(output.read_text(encoding="utf-8", errors="replace")[-6500:], flush=True)
                raise
            finally:
                if process.poll() is None:
                    process.terminate()
    trace = output.read_text(encoding="utf-8", errors="replace")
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
    [args.exe, "--project", project, "--init-project", "Startup Scene workflow"],
    env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
    stdout=subprocess.DEVNULL, check=True, timeout=40,
)
first_path = project.parent / "Content" / "Scenes" / "Main.tscene"
second_path = first_path.with_name("Second.tscene")
first = read(first_path)
second = {**first, "id": str(uuid.uuid4()), "name": "Second"}
fixture_io.seed(second_path, json.dumps(second))
first_tile = f"content.level.{first['id']}"
second_tile = f"content.level.{second['id']}"
saved_contents = [fixture_io.read(path) for path in (first_path, second_path)]
initial_descriptor = read(project)
browse = "perform\tcommand.126\tactivate"


def search(value):
    return f"perform\tcontent.asset_search\tset-value\t{value}"


execute("choose-startup", [
    "assert\tdocument.tab.1\tlabel\tMain",
    f"perform\toutliner.entity.{first['payload']['graph']['entities'][0]['id']}\tactivate",
    "perform\tdetails.field.0\tset-value\tKeep this draft",
    browse,
    search("Main"),
    f"assert\t{first_tile}\tvalue\tStartup Scene",
    search("Second"),
    f"assert\t{second_tile}\tvalue\tScene",
    f"click\t{second_tile}\tright",
    "assert\tbrowser.set_startup\tlabel\tSet as Startup Scene",
    "key\tEscape",
    f"perform\t{second_tile}\tfocus",
    "key\tSpace",
    "assert-missing\tmenu.browser",
    "key\tF10\tshift",
    "assert\tbrowser.set_startup\tlabel\tSet as Startup Scene",
    "perform\tbrowser.set_startup\tactivate",
    f"assert\t{second_tile}\tvalue\tStartup Scene",
    "assert\tdocument.tab.1\tlabel\tMain *",
    search("Main"),
    f"assert\t{first_tile}\tvalue\tScene",
    "snapshot\tStartup designation changed without opening a different Level",
    "perform\tstatus.save\tactivate", "perform\tcommand.669.menu\tactivate",
    f"assert\t{first_tile}\tvalue\tStartup Scene",
    "perform\tstatus.save\tactivate", "perform\tcommand.670.menu\tactivate",
    f"assert\t{first_tile}\tvalue\tScene",
    "perform\tstatus.save\tactivate", "perform\tcommand.646.menu\tactivate",
    "perform\tstatus.save\tactivate", "perform\tcommand.101.menu\tactivate",
    "assert\tdocument.tab.1\tlabel\tMain *",
    "assert\tstatus.save\tlabel\tUnsaved (1)",
])
assert read(project) == {**initial_descriptor, "startup_scene": second["id"]}
assert [fixture_io.read(path) for path in (first_path, second_path)] == saved_contents

execute("reopen", [
    "assert\tdocument.tab.1\tlabel\tSecond",
    browse,
    search("Second"),
    f"assert\t{second_tile}\tvalue\tStartup Scene",
    "snapshot\tReopened project opens Second by default",
])
assert [fixture_io.read(path) for path in (first_path, second_path)] == saved_contents
print("PASS: Startup selection changed only the descriptor; the real editor reopened the selected Level.", flush=True)

warning = "assert\tstatus.message\tlabel\tStartup Scene unavailable. Check Content for missing dependencies."

missing_descriptor = fixture_io.read(project)


def remove_startup_during_open_project(process, output):
    def observed():
        if process.poll() is not None:
            raise RuntimeError("The editor exited before the external Level deletion")
        for line in output.read_text(encoding="utf-8", errors="replace").splitlines(keepends=True):
            if line.startswith('{"op":"snapshot"') and line.endswith("\n"):
                event = json.loads(line)
                if event.get("label") == "before-external-delete":
                    return event["window_handle"]
        return None

    owner = wait_for(observed, "the current editor with its saved startup Level")
    fixture_io.simulate_loss(second_path)
    (run / (output.stem + ".deleted")).touch()
    submit_fixture_path(process.pid, owner, project, saving=False)


execute("reopen-same-project-after-external-delete", [
    "assert\tdocument.tab.1\tlabel\tSecond",
    "snapshot\tbefore-external-delete",
    f"wait-file\t{run / 'reopen-same-project-after-external-delete.deleted'}",
    "perform\tstatus.save\tactivate",
    "perform\tcommand.108.menu\tactivate",
    warning,
    "assert-missing\tdocument.tab.1",
    browse,
    search("Main"),
    f"assert\t{first_tile}\tvalue\tScene",
], remove_startup_during_open_project)
assert fixture_io.read(project) == missing_descriptor

fixture_io.seed(second_path, saved_contents[1])
camera = second["payload"]["graph"]["entities"][0]["id"]
execute("reopen-same-project-with-draft", [
    f"perform\toutliner.entity.{camera}\tactivate",
    "perform\tdetails.field.0\tset-value\tUnsaved camera",
    "assert\tdocument.tab.1\tlabel\tSecond *",
    "snapshot\tbefore-external-delete",
    f"wait-file\t{run / 'reopen-same-project-with-draft.deleted'}",
    "perform\tstatus.save\tactivate",
    "perform\tcommand.108.menu\tactivate",
    warning,
    "assert\tdocument.tab.1\tlabel\tSecond *",
    "assert\tdetails.field.0\tvalue\tUnsaved camera",
], remove_startup_during_open_project)
assert fixture_io.read(project) == missing_descriptor and second_path not in fixture_io.paths(second_path.parent)

execute("missing-with-survivor", [
    warning,
    "assert\tworkspace.overview\tlabel\tProject overview",
    "assert\toutliner.empty\tlabel\tNo hierarchy to display",
    "assert\tdetails.empty\tlabel\tSelect an asset in Content.",
    f"assert\toverview.level.{first['id']}\tlabel\tMain",
    "snapshot\tProject overview with missing startup",

    "assert-missing\tdocument.tab.1",
    browse,
    search("Main"),
    f"assert\t{first_tile}\tvalue\tScene",
    f"perform\t{first_tile}\tactivate",
    "assert\tdocument.tab.1\tlabel\tMain",
])
assert fixture_io.read(project) == missing_descriptor
assert fixture_io.read(first_path) == saved_contents[0]

environment = dict(os.environ, LOCALAPPDATA=str(run / "profile-cli"))
for case, options in [
    ("missing-explicit-capture", ["--open", second_path, "--capture-dir", run / "capture"]),
    ("missing-explicit-cli", ["--open", second_path, "--list-entities"]),
]:
    result = subprocess.run([args.exe, *options], env=environment, capture_output=True, timeout=30)
    (run / (case + ".log")).write_bytes(result.stdout + result.stderr)
    assert result.returncode != 0 and b"Second.tscene" in result.stdout + result.stderr, (case, result)

fixture_io.simulate_loss(first_path)
execute("missing-without-levels", [
    warning,
    "assert-missing\tdocument.tab.1",
    "assert\toverview.empty\tlabel\tNo Scenes yet",
    "perform\tcommand.609\tactivate",
    "assert\tdock.log\tlabel\tOutput Log",
    "perform\tcommand.631\tactivate",
    "assert\tdiagnostics.workspace\tlabel\tDiagnostics",
    browse,
    "perform\tstatus.save\tactivate",
    "perform\tcommand.646.menu\tactivate",
    "assert\tproject.settings.document\tlabel\tProject Settings",
    "perform\tdocument.close.1\tactivate",
    "perform\toverview.new\tactivate",
    "assert\tdocument.tab.2\tlabel\tUntitled *",
    "perform\tstatus.save\tactivate",
    "perform\tcommand.101.menu\tactivate",
    "assert\tstatus.save\tlabel\tSaved",
])
untitled = first_path.with_name("Untitled.tscene")
replacement = read(untitled)
assert fixture_io.read(project) == missing_descriptor
replacement_tile = f"content.level.{replacement['id']}"
execute("recover-with-replacement", [
    warning,
    "assert-missing\tdocument.tab.1",
    browse,
    search("Untitled"),
    f"click\t{replacement_tile}\tright",
    "perform\tbrowser.set_startup\tactivate",
    f"assert\t{replacement_tile}\tvalue\tStartup Scene",
    "perform\tstatus.save\tactivate", "perform\tcommand.659.menu\tactivate",
    "assert\tstatus.save\tlabel\tSaved",
])
assert read(project) == {**initial_descriptor, "startup_scene": replacement["id"]}
execute("reopen-recovered", ["assert\tdocument.tab.1\tlabel\tUntitled"])
print("PASS: Missing startup recovery opens both projects; a saved replacement takes effect only after selection.", flush=True)

execute("choose-overview", [
    browse, search("Untitled"), f"click\t{replacement_tile}\tright",
    "perform\tbrowser.clear_startup\tactivate",
    f"assert\t{replacement_tile}\tvalue\tScene",
    "perform\tstatus.save\tactivate", "perform\tcommand.659.menu\tactivate",
    "assert\tstatus.save\tlabel\tSaved",
])
assert read(project)["startup_scene"] is None
execute("overview-by-choice", [
    "assert-missing\tdocument.tab.1",
    "assert\tworkspace.overview\tlabel\tProject overview",
    f"perform\toverview.level.{replacement['id']}\tactivate",
    "perform\tdocument.close.1\tactivate",
    f"perform\toverview.recent.{replacement['id']}\tactivate",
    "assert\tdocument.tab.2\tlabel\tUntitled",
])
assert read(project)["startup_scene"] is None

fixture_io.seed(first_path, saved_contents[0])
execute("delete-startup", [
    browse, search("Untitled"), f"click\t{replacement_tile}\tright",
    "perform\tbrowser.set_startup\tactivate",
    "perform\tstatus.save\tactivate", "perform\tcommand.659.menu\tactivate",
    "assert\tstatus.save\tlabel\tSaved",
    f"click\t{replacement_tile}\tright",
    f"assert\tbrowser.replace_startup.{first['id']}\tlabel\tDelete and start in Main",
    "perform\tbrowser.delete_clear_startup\tactivate", "perform\tmodal.confirm\tactivate",
    "assert\tstatus.save\tlabel\tUnsaved (1)",
    f"assert-missing\t{replacement_tile}",
    "perform\tstatus.save\tactivate", "perform\tcommand.669.menu\tactivate",
    f"assert\t{replacement_tile}\tvalue\tStartup Scene",
    "perform\tstatus.save\tactivate", "perform\tcommand.670.menu\tactivate",
    "perform\tstatus.save\tactivate", "perform\tcommand.659.menu\tactivate",
    "assert\tstatus.save\tlabel\tSaved",
])
assert read(project)["startup_scene"] is None
execute("after-delete", [
    "assert\tworkspace.overview\tlabel\tProject overview",
    f"assert-missing\toverview.level.{replacement['id']}",
    f"perform\toverview.level.{first['id']}\tactivate",
    "assert\tdocument.tab.1\tlabel\tMain",
])

fixture_io.seed(second_path, saved_contents[1])
execute("delete-with-replacement", [
    browse, search("Main"), f"click\t{first_tile}\tright",
    "perform\tbrowser.set_startup\tactivate",
    "perform\tstatus.save\tactivate", "perform\tcommand.659.menu\tactivate",
    f"click\t{first_tile}\tright",
    f"perform\tbrowser.replace_startup.{second['id']}\tactivate", "perform\tmodal.confirm\tactivate",
    search("Second"), f"assert\t{second_tile}\tvalue\tStartup Scene",
    "perform\tstatus.save\tactivate", "perform\tcommand.646.menu\tactivate",
    "perform\tstatus.save\tactivate", "perform\tcommand.101.menu\tactivate",
    "assert\tstatus.save\tlabel\tSaved",
])
assert read(project)["startup_scene"] == second["id"]
assert first_path not in fixture_io.paths(first_path.parent)
execute("after-replace", ["assert\tdocument.tab.1\tlabel\tSecond"])
