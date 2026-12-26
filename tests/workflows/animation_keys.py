"""Edit an imported clip through a native copy and exercise its Play transition."""

import project_fixture as fixture_io
import base64
import csv
import io
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
import time

from outdoor_clock import load_json, node_value, perform, sha256
from play_session import play_window, run, user32


def write_model(path):
    data = bytearray()
    views, accessors = [], []

    def attribute(values, shape, low, high):
        blob = struct.pack(f"<{len(values)}f", *values)
        views.append(dict(buffer=0, byteOffset=len(data), byteLength=len(blob)))
        data.extend(blob)
        index = len(accessors)
        accessors.append(dict(bufferView=index, componentType=5126, count=3, type=shape, min=low, max=high))
        return index

    positions = attribute([0, 0, -2, 1, 0, -2, 0, 1, -2], "VEC3", [0, 0, -2], [1, 1, -2])
    times = attribute([0, 1, 2], "SCALAR", [0], [2])
    clips = []
    for name, end in [("Right", [2, 0, 0]), ("Up", [0, 2, 0])]:
        values = attribute([0, 0, 0, *(n / 2 for n in end), *end], "VEC3", [0, 0, 0], end)
        clips.append(dict(name=name, samplers=[dict(input=times, output=values)],
                          channels=[dict(sampler=0, target=dict(node=0, path="translation"))]))
    uri = "data:application/octet-stream;base64," + base64.b64encode(data).decode()
    path.write_text(json.dumps(dict(asset=dict(version="2.0"), scene=0, scenes=[dict(nodes=[0])],
                                     nodes=[dict(name="Triangle", mesh=0)], animations=clips,
                                     meshes=[dict(primitives=[dict(attributes=dict(POSITION=positions))])],
                                     buffers=[dict(uri=uri, byteLength=len(data))], bufferViews=views, accessors=accessors)),
                    encoding="utf-8")


def preview(process):
    hwnd = play_window(process, "TajsEngine - Play  |  N  Next animation  |  F1  Controls")
    assert user32.PostMessageW(hwnd, 0x100, ord("N"), 0)
    assert user32.PostMessageW(hwnd, 0x101, ord("N"), 0)
    time.sleep(.5)
    assert user32.PostMessageW(hwnd, 0x100, 0x1B, 0)


def main(exe):
    with tempfile.TemporaryDirectory(prefix="tajs-animation-keys-") as directory:
        root = Path(directory)
        environment = dict(os.environ, LOCALAPPDATA=str(root / "Profile"))
        project = root / "Project" / "Keys.tproject"
        scene = project.parent / "Content" / "Scenes" / "Animated.tscene"
        model = root / "Model" / "Triangle.gltf"
        model.parent.mkdir()
        write_model(model)
        original = sha256(model)

        def cli(*arguments):
            return run([exe, *arguments], environment)

        def animation_sets():
            return {p for p in fixture_io.paths(project.parent, "*.tasset") if load_json(p)["kind"] == "animation_set"}

        cli("--project", project, "--init-project", "Keys")
        imported = cli("--project", project, "--import-asset", model, "--project-source")
        (asset,) = re.findall(r"^imported\t([0-9a-f-]+)\r?$", imported, re.MULTILINE)
        cli("--project", project, "--place-asset", asset, "--save-scene", scene)
        listing = cli("--open", scene, "--list-entities")
        (player,) = [row["id"] for row in csv.DictReader(io.StringIO(listing), delimiter="\t")
                     if "animation-player" in row["components"].split(",")]
        (source,) = animation_sets()
        source_hash = sha256(source)
        key_time = "details.animation.key.time"
        key_x = "details.animation.key.value.0"
        script = root / "keys.tsv"

        def execute(commands, interact=None):
            script.write_text("\n".join([perform(f"outliner.entity.{player}"), *commands]) + "\n", encoding="utf-8")
            output = run([exe, "--open", scene, "--ui-script", script], environment, interact)
            assert '{"op":"complete"' in output, output[-4000:]

        def command(number):
            return [perform("status.save"), perform(f"command.{number}.menu")]

        previews = [perform("viewport.mode"), perform("mode.previews")]
        execute(["assert-state\tanimations_playing\teq\t0", perform("details.animation.play"),
                 "wait-state\tanimation_time_ms\tgt\t0", *previews, perform("preview.freeze"),
                 "remember\tfrozen\tanimation_time_ms", "wait\t200", "assert-state\tanimation_time_ms\teq\t$frozen",
                 *previews, perform("preview.freeze"), "wait-state\tanimation_time_ms\tgt\t$frozen",
                 perform("details.animation.reset"), "wait-state\tanimation_time_ms\teq\t0",
                 "assert-state\tanimations_playing\teq\t0", "assert\tstatus.save\tlabel\tSaved",
                 perform("details.animation.pause"), perform("details.animation.copy"),
                 perform("details.animation.next"), node_value(key_time, "1"),
                 perform(key_time, "set-value", "0.75"), node_value(key_time, "0.75"),
                 perform(key_x, "set-value", "1.5"), node_value(key_x, "1.5"),
                 *command(109), node_value(key_x, "1"), *command(109), node_value(key_time, "1"),
                 *command(110), node_value(key_time, "0.75"), *command(110), node_value(key_x, "1.5"),
                 *command(101), "assert\tstatus.save\tlabel\tSaved"])
        (copy,) = animation_sets() - {source}
        track = load_json(copy)["payload"]["clips"][0]["tracks"][0]
        assert track["times"] == [0, .75, 2] and track["values"][3] == 1.5, track
        edited = sha256(copy)
        execute([perform("details.animation.next"), node_value(key_time, "0.75"), node_value(key_x, "1.5"),
                 "key\tF5\tctrl", node_value(key_x, "1.5")], preview)
        assert sha256(copy) == edited and sha256(source) == source_hash and sha256(model) == original


if __name__ == "__main__":
    main(*sys.argv[1:])
