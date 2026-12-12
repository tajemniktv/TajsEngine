# Rendering test project

This is the small native Lab project from revision `8032367`, preserved for
renderer, asset-storage and capture tests. Its Levels, assets and Bulk files
define the test inputs. Keep its saved identities and source dependencies
together. Test code creates writable copies or disposable projects when needed.

## Winter Courtyard

Open [Winter Courtyard](Content/Levels/WinterCourtyard.tscene) in the editor
and press **Ctrl+F5**. The Scene links the original Courtyard. Its own camera
looks along the walk toward two wind-driven banners. Two warm uplights sit
beside the steps. Snow starts in flight and passes through the paving without
accumulating. The emitter produces 48 flakes per second with a four-second
lifetime. The wind on the cloth and the drift of the flakes are independent.

Press **F1**, switch off a light and press **F5**. Switch it back on and
press **F9**. The light should go out again and the snow should resume from
the saved instant. The banners restart from their hanging pose. Press **Esc**
twice to return to the editor. Select **Winter wind** in the Outliner and
clear **Active** in Details to remove snow and both banners. The courtyard
and uplights should remain. Undo to bring the weather back.

## Rendering reference fixtures

These three standalone PBRT-v4 documents define the source geometry, camera,
materials and lights in text. Each renders without textures or external assets.
They use metres, +Y up, camera forward +Z, and linear sRGB reflectance and
emission. Emission values are the source RGB radiance values copied into native
emissive materials. Each scene uses one one-sided rectangular emitter and a
zero-strength environment.

| Source | Camera and film | Workload |
| --- | --- | --- |
| [Cornell](reference/Cornell.pbrt) | Eye `(0, 1.2, -4.4)` m, perspective 30° vertical, 256 × 256 | A 2.4 m Cornell-style room with diffuse red, green and neutral walls, two matte blocks, and a 0.76 × 0.56 m ceiling emitter of RGB radiance `(18, 18, 18)`. The colored walls provide a color-bleed target. This is a repository-authored RGB scene. |
| [Material](reference/Material.pbrt) | Eye `(0, 0, -4)` m, orthographic 4.2 × 2.1 m, 320 × 160 | Four flat swatches share the angle and emitter. Neutral and blue diffuse materials use explicit RGB reflectance. The two conductors share `eta = 0.25`, `k = 3` and use GGX alpha `0.04` and `0.36`. Native import maps those to roughness `0.2` and `0.6`, with RGB F0 computed at normal incidence. |
| [Penumbra](reference/Penumbra.pbrt) | Eye `(0.6, 0, -6)` m, orthographic 4 × 2 m, 320 × 160 | A black blocker lies halfway between a rectangular emitter and a diffuse receiver. At receiver `y = 0`, the full shadow spans `x = 0…1` m and the penumbrae span `x = -1…0` and `1…2` m. These are geometric bounds. Irradiance across the receiver also changes with distance and angle. |

From the repository root, use a Development binary and a fresh output directory.

```powershell
$exe = '.\cmake-build-clang-development\TajsEngine.exe'
python tools/validation/rendering_fixtures.py --exe $exe --output .codex/temp/reference-fixtures
```

The runner creates isolated native projects, imports managed PBRT sources,
reopens the imported `.tscene` files, and checks their camera, material and mesh
records. It captures each Scene twice in separate processes, using its imported
camera, 256 samples per pixel and an eight-bounce cap. The report retains the
source and executable hashes, capture camera, providers, and PNG and raw
scene-linear RGB PFM paths and hashes. Use `--import-only` to run the CPU checks
or `--scene Material` to select one fixture.

The replay check requires identical linear PFM bytes on the test machine with
the same build and adapter. The PBRT sources also define standalone film,
integrator and sampling settings for running `pbrt` separately. Native RGB
transport, conductor Fresnel and finite-sample behavior can differ from PBRT.
Use the raw linear captures and record the renderer, film settings, provider,
sample budget and tolerance for independent comparisons. [PBRT-v4 format reference](https://pbrt.org/fileformat-v4)
