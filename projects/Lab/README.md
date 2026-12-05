# TajsEngine Lab

The Lab is a TajsEngine project for comparing rendering techniques and exercising project authoring, importing, asset resolution, settings, serialization, and rendering together. Open `Lab.tproject` in the editor or pass it to `--scene`. It opens Cornell as its startup level.

```powershell
.\cmake-build-clang-release\TajsEngine.exe --scene .\projects\Lab\Lab.tproject
.\cmake-build-clang-release\TajsEngine.exe --scene .\projects\Lab\Lab.tproject --all-levels --technique ray --output lighting --capture-dir .codex\temp\lab
```

| Level | What it exercises |
| --- | --- |
| Cornell | Direct lighting, local lights, and convergence in Path Reference |
| Courtyard | Shadows, larger hierarchies, instancing, and reflective surfaces |
| Fixture | Shadow and visibility comparison |
| MaterialStudio | Controlled comparisons of specular, coat, and sheen |
| MaterialChecks | Known linear RGB through a tinted absorbing volume |
| NativeTextured | Two placements sharing imported geometry, materials, and textures |
| TransmissionLab | Thin, volumetric, diffuse, and dispersive transmission |

`Content/Levels` contains `.tlevel` files. Reusable meshes, materials, textures, and compositions are `.tasset` files under `Content/`. `Bulk/` contains the corresponding content-addressed geometry and image payloads. Keep those directories with the descriptor when copying the project. `Sources/Textured.gltf` is available for reimport. Native placements use their saved payloads when the source is unavailable.

Run the [Lab benchmark](../../docs/lab-benchmarks.md) for reproducible comparisons. CTest also opens and captures this project by its descriptor path.
