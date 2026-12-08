# PBRT, visibility lighting, terrain and sky verification

This records the December 8, 2026 continuation based on commit
`35c219b2befcf31ee8111e06aa6ab1fb8b721bc9`. The earlier
[engine expansion verification](engine-expansion-validation.md) remains an
unchanged historical record. Implementation contracts are in
[PBRT transport](pbrt-transport.md), [visibility](visibility-pipeline.md), and
[terrain and sky](terrain-and-sky.md).

## Implemented increment

| Area | Implemented behavior | Boundary of this result |
| --- | --- | --- |
| PBRT | Explicit inside/outside homogeneous media, camera media, null boundaries, physical relative dielectric IOR, and separate thin-sheet transport; native persistence and stable reimport | RGB transport; no fiber BSDF, native curves, heterogeneous grids, volume emission, or PBRT integrator equivalence |
| Visibility lighting | The winning triangle's material and composable lighting are evaluated by one fullscreen resolve, sharing the material implementation with direct raster rendering | Normal/motion/identity preparation still has its own dependency-driven pass; no total-frame performance or complete Synapse parity claim |
| Terrain | Deterministic chunks, camera/display-pixel LOD selection, full fine boundary samples, coherent raster/shadow/ray publication, and a captured height-map brush stroke with one Undo step | Resident heightfields, without streaming, geomorphing, layer painting, or a three-dimensional viewport brush |
| Sky | RGB ozone absorption, cached atmospheric transmittance, and an isotropic higher-order scattering approximation in the shared HDR environment bake | Distant environment lighting; no aerial perspective, clouds, spectral transport, or terrain-cast atmospheric shadows |
| Authored cameras | Reflected camera frames retain film orientation, physical material sidedness and tangent frames; sky rays share the finite/infinite/orthographic primary-ray reconstruction | Camera reflection is derived from the authored transform; this adds no new camera/lens model |

Material properties were appended without renumbering the existing properties.
Old native terrain and sky recipes have explicit compatibility defaults. The
new independent Path Reference terrain path uses the full authored mesh, while
ordinary rendering uses the selected LOD. Camera-medium changes invalidate path
accumulation even when geometry is unchanged.

## Build and device

The development preset built successfully on Windows with assertions enabled.
The integrated build, corrected camera generation and subsequent focused
test-fixture rebuilds passed. Final evidence below uses the corrected editor
executable SHA-256:

```text
a486011566b66a7bf210933573ccc2bdad4274215aea4816ca524ad51b2458f7
```

GPU gates ran sequentially on the Radeon RX 5700 XT. Tests explicitly requesting
`--debug-layer` used the D3D12 API debug layer; this is distinct from GPU shader
instrumentation requested by `--validate`. No hardware ray tracing or mesh shader
support is assumed. The existing software triangle acceleration remains the ray
query provider on this device.

Artifacts are retained on the development PC in
`E:\dev\TajsEngine\.codex\temp\expansion-phase2-20261208`. They include complete
command lines, status/exit code, UTC timestamps, logs, native projects and image
artifacts. The reports below describe different kinds of evidence; successful
conversion alone is not a rendered-image comparison.

## CPU and hardware gates

| Gate | Observed result | Evidence in the artifact directory |
| --- | --- | --- |
| Selected non-GPU CTest suite | 43/43 passed | `cpu-camera-final.log` and `.json` |
| Frame plan, cascades, light tree and probe scheduling | 4/4 passed | `cpu-renderer-camera-final.log` and `.json` |
| Authored camera geometry, sky and history | Passed, hardware/API layer, 0.985 s | `gpu-camera-correctness.log` and `.json` |
| PBRT optical/medium transport | Passed, hardware/API layer, 8.025 s | `gpu-pbrt-camera-final.log` and `.json` |
| Terrain publication and LOD | Passed, hardware/API layer, 6.772 s | `gpu-terrain-camera-final.log` and `.json` |
| Triangle/line/point visibility | Passed, hardware/API layer, 7.285 s | `gpu-topology-camera-final.log` and `.json` |
| Visibility lighting and culling | Passed, hardware/API layer, 7.068 s | `gpu-visibility-camera-final.log` and `.json` |
| Existing material extensions | Passed, hardware/API layer, 7.237 s | `gpu-material-extensions-camera-final.log` and `.json` |
| Existing bump mapping | Passed, hardware/API layer, 6.813 s | `gpu-bump-mapping-camera-final.log` and `.json` |
| Existing scattering transport | Passed, hardware with the test's default validation, 16.762 s | `gpu-scattering-transport-camera-final.log` and `.json` |
| HDR assets | Passed, hardware with the test's API validation default, 6.784 s | `gpu-hdr-assets-camera-final.log` and `.json` |
| FSR 3.1.6 reconstruction and presentation inputs | Passed, hardware with the test's API validation default, 43.344 s | `gpu-fsr-camera-final.log` and `.json` |

The PBRT test executes shared shader mathematics for relative refraction,
Fresnel, total internal reflection and thin sheets. Rendered fixtures test Beer
attenuation, an independently calculated single-scattering slab, medium changes
across separate boundary meshes, clipped boundaries, shadow connections,
unbounded camera media, and accumulation reset. It also exercises a scattering
camera medium with a finite light and no published mesh geometry.

Atmosphere CPU tests include an independent absorption-only ground-lighting
calculation with the ozone tent's analytical 15,000 m integral. They also check
linear source intensity, nonnegative higher-order contribution, ground-reflected
scattering, zero-source darkness, monotonic absorption and finite supported
extremes. These checks do not establish reference-image agreement for the sky.

Terrain CPU checks include irregular grids, boundary equality at every supported
LOD, conservative error bounds, unchanged chunk reuse, exact inverse brush
operations, native recipe versions and publication/history rules. The hardware
fixture selects **1,536 near triangles, 624 far triangles, and 1,536 independent
Path Reference triangles**. Raster, visibility and software-primary outputs are
compared with explicit mesh publication. It also verifies resize behavior and
loss/recovery of valid motion correspondence on changed topology.

### Authored camera and sky correction

The imported `glass-of-water` and `teapot-full` cameras have reflected frames.
The earlier runtime retained their forward/right directions but rebuilt a proper
rotation that lost the source up direction. The correction derives film-Y
reflection from the authored basis and applies it in projection. Raster winding
compensation preserves physical front/back coverage without changing tangent
handedness; independent shadow-map projections retain their own sidedness.
Native camera construction, FSR presentation orientation and temporal-history
resets now retain that reflection. Editor handle size and selection framing use
absolute projection scales. The CPU viewport test checks mirrored handle/ring
positions, axis selection and matching positive world-space drag displacement.

The focused GPU camera fixture checks finite and infinite perspective and
orthographic projection with both reflection states across seven primary routes:
direct raster, visibility resolve, software primary, their three path-transport
counterparts and independent Path Reference. It checks exact surface identities,
single/double-sided coverage, analytic tangent normals and stable/reset history.
The sky fixture checks finite HDR results at a million-metre-scale origin,
opposite hemisphere placement under reflection and parallel orthographic rays.
Both sky and primary reconstruction use camera-relative inverse projection at
clip depths 0 and 0.5, avoiding the infinite-far divide by zero.

Two initial camera fixture failures were numerical expectations, retained in
`gpu-camera-final.log` and `gpu-camera-validated.log`. The first used RGBE for an
exact-color reference; its decoder reconstructs mantissa-bin midpoints. The
fixture now uses linear float PFM so the analytic colors, including zero
channels, survive encoding exactly. The second encountered the existing FP16
retained vertex-modulation contract: an interpolated unit value immediately
below one can become `1 - 2^-11`. Only the three shared-primary path routes use
that precise one-sided color interval plus eight float epsilons of arithmetic
slack. Other color, identity, coverage and normal checks retain their own
unchanged assertions. No production image precision was altered to pass either
fixture.

The FSR gate additionally checks reflected-film history reset, infinite depth,
resize, HDR reconstruction and native/upscaled presentation inputs. It validates
the inputs supplied to frame generation; this gate does not claim a new frame
generation dispatch or image-quality comparison.

### Visibility comparison and its numerical limit

The final fixture retains exact surface-ID equality, material/motion checks and
a maximum three-code-value display-image difference. It covers perspective,
orthographic, mirrored, back-facing and near-plane-crossing triangles;
transformed texture coordinates and layered materials; unshadowed, hard-map,
filtered-map and ray-shadow lighting; and screen/ray AO.

Recorded triangle lighting commands fall from **2 to 0** for the perspective and
orthographic fixtures, with **one fullscreen lighting resolve**. The near-plane
fixture records **1 to 0**. These are CPU-recorded draw-command counts, not total geometry
work, executed triangle counts or a measured performance improvement. Maximum
reported raw HDR differences range from 0.000127245 to 0.0501719; HDR finiteness
and display-image agreement are separate assertions.

The first fixture exposed a single differing shadow-map receiver. Independent
double-precision projection estimates place it within 0.0001553 texel of a
nearest-sample boundary. The entire hard-shadow point-light contribution
changed at that pixel, while its normals matched and unshadowed/ray controls
passed. Independent double-precision projection identified the discontinuity.
The fixture light moved from y=1.30 m to y=1.31 m, with an independently estimated
0.312773 texel to the nearest boundary. No production precision was changed and no comparison
threshold was widened. The failed captures and diagnostics remain available.

## Source corpora

### PBRT conversion

The fresh 32-scene run passed managed import, stable reimport and native level
reopening for **27/32 documents**, compared with 23/32 in the preceding record.
All 32 root source hashes match that record. The newly passing scenes are:

- `glass-of-water`
- `staircase2`
- `teapot-full`
- `volumetric-caustic`

The remaining failures are explicit: `curly-hair`, `furball`, `hair-curl` and
`straight-hair` require hair materials. `living-room-3` now passes its homogeneous
medium declarations and reaches its next unsupported construct: 400,000
cylindrical curves in `models/.pbrt`. The importer does not omit these constructs
and report a partial scene as successful. The full corpus command returns a
nonzero exit code because those five scenes remain unsupported.

Evidence: `pbrt-corpus-camera-final/report.json`, whose executable hash matches
the corrected generation above. Its rendering field remains `not_run` because
this runner measures conversion and persistence.

### Representative PBRT rendering

Both representative captures passed on hardware at **160 by 90 pixels, 64
samples per pixel and eight BSDF/phase events**. The helper selects the imported
camera, preserves imported lights and emissive materials, removes the isolated
Level's synthetic default sun, and supplies a black environment only when the
source has none. Both report `software_path` with no fallback. Source scene
hashes and imported native entity/asset records remain unchanged.

| Scene | Finite linear RGB range | Mean linear RGB |
| --- | --- | --- |
| `glass-of-water` | 0 to 10.186913 | (0.2803435, 0.4269722, 0.5263013) |
| `teapot-full` | 0 to 12.679138 | (0.3040629, 0.2964332, 0.3052904) |

Evidence: `pbrt-authored-camera-final/report.json`, with paired PNG/PFM captures
and per-scene reports under its `samples` directory. Both capture reports retain
the source-camera reflection explicitly as `reflected_y: true`. They are noisy,
low-sample render checks, not converged beauty
images or comparisons with PBRT. The first helper attempt requested a bounce
budget above the public limit and failed before GPU work; its logs are preserved.

### glTF rendering regression

The corrected-generation hardware run passed **345/345 documents across 153
models** at 128 by 96 pixels in lighting mode. Every final attempt uses the
updated driver fingerprint; all 345 scene-linear captures passed finite-pixel
checks, no fallback reason was reported, and source preservation passed. This
run uses automatic model framing and the default pose, with ambient occlusion
disabled.

The first attempt recorded 131 successful renders before Windows denied atomic
replacement of the live report while it was being inspected. This is a report
I/O interruption, with no engine rendering failure reported. The runner now
retries Windows sharing errors within a bounded interval while retaining atomic
publication. Its driver hash is part of the render fingerprint, so the changed
driver invalidated reuse of those 131 captures: all 345 documents were rendered
again, within the resumed report's preserved attempt history. The successful
resumed invocation completed in 135.757 s.
The Windows deny-delete fault test passed transient-lock recovery, bounded
persistent-lock failure and preservation of both the published and pending JSON
(`report-sharing-retry.log` and `.json`).

Evidence: `gltf-render-camera-final/report.json` and
`gltf-render-camera-resumed.json`/`.log`. The original run and the earlier
`gltf-render-hardware` generation remain historical evidence. The final corpus
was clean and pinned at revision
`e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea`.

| Final render identity | SHA-256 |
| --- | --- |
| Runtime/settings/corpus fingerprint | `4bc1665527c79228263ae1e1737b0f32455f28e597d2278dcca6c72a3a01a760` |
| Native render probe | `21eea104cc934ad66b41dbb4bf7656250645166ad071108da7b88cfa24062c2b` |
| Python driver | `1d4bb7a9fc8d95bc85dd7a58e0f24f536a3e6a2d39265e13c1ad3d7f1e276786` |

The runner checks PNG structure and checksums, finite PFM data,
executable/probe/shader fingerprints and source preservation. Successful smoke
captures do not establish per-extension semantic equivalence, animated-pose or
material-variant behavior, or reference-image visual fidelity; those report
counts remain explicitly zero.

## Real editor workflow

`tools/validation/procedural_editor.py` passed all three actual editor sessions
on hardware: native asset creation, terrain stroke and sky controls, and reopen.
The isolated project used a 33 by 25 heightfield, 12 chunks and a 1.25 px LOD
budget. A captured stroke changed 127 height samples. One Undo restored the
clean document; Redo, Escape cancellation, pointer cancellation, saving and
reopening passed. Sky ozone 2.25, multiple scattering Off and a 32 by 16 bake
persisted correctly. The placement Level and unrelated material were unchanged.

Evidence: `procedural-editor-camera-final/report.json`, including the corrected
executable hash, scripts, traces and heightfield hashes. Its three sessions took
7.079 s, 2.332 s and 0.923 s. The first harness run failed because the pointer
target was outside the inspector's visible scroll area; the corrected harness
uses the inspector's existing scrollbar before actual pointer dispatch. The
earlier failing run is preserved rather than overwritten.

## Review, formatting and installation

Pinned clang-format 22.1.3 checks passed for all 68 touched first-party C++ files
(`format-camera-final.log` and `.json`). Two targeted clang-tidy groups of eight translation
units each covered 15 unique production translation units, with no reported
errors (`tidy/summary.json` and `tidy-camera/summary.json`). Warning diagnostics
were inspected; they include existing
style/complexity findings, bounded arithmetic and bounded string-view parsing.
This was a targeted review, not a warning-free or full-project static-analysis
claim. Independent source review covered renderer/material ABI, shared texture
gradients, medium-aware frame planning, camera history, sky intensity accounting,
terrain publication and asset-preview preparation.

All **111 existing files under `projects`** retained their original hashes, with
no additions or removals. The isolated validation projects remain under the
artifact directory. The final comparison against the baseline is recorded in
`project-preservation-camera-final-details.json`. `git diff --check` passed.

The corrected generation was installed at
`C:\Users\tajem\AppData\Local\Programs\TajemnikTV\TajsEngine`. All **123 checked
runtime files** match the tested build, including the executable, staged shader
assets, D3D12 runtime, FidelityFX runtime files and Blender import bridge. The
installed executable's SHA-256 is the `a4860115` hash recorded above. Editor
preferences were preserved, and the installed `--graphics-info` startup exited
successfully. Its report confirms shader model 6.8, direct descriptor-heap
indexing and enhanced barriers, with DXR and mesh-shader tiers both zero on this
device.

The prior installed runtime is backed up in `installed-before-camera-final`
inside the artifact directory. Evidence: `install-verification-camera-final.json`
and `installed-camera-graphics-info.log`. Earlier installation records remain
historical and are not used as proof for this final generation.

## Reproduction

Use the repository's pinned Windows toolchain and development preset:

```powershell
cmake --preset development
cmake --build --preset development -- -j8
ctest --test-dir cmake-build-clang-development `
  -E '^(renderer|graphics)\.|^ui\.composition$|^scene\.(publication|camera_environment)$|^assets\.native_storage$' `
  --output-on-failure --timeout 120 -j4
ctest --test-dir cmake-build-clang-development `
  -R '^renderer\.(frame_plan|directional_cascades|light_tree|probe_updates)$' `
  --output-on-failure
```

Hardware test commands and corpus/editor helper invocations are retained in
their JSON records. Run GPU tests sequentially. The PBRT capture helper defaults
to 160 by 90 pixels, 64 samples and the public eight-event bounce limit; it
selects the imported camera and lights instead of the editor's synthetic sun or
preview background. Use new artifact directories when repeating corpus or
editor runs so earlier evidence remains intact.
