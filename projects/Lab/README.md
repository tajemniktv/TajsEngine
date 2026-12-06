# TajsEngine Lab

The Lab is a TajsEngine project for comparing rendering techniques and exercising project authoring, importing, asset resolution, settings, serialization, and rendering together. Open `Lab.tproject` in the editor or pass it to `--open`. It opens Cornell as its startup level.

```powershell
.\cmake-build-clang-release\TajsEngine.exe --open .\projects\Lab\Lab.tproject
.\cmake-build-clang-release\TajsEngine.exe --open .\projects\Lab\Lab.tproject --all-levels --technique ray --output lighting --capture-dir .codex\temp\lab
```

| Level | What it exercises |
| --- | --- |
| Cornell | Direct lighting, local lights, and convergence in Path Reference |
| Courtyard | Shadows, larger hierarchies, instancing, and reflective surfaces |
| Fixture | Shadow and visibility comparison |
| MaterialStudio | Controlled comparisons of specular, coat, and sheen. The 1.15 and 2.10 IOR Material Instances share the 1.50 IOR Material and override only IOR. |
| MaterialChecks | Known linear RGB through a tinted absorbing volume |
| NativeTextured | Two placements sharing imported geometry, materials, and textures |
| TransmissionLab | Thin, volumetric, diffuse, and dispersive transmission |

The project descriptor supplies common renderer settings. For reproducible Path Reference comparisons, pass the workload's sampling parameters explicitly. Cornell, Courtyard, Fixture, and NativeTextured use 32 samples and 3 bounces. Use 8 samples and 4 bounces for MaterialChecks, 96 and 6 for MaterialStudio, and 128 and 8 for TransmissionLab.

```powershell
.\cmake-build-clang-release\TajsEngine.exe --open .\projects\Lab\Content\Levels\TransmissionLab.tlevel --path-samples 128 --path-bounces 8 --capture-dir .codex\temp\lab-reference
```

`Content/Levels` contains `.tlevel` files. Reusable meshes, materials, textures, and compositions are `.tasset` files under `Content/`. `Bulk/` contains the corresponding content-addressed geometry and image payloads. Keep those directories with the descriptor when copying the project. `Sources/Textured.gltf` is available for reimport. Native placements use their saved payloads when the source is unavailable.

Run the [Lab benchmark](../../docs/lab-benchmarks.md) for reproducible comparisons. CTest also opens and captures this project by its descriptor path.
