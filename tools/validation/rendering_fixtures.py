"""Import and replay the checked-in rendering reference fixtures."""

import argparse
import json
import math
import os
from pathlib import Path
import re

from pbrt_render_scenes import check_artifacts, entities
from pbrt_scenes import catalog, digest, execute


FIXTURE_DIR = Path(__file__).resolve().parents[2] / "tests" / "fixtures" / "rendering"
SOURCES = FIXTURE_DIR / "reference"
SAMPLES = 256
BOUNCES = 8
BLACK = (0, 0, 0)
WHITE = (0.72, 0.72, 0.72)
# Normal-incidence reflectance for the material fixture's eta=0.25 and k=3.
CONDUCTOR = ((0.25 - 1) ** 2 + 3 ** 2) / ((0.25 + 1) ** 2 + 3 ** 2)

FIXTURES = {
    "Cornell": {"size": (256, 256), "eye": (0, 1.2, -4.4), "fov": 30, "window": None, "emission": 18,
                "surfaces": {"White": (5, WHITE, 1, 0), "Red": (1, (0.63, 0.065, 0.05), 1, 0),
                             "Green": (1, (0.14, 0.45, 0.09), 1, 0)}},
    "Material": {"size": (320, 160), "eye": (0, 0, -4), "window": (4.2, 2.1), "emission": 8,
                 "surfaces": {"Neutral diffuse": (1, (0.6, 0.6, 0.6), 1, 0),
                              "Blue diffuse": (1, (0.08, 0.32, 0.6), 1, 0),
                              "Tight conductor": (1, (CONDUCTOR,) * 3, 0.2, 1),
                              "Broad conductor": (1, (CONDUCTOR,) * 3, 0.6, 1)}},
    "Penumbra": {"size": (320, 160), "eye": (0.6, 0, -6), "window": (4, 2), "emission": 64,
                 "surfaces": {"Receiver": (1, WHITE, 1, 0), "Blocker": (1, BLACK, 1, 0)}},
}


def near(actual, expected):
    # Native manifests and camera reports round single-precision values.
    return all(math.isclose(a, b, rel_tol=1e-6, abs_tol=1e-6) for a, b in zip(actual, expected, strict=True))


def check_native(project, scene, loaded_entities, camera_id, fixture):
    assets = catalog(project)
    settings = scene["payload"]["settings"]
    graph = scene["payload"]["graph"]["entities"]
    by_id = {entity["id"]: entity for entity in graph}
    camera = by_id[camera_id]
    lens = camera["components"]["camera"]
    check_lens(lens, (lens["orthographic_width_m"], lens["orthographic_height_m"]) if fixture["window"] else None, fixture)
    if not near(camera["position"], fixture["eye"]):
        raise ValueError(f"Unexpected imported eye position {camera['position']}")
    environment = by_id[settings["active_environment"]]
    if environment["components"]["environment"]["strength"] != 0 or any(
        "light" in entity.get("components", {}) for entity in graph
    ):
        raise ValueError("Expected the fixture's zero background and emissive mesh lighting")

    remaining = {**fixture["surfaces"], "Emitter": (1, BLACK, 1, 0)}
    geometry = []
    for entity in graph:
        placement = entity.get("components", {}).get("static_mesh")
        if placement is None:
            continue
        mesh = assets[placement["mesh"]]["payload"]
        slot, = mesh["material_slots"]
        material = assets[slot["material"]]
        name, params = material["name"], material["payload"]["parameters"]
        count, color, roughness, metallic = remaining[name]
        remaining[name] = (count - 1, color, roughness, metallic)
        emitter = name == "Emitter"
        emission = (fixture["emission"],) * 3 if emitter else BLACK
        actual = (*params["color"], params["roughness"], params["metallic"], params["specular"],
                  *params["emission"], params["emission_strength"])
        expected = (*color, roughness, metallic, metallic, *emission, 1)
        if not near(actual, expected) or params["double_sided"] != (not emitter):
            raise ValueError(f"Native material {name} has parameters {actual}, expected {expected}")
        reference = mesh["geometry"]["sha256"]
        if not re.fullmatch(r"[0-9a-f]{64}", reference) or digest(project.parent / "Bulk" / f"{reference}.bin") != reference:
            raise ValueError(f"Invalid native mesh geometry digest for {name}")
        geometry.append({"material": name, "geometry_sha256": reference})
    if (any(count for count, *_ in remaining.values()) or
            sum("static-mesh" in row["components"].split(",") for row in loaded_entities) != len(geometry)):
        raise ValueError("The reopened Scene did not contain the expected fixture meshes")
    return geometry


def check_lens(camera, orthographic_size, fixture):
    width, height = fixture["size"]
    window = fixture["window"]
    if (camera.get("projection", "perspective") != ("perspective" if window is None else "orthographic") or
            not near((camera["aspect_ratio"],), (width / height,)) or
            (window is None and not near((camera["vertical_fov_degrees"],), (fixture["fov"],))) or
            (window is not None and not near(orthographic_size, window))):
        raise ValueError(f"Unexpected fixture lens {camera}")


def check_camera(camera, camera_id, fixture):
    check_lens(camera, camera["orthographic_size_m"], fixture)
    if (camera["entity"] != camera_id or camera["reflected_y"] or
            not near(camera["position_m"], fixture["eye"]) or
            not near((camera["yaw_rad"], camera["pitch_rad"], camera["roll_rad"]), (0, 0, 0))):
        raise ValueError(f"Unexpected capture camera {camera}")


def imported_scene(project, log):
    ids = re.findall(r"^imported\t([0-9a-f-]+)\r?$", log.read_text(encoding="utf-8"), re.MULTILINE)
    if len(ids) != 1:
        raise ValueError("Expected exactly one imported Scene ID")
    # Imports are grouped by source. Reopen the returned asset, independent
    # of display names, folder layout and the project's startup Scene.
    matches = [(path, scene) for path in (project.parent / "Content").rglob("*.tscene")
               if (scene := json.loads(path.read_bytes()))["id"] == ids[0]]
    if len(matches) != 1:
        raise ValueError(f"Expected one native Scene for {ids[0]}, found {len(matches)}")
    return matches[0]


def run_fixture(name, args):
    fixture = FIXTURES[name]
    source = SOURCES / f"{name}.pbrt"
    folder = args.output / name
    folder.mkdir()
    environment = dict(os.environ, LOCALAPPDATA=str(folder / "Profile"))
    project = folder / "Project" / "Fixture.tproject"
    source_hash = digest(source)
    record = {"source": str(source), "source_sha256": source_hash, "steps": {}, "status": "failed"}

    def run(step, *options):
        command = [str(argument) for argument in (args.exe, *options)]
        result = execute(command, folder, step, environment, args.timeout)
        record["steps"][step] = {"command": command, **result}
        if result["status"] != "passed":
            raise RuntimeError(f"{step} {result['status']}; see {result['log']}")
        return Path(result["log"])

    try:
        run("initialize", "--project", project, "--init-project", name)
        imported = run("import", "--project", project, "--import-asset", source, "--managed-source")
        scene_path, scene = imported_scene(project, imported)
        native_source = scene["source"]
        if (scene["kind"] != "scene" or native_source["importer"] != "pbrt"
                or digest(project.parent / native_source["path"]) != source_hash):
            raise ValueError("Import did not produce the native Scene and a matching managed source")
        loaded = entities(run("reopen", "--open", scene_path, "--list-entities"))
        camera, = (row for row in loaded if "camera" in row["components"].split(","))
        camera_id = int(camera["id"])
        record["native_scene"] = {"path": str(scene_path), "sha256": digest(scene_path), "camera_entity": camera_id,
                                  "meshes": check_native(project, scene, loaded, camera_id, fixture)}
        if not args.import_only:
            run("graphics", "--graphics-info")
            record["captures"] = {}
            for attempt in ("capture", "replay"):
                capture_dir = folder / attempt
                report_path = capture_dir / "capture.json"
                run(attempt, "--open", scene_path, "--capture-camera", camera_id, "--capture-dir", capture_dir,
                    "--capture-report", report_path, "--size", "x".join(map(str, fixture["size"])),
                    "--path-samples", SAMPLES, "--path-bounces", BOUNCES)
                capture = check_artifacts(report_path, scene_path, fixture["size"], SAMPLES, BOUNCES)
                check_camera(capture["camera"], camera_id, fixture)
                record["captures"][attempt] = capture
            first, replay = record["captures"].values()
            record["exact_linear_replay"] = first["linear_sha256"] == replay["linear_sha256"]
            if not record["exact_linear_replay"]:
                raise ValueError("Path Reference PFM replay changed bytes")
        if digest(source) != source_hash or digest(scene_path) != record["native_scene"]["sha256"]:
            raise ValueError("Fixture input changed during validation")
        record["status"] = "passed"
    except (OSError, EOFError, KeyError, TypeError, ValueError, RuntimeError) as error:
        record["reason"] = str(error)
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="New output directory outside the fixtures")
    parser.add_argument("--scene", action="append", choices=FIXTURES, help="Select a fixture; may repeat")
    parser.add_argument("--import-only", action="store_true", help="Check native import and reopening without a GPU")
    parser.add_argument("--timeout", type=float, default=120, help="Seconds per engine invocation")
    args = parser.parse_args()
    args.exe, args.output = args.exe.resolve(), args.output.resolve()
    if not args.exe.is_file() or not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("The executable must exist and timeout must be a positive finite number")
    if args.output == FIXTURE_DIR or FIXTURE_DIR in args.output.parents:
        parser.error("The output directory must be outside the rendering fixture directory")
    try:
        args.output.mkdir(parents=True, exist_ok=False)
    except OSError as error:
        parser.error(str(error))
    report = {"schema_version": 1, "executable": str(args.exe), "executable_sha256": digest(args.exe),
              "import_only": args.import_only, "samples_per_pixel": SAMPLES, "bounces": BOUNCES, "fixtures": {}}
    for name in dict.fromkeys(args.scene or FIXTURES):
        record = run_fixture(name, args)
        report["fixtures"][name] = record
        (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        detail = f" ({record['reason']})" if "reason" in record else ""
        print(f"{name} {record['status']}{detail}", flush=True)
    return int(any(record["status"] != "passed" for record in report["fixtures"].values()))


if __name__ == "__main__":
    raise SystemExit(main())
