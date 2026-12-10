# Lighting reference fixtures

These three portable fixtures are recovered from TajsGodot revision
`85c1f14eb0cc9d916f5d2f28605a88efa9508d33`,
`TajsEngineLab/assets/lighting_fixtures/`. They are distinct from the existing
native Lab fixtures. The GLBs and JSON sidecars are the pinned inputs, not
golden images, a replacement material model or a new scene format.

| Fixture | What it exercises | Emitter |
| --- | --- | --- |
| Cornell box | Diffuse transport, occlusion and red/green color bleed | 1,350 lm, 0.62 × 0.53 m |
| Material bench | Matte porcelain, two copper roughnesses, clearcoat and tinted solid glass | 2,350 lm, 2.45 × 0.58 m |
| Penumbra bench | The same finite panel over three blocker heights | 1,800 lm, 0.70 × 0.44 m |

The JSON records the exact camera, linear material inputs, transforms and
physical quantities. Panel luminance is flux divided by π times emitting area
(front-hemisphere Lambertian emission). Sidecar exposure and focus are source
metadata; the capture below validates pinhole geometry and unexposed linear
radiance, not the old engine's camera exposure, DOF, AgX or its renderer.

## Native import and capture

Run from the repository root with Python 3.11+ and a built Windows executable
with staged runtime assets. Every output directory must be new:

```powershell
python tools/benchmarks/lighting_fixtures.py --exe ./cmake-build-clang-development/TajsEngine.exe --out .codex/temp/lighting-import --prepare-only
python tools/benchmarks/lighting_fixtures.py --exe ./cmake-build-clang-development/TajsEngine.exe --out .codex/temp/lighting-warp --fixture cornell_box --fixture penumbra_bench
python tools/benchmarks/lighting_fixtures.py --exe ./cmake-build-clang-development/TajsEngine.exe --out .codex/temp/lighting-rdna1 --hardware --size 320x180 --samples 32 --bounces 6
```

The runner uses native project creation, GLB import, placement, detach and
project validation. It selects the imported camera in the disposable level
and removes the starter light and camera. Direct `--open fixture.glb` uses a
model-viewer auto frame and is **not** an equivalent capture. It records input
and executable SHA-256s, raw PFM, native report and logs separately from the
checked-in inputs. Match adapter, driver, build, size, samples and bounces when
comparing runs. Smoke checks only establish a valid import and finite,
nonblack output. WARP is not a pass criterion: a Cornell retry timed out waiting for a submitted frame. Use the hardware target for the full check.

## Independent comparison

`reference/penumbra_direct_lux.csv` contains 195 world-space direct irradiance
and weighted-visibility references from 256×256 midpoint samples on the panel,
including the three blockers and their supports. Its values are **lux at the
receiver**, not RGB pixels. Compare an equivalent irradiance/visibility probe
before attempting an image-space threshold. The comparison and tolerances
belong to #3. No new reference framework or image golden is introduced here.

## Initial verification

Windows RX 5700 XT, Development executable SHA-256 `86cbd822a88ef9fced0d95ed606cb14178440ac501a17142e62feb6d83fe2246`: all three imported, validated and captured at 64x36, 4 spp, 4 bounces. This is a smoke result, not a performance or visual-accuracy claim.
