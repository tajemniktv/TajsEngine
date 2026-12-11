# Outdoor sky and atmosphere validation

The December 11, 2026 run for [the outdoor sky milestone](https://github.com/tajemniktv/TajsEngine/issues/218)
used the Windows Development build, an AMD Radeon RX 5700 XT (driver
32.0.21045.29003) and D3D12 API validation. The fixture follows the outdoor
authoring checks in [TajsGodot's Sky3D scene test](https://github.com/tajemniktv/TajsGodot/blob/ff89289d3026afcfc294c75ba6ae21bc091196a0/engine-tests/lab/verify_sky_3d.gd).
The measurements below are from TajsEngine.

```powershell
$engine = '.\cmake-build-clang-development\TajsEngine.exe'
& $engine --test '--gtest_filter=SceneSkyBake.*:SceneProjectAuthoringSession.OutdoorAtmosphereUndoAndReopen:AssetsProceduralAtmosphere.*:AssetsProceduralAuthoring.*:RendererAtmosphereViewGpu.*:RendererOutdoorSkyGpu.*' --test-hardware --test-validation=api --test-artifacts .codex/artifacts/validation/outdoor-sky
python tests/workflows/outdoor_clock.py $engine --hardware --artifacts .codex/artifacts/validation/outdoor-clock
```

`RendererOutdoorSkyGpu.MatchedRasterAndSoftwarePath` uses the same scene,
camera, sky recipe and 192 × 120 output in raster and software Path Reference.
The path frames use 12 samples per pixel and three bounces. It captures the
sky and a lit receiver at four times of day. Isolated comparisons validate
solar alignment, phase shading of the moon and the contribution of stars to
the camera backdrop. The noon receiver keeps the same lighting with the
cosmetic sky details disabled. Removing the directional lights at the same
noon changes receiver radiance. The clock moves the same caster's morning
and afternoon ground shadows to opposite sides in both render modes. Clear,
broken and overcast settings share the same celestial state.

| Observation | Raster | Software Path Reference |
| --- | ---: | ---: |
| Dawn, noon, dusk, midnight sky luminance | 0.028, 0.537, 0.145, 0.00026 | 0.028, 0.536, 0.145, 0.00030 |
| Relative change at the near receiver with fog and aerial perspective | 0.8% | 1.2% |
| Relative change at the dark distant ridge with the same settings | 120% | 144% |
| Noon lighting or reference GPU pass | 0.105 ms | 19.90 ms |
| Noon lighting or reference GPU pass with fog and aerial perspective | 0.114 ms | 19.10 ms |

The pass timings are single samples from the small matched fixture. The
raster lighting pass changed by 0.009 ms at this resolution. The path samples
give observed pass times, with too little evidence to infer the cost of the
extra work independently of timing variation.

A warmed 256 × 128 bake with broken clouds took 51–54 ms at dawn, 104–107 ms
at noon, 99–111 ms at dusk and 3.0–3.3 ms at midnight. The corresponding
changed environment took approximately 2–3.4 ms to publish to the renderer.
Interleaving independent latitude rows across up to four CPU lanes brought the
measured noon bake down from 369 ms with the same sky recipe. In a 48-request
scrub burst, enqueueing took 0.057 ms. The final coherent sky and lights
appeared 113 ms after the start of the burst.

`RendererAtmosphereViewGpu.MetricOpticalDepth` compares the combined camera
segment against an independent double-precision integration. It covers near,
distant and elevated receivers and the fogged background without an HDR map.
The native editor workflow checks that two drag samples render before release,
that one Undo reverses the scrub, and that pause, a step across midnight, and
reopening preserve the authored clock. The authoring and rendering cases also
reopen the Level and the native sky recipe.

Graph schema 4 now carries optional Environment fields for the clock, aerial
perspective and fog. Earlier builds reject those fields when present. New
builds reopen older files with their manual sky and disabled finite-segment
effects.

The capture directory contains the PNGs and a native `Outdoor.tproject` for
the same fixture. The editor workflow retains a separate project, UI event
traces, and a report with executable and script hashes.

WARP passed the matched outdoor and metric atmosphere cases. The separate
HDR, image-based environment and view-layer cases reached a fence timeout on
WARP and passed on the RX 5700 XT. The image-based environment timeout also
reproduced on the earlier local Debug build.
