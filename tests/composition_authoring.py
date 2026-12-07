"""Exercise linked Composition editing through the real Windows editor and persisted documents."""

import argparse
import csv
import io
import json
import math
import os
from pathlib import Path
import subprocess
import tempfile
import uuid


def read(path):
    return json.loads(path.read_bytes())


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def assert_value(widget, value):
    return f"assert\t{widget}\tvalue\t{value}"


def cli(*arguments):
    result = subprocess.run([str(args.exe), *map(str, arguments)], env=cli_environment,
                            capture_output=True, text=True, encoding="utf-8", timeout=50)
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    return result.stdout


def execute(phase, steps):
    script = run / f"{phase}.tsv"
    script.write_text("\n".join(steps) + "\n", encoding="utf-8")
    output = run / f"{phase}.jsonl"
    environment = dict(os.environ, LOCALAPPDATA=str(run / f"profile-{phase}"))
    with output.open("wb") as log:
        result = subprocess.run([args.exe, "--open", project, "--warp", "--ui-script", script],
                                env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=85)
    text = output.read_text(encoding="utf-8", errors="replace")
    if result.returncode:
        print(text[-6500:], flush=True)
        result.check_returncode()
    assert any(line.startswith('{"op":"complete"') for line in text.splitlines()), output


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
parser.add_argument("--artifacts", type=Path, help="Create a new directory for the isolated fixture and UI traces.")
args = parser.parse_args()
run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-composition-ui-"))
if args.artifacts:
    run.mkdir(parents=True)
print(f"Artifacts: {run}", flush=True)
cli_environment = dict(os.environ, LOCALAPPDATA=str(run / "profile-cli"))
project = run / "Project" / "Linked.tproject"
cli("--project", project, "--init-project", "Composition workflow")
level = project.parent / "Content" / "Levels" / "Main.tlevel"
source_id = str(uuid.uuid4())
source_path = project.parent / "Content" / "Lamp.tasset"
# This fixture intentionally needs no imported geometry or external source file.
# The C++ test covers shared mesh data; this exercises hierarchy and light-only previews.
source_path.write_text(json.dumps({
    "schema_version": 2,
    "id": source_id,
    "kind": "composition",
    "name": "Lamp",
    "revision": 1,
    "payload": {"graph": {
        "schema_version": 3,
        "next_entity_id": 3,
        "entities": [
            {"id": 1, "name": "Lamp", "position": [0, 0, 0], "components": {}},
            {"id": 2, "name": "Bulb", "parent": 1, "position": [0, 2, 0],
             "components": {"light": {"kind": "point", "intensity": 120}}},
        ],
    }},
}, indent=2) + "\n", encoding="utf-8")
for _ in range(2):
    cli("--project", project, "--place-asset", source_id, "--open", level, "--save-level", level)
authored = read(level)
instances = [item["id"] for item in authored["graph"]["entities"] if item.get("composition", {}).get("source") == source_id]
assert len(instances) == 2, authored
rows = list(csv.DictReader(io.StringIO(cli("--open", level, "--list-entities")), delimiter="\t"))
bulbs = {
    int(row["instance"]): int(row["id"])
    for row in rows if row["name"] == "Bulb" and row["origin"] == "linked-member"
}
first, second = (bulbs[instance] for instance in instances)
cli("--open", level, "--set-property", first, "light.intensity", "75", "--save-level", level)
saved_level = level.read_bytes()

intensity = "details.field.7"
source_component = "outliner.component.2.point-light"
first_component = f"outliner.component.{first}.point-light"
second_component = f"outliner.component.{second}.point-light"
save_level = [perform("command.100"), perform("command.101.menu")]

execute("source-and-hosting", [
    perform(first_component),
    "assert\tdetails.component_selection\tlabel\tBulb / Point Light",
    assert_value(intensity, "75"),
    "assert\tdetails.composition.source\tlabel\tSource: Lamp",
    "assert\tdetails.composition.open_source\tenabled\ttrue",
    "assert\tdetails.composition.revert\tenabled\ttrue",
    "assert\tdetails.composition.detach\tlabel\tDetach Lamp",
    "assert\tdetails.composition.detach\tenabled\ttrue",
    perform(second_component),
    assert_value(intensity, "120"),
    "assert\tdetails.composition.source\tlabel\tSource: Lamp",
    "assert\tdetails.composition.revert\tenabled\tfalse",
    "assert\tdetails.composition.detach\tenabled\ttrue",
    f"click\toutliner.entity.{first}\tright",
    "assert\toutliner.context.add_child\tenabled\tfalse",
    "assert\toutliner.context.parent\tenabled\tfalse",
    "assert\toutliner.context.delete\tenabled\tfalse",
    "assert\toutliner.context.duplicate\tenabled\tfalse",
    "assert\toutliner.context.source\tlabel\tEdit source",
    "assert\toutliner.context.source\tenabled\ttrue",
    "assert\toutliner.context.revert\tenabled\ttrue",
    "assert\toutliner.context.detach\tlabel\tDetach Lamp",
    "assert\toutliner.context.detach\tenabled\ttrue",
    perform("outliner.context.source"),
    perform(source_component),
    "assert\tdetails.component_selection\tlabel\tBulb / Point Light",
    assert_value(intensity, "120"),
    perform("asset_document.frame"),
    perform("command.641"),
    "\t".join(["drag", "asset_document.preview", "asset_document.frame", intensity, "200"]),
    perform("asset_document.save"),
    perform("document.tab.1"),
    perform(first_component),
    assert_value(intensity, "75"),
    perform(second_component),
    assert_value(intensity, "200"),
    perform("document.tab.2"),
    perform(source_component),
    perform("asset_document.host"),
    "wait\t300",
    "\t".join(["edit-activate", intensity, "240", "asset_document.save", source_id]),
    "\t".join(["edit-activate", intensity, "240", "asset_document.host", source_id]),
    perform("document.tab.1"),
    perform(first_component),
    assert_value(intensity, "75"),
    perform(second_component),
    assert_value(intensity, "240"),
    "snapshot\tSource edits propagated after rehosting",
])
source = read(source_path)
assert source["revision"] == 4, source
assert source["payload"]["graph"]["entities"][1]["components"]["light"]["intensity"] == 240, source
basis = source["payload"]["graph"]["entities"][1].get("basis", [[1, 0, 0], [0, 1, 0], [0, 0, 1]])
assert all(basis[axis][axis] > 1.01 for axis in range(3)), "Pending Details edit cancelled the gizmo drag"
assert level.read_bytes() == saved_level, "Saving the source rewrote its dependent Level"
print("PASS source: inherited structural actions disabled, source-link actions enabled, dedicated editor, pending edits, rehosting, and overrides preserved.", flush=True)

execute("revert-and-detach", [
    perform(first_component),
    assert_value(intensity, "75"),
    perform(second_component),
    assert_value(intensity, "240"),
    perform(f"outliner.entity.{first}"),
    perform("details.composition.revert"),
    assert_value(intensity, "240"),
    "assert\tdetails.composition.revert\tenabled\tfalse",
    "assert\tdetails.composition.open_source\tenabled\ttrue",
    "assert\tdetails.composition.detach\tenabled\ttrue",
    *save_level,
    perform(f"outliner.entity.{instances[0]}"),
    perform("details.composition.detach"),
    "assert-missing\tdetails.composition.source",
    f"assert-missing\toutliner.entity.{first}",
    *save_level,
    perform(f"outliner.entity.{second}"),
    perform("details.composition.open_source"),
    perform(source_component),
    "\t".join(["edit-activate", intensity, "250", "asset_document.save"]),
    perform("document.tab.1"),
    perform(second_component),
    assert_value(intensity, "250"),
    "snapshot\tOne detached lamp and one linked lamp",
])
authored = read(level)
first_root = next(item for item in authored["graph"]["entities"] if item["id"] == instances[0])
second_root = next(item for item in authored["graph"]["entities"] if item["id"] == instances[1])
detached_bulb = next(item for item in authored["graph"]["entities"] if item.get("parent") == instances[0] and item["name"] == "Bulb")
assert "composition" not in first_root, first_root
assert second_root["composition"]["source"] == source_id, second_root
assert not second_root["composition"].get("overrides"), second_root
assert math.isclose(detached_bulb["components"]["light"]["intensity"], 240), detached_bulb
assert read(source_path)["payload"]["graph"]["entities"][1]["components"]["light"]["intensity"] == 250
print("PASS reuse: reopen kept overrides, Revert restored source values, Detach preserved local values after another source edit.", flush=True)
