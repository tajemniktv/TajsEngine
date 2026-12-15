# Rendering test project

These immutable inputs preserve the authored scenes and identities from
revision `8032367`. The Development build converts and verifies a disposable
project in `cmake-build-clang-development/tests/rendering/`. Open that copy.
Rebuilding the fixture can discard edits. Keep durable work elsewhere.

## Winter Courtyard

Open Winter Courtyard in the generated project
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

## Contribution and visibility checks

Run the Development regression tests from the repository root. The settings
and planning cases run without a GPU. Check the hardware results for skips.

```powershell
python tools/tajs.py test --preset development --filter 'RendererFramePlan|SettingsTypedScopes|RendererCaptureReport'
python tools/tajs.py test --preset development --filter 'RendererPrimaryModesGpu|RendererReferencePathGpu|RendererReconstructionGpu|DirectWorkAndDisplayIsolation|RendererViewLayersGpu|RendererScreenDiffuseGpu|EditorViewportGpu|editor.play_session'
```

The planner enumerates contribution masks for both estimators and the reference
override. These are ownership checks. The GPU tests use selected fixtures with
known radiance, material identity and query counts. A zero RGB value alone
cannot identify a missed ray. Check the receiver weights and issued queries.
An unlit black hit owns coverage even though it skips direct evaluation.

For visual review use [native captures](../../../docs/DEVELOPMENT.md#capture-and-compare)
on a disposable copy of the generated project. Open
`Content/Levels/MaterialStudio.tscene` at 640×360 with
`--output lighting --technique hard --linear`. Keep the camera and settings
fixed except for the indicated change. Save each run in a separate directory.

| Comparison | What to inspect |
| --- | --- |
| Raster visibility buffer, raster forward control, software primary | Confirm effective providers, then inspect silhouettes, material transitions and hard-shadow boundaries. Coverage rules can move individual boundary samples. Compare scene-linear RGB and inspect peak differences as well as mean error. |
| Direct diffuse and specular off | Check that emitters and environment shading survive. |
| Display exposure increased by two stops | The displayed PNG should change and the linear PFM should remain identical. |
| Path Reference with interactive contributions enabled and disabled | Use equal samples, bounces and resolution. Compare raw PFM bytes across fresh processes. |

Ray queries omit lines and points. Scene reflections cover opaque isotropic
substrates. Other lobes and view layers retain environment estimates. Composable
lighting approximates optical boundaries as slabs and cannot integrate authored
volume media. Full path integration replaces overlapping estimators. Splitting
terms between paths and composable lighting is unsupported. This suite does
not qualify every asset, driver, hardware backend, generated frame or combination
of reconstruction, streaming pressure and moving geometry.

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
camera, 256 samples per pixel and an eight-bounce cap. Replay changes the
interactive lighting, reconstruction, adaptation and sampling settings. Both
runs must integrate at native resolution without interactive passes or
allocations for shadows and indirect caches. The report retains the
source and executable hashes, capture camera, providers, and PNG and raw
scene-linear RGB PFM paths and hashes. Use `--import-only` to run the CPU checks
or `--scene Material` to select one fixture.

The replay check requires identical linear PFM bytes on the test machine with
the same build and adapter. The PBRT sources also define standalone film,
integrator and sampling settings for running `pbrt` separately. Native RGB
transport, conductor Fresnel and finite-sample behavior can differ from PBRT.
Use the raw linear captures and record the renderer, film settings, provider,
sample budget and tolerance for independent comparisons. [PBRT-v4 format reference](https://pbrt.org/fileformat-v4)
