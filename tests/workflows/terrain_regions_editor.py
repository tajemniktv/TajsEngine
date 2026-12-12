"""Exercise terrain region and prop anchor authoring in the native editor."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def perform(widget, action="activate", value=None):
    return "\t".join(["perform", widget, action] + ([] if value is None else [value]))


def menu(action):
    return [perform("status.save"), perform(f"command.{action}.menu")]


def brush_pointer(action, x, y):
    return f"pointer\t{action}\tviewport.image\t{x}\t{y}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=lambda value: Path(value).resolve(strict=True))
    adapter_options = parser.add_mutually_exclusive_group()
    adapter_options.add_argument("--hardware", action="store_true", default=True, help="Use the default hardware adapter.")
    adapter_options.add_argument("--warp", dest="hardware", action="store_false", help="Use WARP for diagnostics.")
    parser.add_argument("--artifacts", type=Path)
    args = parser.parse_args()
    run = args.artifacts.resolve() if args.artifacts else Path(tempfile.mkdtemp(prefix="tajs-terrain-regions-ui-"))
    run.mkdir(parents=True, exist_ok=True)
    project = run / "Project" / "Regions.tproject"
    level = project.parent / "Content" / "Scenes" / "Main.tscene"
    cli = subprocess.run([args.exe, "--project", project, "--init-project", "Terrain regions"],
                         env=dict(os.environ, LOCALAPPDATA=str(run / "profile-cli")),
                         capture_output=True, timeout=60)
    if cli.returncode:
        print(cli.stdout.decode("utf-8", errors="replace"), cli.stderr.decode("utf-8", errors="replace"))
        cli.check_returncode()
    initial = json.loads(level.read_text(encoding="utf-8"))
    camera = next(entity["id"] for entity in initial["payload"]["graph"]["entities"] if "camera" in entity.get("components", {}))
    terrain = initial["payload"]["graph"]["next_entity_id"]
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
        return {entity["id"]: entity for entity in json.loads(level.read_text(encoding="utf-8"))["payload"]["graph"]["entities"]}

    execute("local-sculpt", [
        perform("outliner.more"), perform("outliner.action.add"), perform("create.entity.terrain"),
        "assert\tdetails.terrain.local\tlabel\tTerrain data · Local",
        perform("details.field.1", "set-value", "2"), perform("details.field.2", "set-value", "0"),
        perform("details.field.3", "set-value", "3"),
        perform("details.terrain.width_m", "set-value", "40"),
        f"click\toutliner.entity.{terrain}\tright", perform("outliner.context.frame"),
        perform(f"outliner.entity.{camera}"),
        perform("viewport.mode"), perform("mode.terrain"),
        "wait-state\tscene_frames\tge\t1",
        brush_pointer("down", .48, .5), brush_pointer("move", .52, .5),
        "wait-state\tterrain_preview\teq\t1", "key\tEscape", "wait-state\tterrain_preview\teq\t0",
        brush_pointer("down", .48, .5), brush_pointer("move", .52, .5),
        "wait-state\tterrain_preview\teq\t1", brush_pointer("up", .54, .5),
        *menu(101), "snapshot\tLocal terrain saved",
    ])
    original = entities()[terrain]["components"]["terrain"]
    assert "mesh" not in original and "geometry" not in original["data"], original
    assert original["data"]["terrain"]["width_m"] == 40
    height = original["data"]["terrain"]["heights_f32le"]
    samples = (project.parent / "Bulk" / (height["sha256"] + ".bin")).read_bytes()
    assert len(samples) == height["bytes"] and hashlib.sha256(samples).hexdigest() == height["sha256"] and any(samples)
    assert not list(project.parent.rglob("*.tasset"))

    execute("regions", [
        perform(f"outliner.entity.{terrain}"), "assert\tdetails.terrain.local\tlabel\tTerrain data · Local",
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
    assert scene[terrain]["components"]["terrain"]["region"] == [0, 0]
    assert scene[region]["components"]["terrain"]["region"] == [0, 1]

    execute("anchor", [
        perform("outliner.more"), perform("outliner.action.add"), perform("create.primitives"), perform("create.entity.box"),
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
    execute("save-reusable", [
        perform(f"outliner.entity.{terrain}"), perform("details.terrain.save_asset"),
        perform("modal.asset_value", "set-value", "Reusable Terrain"), perform("modal.apply"), *menu(659),
    ])
    [asset_path] = list(project.parent.rglob("*.tasset"))
    asset = json.loads(asset_path.read_text(encoding="utf-8"))
    assert asset["kind"] == "terrain" and asset["payload"]["terrain"]["width_m"] == 40
    assert asset["payload"]["terrain"]["heights_f32le"] == height
    execute("place-reusable", [
        perform("command.126"), perform("content.asset_search", "set-value", "Reusable Terrain"),
        f"click\tcontent.asset.{asset['id']}\tright", perform("asset.place"), *menu(101),
    ])
    scene = entities()
    assert set(scene[prop + 1]["components"]["terrain"]) == {"mesh"}
    assert scene[prop + 1]["components"]["terrain"]["mesh"] == asset["id"]
    assert "data" in scene[terrain]["components"]["terrain"]
    before_placement = level.read_bytes()
    execute("edit-shared-surface", [
        perform(f"outliner.entity.{prop + 1}"),
        perform("details.terrain.width_m", "set-value", "42"),
        "assert\tdocument.tab.1\tlabel\tMain", *menu(659),
    ])
    assert json.loads(asset_path.read_bytes())["payload"]["terrain"]["width_m"] == 42
    assert level.read_bytes() == before_placement, "Editing shared terrain rewrote its placement"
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
    assert tile["components"]["terrain"]["region"] == [3, -2]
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
    execute("hillside-walk", [f"assert-missing\toutliner.entity.{sparse}", perform("viewport.mode"), perform("viewport.walk"),
                              "wait\t300", "snapshot\tWalk active", perform("viewport.mode"), perform("viewport.walk"),
                              "snapshot\tWalk stopped"])
    trace = (run / "hillside-walk.jsonl").read_text(encoding="utf-8")
    assert "Walk: WASD" in trace and "Walking stopped." in trace
    print(f"Terrain regions editor workflow passed; artifacts: {run}", flush=True)


if __name__ == "__main__":
    main()
