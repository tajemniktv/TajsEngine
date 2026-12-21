"""Compare independent plane directions, Blender Cycles and reopened native GPU captures."""
import argparse
from io import BytesIO
import json
import os
from pathlib import Path

import numpy as np
from PIL import Image

import project_catalog
from pbrt_render_scenes import entities
from pbrt_scenes import digest, execute
from rendering_fixtures import imported_scene


def angle(a, b):
    a, b = np.asarray(a), np.asarray(b)
    if not np.all(np.isfinite([a, b])) or min(np.linalg.norm(a), np.linalg.norm(b)) < .99:
        raise ValueError(f"Invalid directions {a}, {b}")
    return float(np.degrees(np.arctan2(np.linalg.norm(np.cross(a, b)), a @ b)))


def stored_maps(project, exe):
    assets = {doc["id"]: doc for _, doc in project_catalog.documents(project, exe)}
    maps = {}
    for doc in assets.values():
        if doc["kind"] != "material":
            continue
        params = doc["payload"]["parameters"]
        binding = params.get("normal_texture")
        if not binding:
            continue
        texture = assets[binding["texture"]]["payload"]
        key = texture["image"]["sha256"]
        with Image.open(BytesIO(project_catalog.object_bytes(project, key, exe))) as image:
            rgb = image.convert("RGB").getpixel((image.width // 2, image.height // 2))
        maps[doc["name"]] = dict(id=doc["id"], binding=binding, rgb=list(rgb), roughness=params["roughness"],
                                 extent=texture["extent"], scale=params["normal_scale"])
    return maps


def read_normals(folder, provider, count):
    report = json.loads((folder / f"{provider}.json").read_text())
    scene, = report["scenes"]
    capture, = scene["captures"]
    primary = capture["providers"]["primary"]
    mode = "software_primary" if provider == "software_ray" else "raster"
    if (report["status"] != "success" or capture["linear_product"] != "normals"
            or capture["effective_settings"]["primary_visibility"] != provider
            or primary["effective"] != mode or primary["fallback"]):
        raise ValueError(f"Unexpected {provider} capture or fallback")
    path, = (folder / provider).glob("*.pfm")
    with path.open("rb") as f:
        if f.readline().strip() != b"PF" or list(map(int, f.readline().split())) != [32 * count, 32] or float(f.readline()) != -1:
            raise ValueError(f"Unexpected PFM format in {path}")
        pixels = np.fromfile(f, "<f4").reshape(32, 32 * count, 3)
    tiles = pixels.reshape(32, count, 32, 3).transpose(1, 0, 2, 3)
    return tiles[:, 8::16, 8::16].reshape(count, 4, 3).astype(float), report["build"]


def verify(folder, cases, colors, stored, reimported):
    cycles = json.loads((folder / "cycles.json").read_text())
    results = {"materials": stored, "cases": {}, "builds": {}}
    failed = []
    captures = {}
    for provider in ("raster", "software_ray"):
        captures[provider], results["builds"][provider] = read_normals(folder, provider, len(cases))
    for index, (name, (image, expected)) in enumerate(cases.items()):
        normals = np.asarray(cycles[name])
        # Blender X, Y, Z become engine X, Z, Y. This reference never reads
        # a generated tangent, a native texture or another provider's answer.
        reference = normals[:, [0, 2, 1]]
        targets = np.broadcast_to(expected, (4, 3))
        source_error = max(angle(a / np.linalg.norm(a), b) for a, b in zip(targets, normals, strict=True))
        row = dict(source_degrees=source_error, cycles=cycles[name], native_expected=reference.tolist())
        results["cases"][name] = row
        # Half a code in each signed UNORM8 channel permits ~0.39 degrees.
        # Allow 0.5 degrees for source quantization and 0.6 more from a baked
        # RGBA8 map plus the renderer's half-float normal output.
        if np.max(abs(np.linalg.norm(normals, axis=1) - 1)) > .001 or source_error > .5:
            failed.append(f"{name} source")
        if name not in stored or stored[name] != reimported.get(name):
            failed.append(f"{name} missing or changed on reimport")
        elif name not in ("world-bake", "mapping", "split-charts", "strength"):
            r, g, b = colors[image] if image != "pattern" else colors["down"]
            asset = stored[name]
            if (asset["rgb"] != [r, 255 - g, b] or asset["extent"] != [4, 4]
                    or asset["binding"]["texcoord"] != int(name == "uv1")
                    or asset["binding"]["sampling"]["magnification"] != "nearest"):
                failed.append(f"{name} direct binding")
        for provider, values in captures.items():
            actual = values[index]
            error = max(angle(a, b) for a, b in zip(actual, reference, strict=True))
            row[provider] = dict(normals=actual.tolist(), degrees=error)
            if np.max(abs(np.linalg.norm(actual, axis=1) - 1)) > .002 or error > .6:
                failed.append(f"{name} {provider} ({error:.3f} degrees)")
    results["failures"] = failed
    (folder / "results.json").write_text(json.dumps(results, indent=2, allow_nan=False))
    if failed:
        raise ValueError(", ".join(failed))
    for provider in captures:
        peak = max(row[provider]["degrees"] for row in results["cases"].values())
        print(f"{provider} passed {len(cases)} cases, peak error vs Cycles {peak:.4f} degrees")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--previous-exe", type=Path, help="Create the project with an older compatible Blender importer")
    parser.add_argument("--blender", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    folder = args.output.resolve()
    folder.mkdir(parents=True)
    environment = dict(os.environ, LOCALAPPDATA=str(folder / "Profile"),
                       TAJS_BLENDER_EXECUTABLE=str(args.blender.resolve()))

    def run(name, *options, exe=args.exe):
        result = execute([exe, *options], folder, name, environment, 180)
        if result["status"] != "passed":
            raise RuntimeError(f"{name} failed. See {result['log']}")
        return Path(result["log"])

    # On a +Z Blender plane, T and B point right and up. Reflecting an axis
    # reverses its contribution. The rotated UV chart has T=+Y and B=-X.
    cases = {
        "positive": ("green", [0, .6, .8]), "negative": ("down", [0, -.6, .8]),
        "red": ("red", [.6, 0, .8]), "neutral": ("flat", [0, 0, 1]),
        "mirror-u": ("red", [-.6, 0, .8]), "mirror-v": ("green", [0, -.6, .8]),
        "uv1": ("green", [-.6, 0, .8]), "negative-scale": ("red", [-.6, 0, .8]),
        "mapping": ("pattern", [0, .6, .8]), "split-charts": ("green", [-.6, 0, .8]),
        "world-bake": ("green", [0, .6, .8]),
        "strength": ("green", [0, .3, .9]),
        # Both EXR pixels in Blender and PFM scanlines run bottom to top.
        "quadrants": ("pattern", [[0, 0, 1], [0, -.6, .8], [.6, 0, .8], [0, .6, .8]]),
    }
    colors = {"green": (128, 204, 230), "down": (128, 51, 230), "red": (204, 128, 230), "flat": (128, 128, 255)}
    for name, rgb in colors.items():
        Image.new("RGB", (4, 4), rgb).save(folder / f"{name}.png")
    pattern = Image.new("RGB", (4, 4), colors["red"])
    pattern.paste(colors["green"], (2, 0, 4, 2))
    pattern.paste(colors["flat"], (0, 2, 2, 4))
    pattern.paste(colors["down"], (2, 2, 4, 4))
    pattern.save(folder / "pattern.png")
    (folder / "inputs.json").write_text(json.dumps({k: v[0] + ".png" for k, v in cases.items()}))
    fixture = Path(__file__).resolve().parents[2] / "tests/workflows/blender_normal_fixture.py"
    run("source", "-b", "--factory-startup", "--disable-autoexec", "--python-exit-code", "1",
        "--python", fixture, "--", folder, exe=args.blender)
    project = folder / "Project" / "Normals.tproject"
    initial = args.previous_exe or args.exe
    run("initialize", "--project", project, "--init-project", "Normals", exe=initial)
    imported = run("import", "--project", project, "--import-asset", folder / "subject.blend", "--project-source",
                   exe=initial)
    scene_path, scene = imported_scene(project, imported)
    for source in folder.glob("*.png"):
        if not any(f["sha256"] == digest(source) and project_catalog.object_bytes(project, f["sha256"], args.exe) == source.read_bytes()
                   for f in scene["source"]["snapshot"]):
            raise ValueError(f"Missing original bytes for {source.name}")
    original = stored_maps(project, args.exe)
    run("edit", "--project", project, "--set-asset-property", original["positive"]["id"], "roughness", "0.375")
    if args.previous_exe:
        run("upgrade", "--project", project, "--reimport-asset", scene["id"], "--allow-index-matches")
    stored = stored_maps(project, args.exe)
    if stored["positive"]["roughness"] != .375 or any(stored[k]["id"] != original[k]["id"] for k in cases):
        raise ValueError("Material identity or authored roughness changed")
    run("reimport", "--project", project, "--reimport-asset", scene["id"], "--allow-index-matches")
    reimported = stored_maps(project, args.exe)
    camera, = (r for r in entities(run("reopen", "--open", scene_path, "--list-entities"))
               if "camera" in r["components"].split(","))
    for provider in ("raster", "software_ray"):
        run(provider, "--open", scene_path, "--capture-camera", camera["id"], "--primary-visibility", provider,
            "--capture-dir", folder / provider, "--capture-report", folder / f"{provider}.json",
            "--size", f"{32 * len(cases)}x32", "--technique", "hard", "--output", "normals", "--linear")
    verify(folder, cases, colors, stored, reimported)


if __name__ == "__main__":
    main()
