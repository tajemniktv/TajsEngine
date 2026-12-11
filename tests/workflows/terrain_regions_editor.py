"""Exercise terrain region and prop anchor authoring in the native editor."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def menu(action):
    return [perform("command.100"), perform(f"command.{action}.menu")]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    parser.add_argument("--hardware", action="store_true")
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-terrain-regions-ui-"))
    run.mkdir(parents=True, exist_ok=True)
    project = run / "Project" / "Regions.tproject"
    level = project.parent / "Content" / "Levels" / "Main.tlevel"
    cli = subprocess.run([args.exe, "--project", project, "--init-project", "Terrain regions"],
                         env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                         capture_output=True, timeout=60)
    if cli.returncode:
        print(cli.stdout.decode("utf-8", errors="replace"), cli.stderr.decode("utf-8", errors="replace"))
        cli.check_returncode()
    initial = json.loads(level.read_text(encoding="utf-8"))
    terrain = initial["graph"]["next_entity_id"]
    group, region, prop = terrain + 1, terrain + 2, terrain + 3

    def execute(name, steps):
        script = run / f"{name}.tsv"
        script.write_text("\n".join(steps) + "\n", encoding="utf-8")
        command = [args.exe, "--open", project, *([] if args.hardware else ["--warp"]), "--ui-script", script]
        result = subprocess.run(command, env=dict(os.environ, LOCALAPPDATA=str(run / f"profile-{name}")),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        (run / f"{name}.jsonl").write_bytes(result.stdout)
        if result.returncode:
            print(result.stdout.decode("utf-8", errors="replace")[-7000:], flush=True)
            result.check_returncode()
        assert any(line.startswith(b'{"op":"complete"') for line in result.stdout.splitlines())

    def entities():
        return {entity["id"]: entity for entity in json.loads(level.read_text(encoding="utf-8"))["graph"]["entities"]}

    execute("regions", [
        perform("command.600"), perform("create.entity.terrain"),
        perform("details.field.1", "set-value", "2"), perform("details.field.2", "set-value", "0"),
        perform("details.field.3", "set-value", "3"),
        perform("details.region.add"), perform("modal.asset_value", "set-value", "1, 0"), perform("modal.apply"),
        f"assert\toutliner.entity.{region}\tlabel\tRegion 1 0 ({region})",
        "assert\tdetails.region.move\tlabel\tMove region (1, 0)…",
        perform("details.region.move"), perform("modal.asset_value", "set-value", "-1, 1"), perform("modal.apply"),
        "assert\tdetails.region.move\tlabel\tMove region (0, 1)…",
        *menu(109), "assert\tdetails.region.move\tlabel\tMove region (1, 0)…",
        *menu(110), "assert\tdetails.region.move\tlabel\tMove region (0, 1)…",
        *menu(101), "snapshot\tRegion add move and history",
    ])
    scene = entities()
    assert scene[terrain]["parent"] == group and scene[region]["parent"] == group, scene
    assert scene[group]["position"] == [2, 0, 3] and scene[region]["position"][2] > 0, scene
    assert scene[terrain]["components"]["static_mesh"]["region"] == [0, 0]
    assert scene[region]["components"]["static_mesh"]["region"] == [0, 1]

    execute("anchor", [
        perform("command.600"), perform("create.primitives"), perform("create.entity.box"),
        perform("details.field.1", "set-value", "2"), perform("details.field.2", "set-value", "1"),
        perform("details.field.3", "set-value", "3"), perform("details.terrain.anchor"), perform(f"anchor.{terrain}"),
        "assert\tdetails.terrain.anchor\tlabel\tDetach from terrain", *menu(101),
        "snapshot\tProp anchored to terrain",
    ])
    anchored = entities()[prop]
    assert anchored["parent"] == terrain and "anchor_height_m" in anchored["components"]["static_mesh"], anchored
    assert anchored["position"] == [0, 1, 0], anchored
    execute("detach", [
        perform(f"outliner.entity.{prop}"), perform("details.terrain.anchor"),
        "assert\tdetails.terrain.anchor\tlabel\tAnchor to terrain…", *menu(109),
        "assert\tdetails.terrain.anchor\tlabel\tDetach from terrain", *menu(110),
        "assert\tdetails.terrain.anchor\tlabel\tAnchor to terrain…", *menu(101),
        "snapshot\tDetached prop survives undo redo",
    ])
    detached = entities()[prop]
    assert not detached.get("parent") and "anchor_height_m" not in detached["components"]["static_mesh"], detached
    assert detached["position"] == [2, 1, 3], detached
    execute("reopen", [perform(f"outliner.entity.{prop}"),
                       "assert\tdetails.terrain.anchor\tlabel\tAnchor to terrain…",
                       perform(f"outliner.entity.{region}"),
                       "assert\tdetails.region.move\tlabel\tMove region (0, 1)…"])
    # Exercise the native Scene container as well as a standalone Level.
    sample = Path(__file__).resolve().parents[2] / "projects" / "Hillside"
    project = run / "Hillside" / "Hillside.tproject"
    shutil.copytree(sample, project.parent)
    level = project.parent / "Content" / "Scenes" / "Main.tscene"

    def scene_payload():
        return json.loads(level.read_text(encoding="utf-8"))["payload"]

    initial = scene_payload()
    sparse = initial["graph"]["next_entity_id"]
    east = next(entity["id"] for entity in initial["graph"]["entities"]
                if entity.get("components", {}).get("static_mesh", {}).get("region") == [1, 0])
    execute("hillside-add", [
        perform(f"outliner.entity.{east}"), perform("details.region.add"),
        perform("modal.asset_value", "set-value", "2, -2"), perform("modal.apply"),
        "assert\tdetails.region.move\tlabel\tMove region (3, -2)…", *menu(101),
    ])
    added = scene_payload()
    tile = next(entity for entity in added["graph"]["entities"] if entity["id"] == sparse)
    assert tile["components"]["static_mesh"]["region"] == [3, -2]
    assert added["settings"]["foliage"] == initial["settings"]["foliage"]
    execute("hillside-remove", [
        perform(f"outliner.entity.{sparse}"),
        "assert\tdetails.region.move\tlabel\tMove region (3, -2)…",
        perform(f"outliner.entity.{sparse}", "focus"), "key\tDelete", f"assert-missing\toutliner.entity.{sparse}",
        *menu(109), perform(f"outliner.entity.{sparse}"),
        "assert\tdetails.region.move\tlabel\tMove region (3, -2)…",
        *menu(110), f"assert-missing\toutliner.entity.{sparse}", *menu(101),
    ])
    assert scene_payload()["graph"]["entities"] == initial["graph"]["entities"]
    assert scene_payload()["settings"]["foliage"] == initial["settings"]["foliage"]
    execute("hillside-walk", [f"assert-missing\toutliner.entity.{sparse}", perform("command.663"),
                              "wait\t300", "snapshot\tWalk active", perform("command.663"), "snapshot\tWalk stopped"])
    trace = (run / "hillside-walk.jsonl").read_text(encoding="utf-8")
    assert "Walk: WASD" in trace and "Walking stopped." in trace
    print(f"Terrain regions editor workflow passed; artifacts: {run}", flush=True)


if __name__ == "__main__":
    main()
