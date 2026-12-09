# Recovered expansion validation — December 8, 2026

This record covers the continuation recovered from the Windows checkout after
the interrupted engine expansion. It supersedes the earlier authoring-port
record for claims about this source tree. Conversion, rendered completion and
visual equivalence are distinct acceptance criteria.

## Recovery and preservation

The checkout started on `main` at
`f56defb3557d68e237f315a46b94984171cf6b4e`, with 758 changed or new files from
the interrupted session. A file archive, tracked patch and SHA-256 manifest were
created before continuing. The existing 111 project files were retained and
checked against that initial manifest. Source corpus directories are read-only;
tests use isolated projects and preference directories.

The feature work includes native glTF codecs and animation/variants, FBX rig
conversion, PBRT and Blender import, procedural sky and terrain, capability-led
descriptor publication, visibility/depth culling, project render settings, FSR
upscaling and frame-generation presentation. The contracts and limitations are
in [imports](asset-import-formats.md), [visibility](visibility-pipeline.md),
[renderer](renderer-port.md), [terrain and sky](terrain-and-sky.md), and
[frame generation](frame-generation.md).

## Build and static checks

The final development build uses clang-cl/LLD 22.1.3, Agility SDK
1.722.1-preview / SDK 722, Slang 2026.23.1, DXC 1.10.2611 and Shader Model 6.8.
`TAJS_FSR=ON`; the optional interactive CTest group is disabled and the editor
workflows are run explicitly. The complete C++/shader build passed in 129.30
seconds after the main formatting pass. The final KTX metadata fix and notice
packaging update then built successfully in 19.11 seconds. These are build
durations, not render performance measurements.

Pinned clang-format checked 193 touched first-party C/C++ files with zero
failures. Focused clang-tidy analysis of eight affected translation units
completed with zero compiler errors. Its existing style, complexity and policy
warnings were reviewed; the tree is not advertised as warning-clean. Vendored
codec sources were checked against their lock manifest: all 489 original files
matched, and the two newly retained TinyEXR attribution/license files bring the
final checked set to 491. CMake stages and installs both notices.
Git attributes preserve the locked codec snapshots' bytes across Windows
checkouts, independently of the developer's automatic line-ending setting.
The separate cgltf Draco-ID compatibility patch is documented in
`thirdparty/cgltf/TAJS_PATCHES.md`.

The final build passed all 40 selected CPU/editor-model/asset CTest cases in
2.36 seconds, plus four CPU renderer-planning cases in 0.13 seconds. These
include project setting scopes and persistence, FBX rig/native project import,
PBRT signed bump and shape coverage, strict KTX metadata decoding,
terrain/sky authoring, frame planning,
directional cascades, the light tree and probe updates.

```powershell
ctest --test-dir cmake-build-clang-development `
  -E '^(renderer|graphics)\.|^ui\.composition$|^scene\.(publication|camera_environment)$|^assets\.native_storage$' `
  --output-on-failure --timeout 120 -j4
ctest --test-dir cmake-build-clang-development `
  -R '^renderer\.(frame_plan|directional_cascades|light_tree|probe_updates)$' `
  --output-on-failure --timeout 120 -j4
```

## Hardware and provider boundaries

The validation adapter is an AMD Radeon RX 5700 XT, driver 32.0.21045.29003.
The engine reports Shader Model 6.8, resource-binding Tier 3 and direct heap
indexing. It reports tiled-resources Tier 4 separately. Those are different
capabilities: this machine does **not** expose resource-binding Tier 4 or GPU
descriptor copying. The Tier 4 descriptor test therefore skips with code 77;
actual GPU copy execution remains unqualified. The asynchronous descriptor
publication regression passed its CPU-copy path on WARP.

The adapter also reports enhanced barriers, 32–64-lane waves, native 16-bit
operations, typed-resource 64-bit atomics, typed UAV loads for
`R16G16B16A16_UNORM`, and conservative
rasterization Tier 3. DXR, mesh shaders, variable-rate shading, sampler feedback
and hardware barycentrics are unavailable here. Capability reporting is not a
claim that every optional device feature has a renderer implementation.

The signed FSR SDK is pinned at 2.4.0. The observed upscaling provider on this
adapter is FSR 3.1.6; SDK version and selected effect version are recorded
separately. The upscaling regression and real presentation-proxy test passed.
The latter observed 20 generated dispatches while exercising UI composition,
disable/re-enable, resize and resource retirement. Dispatch counters do not
establish an increased monitor refresh count or perceptual interpolation quality.

## Corpus and integration results

The pinned Khronos corpus is `glTF-Sample-Assets` revision
`e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea`. All 345 source documents from
153 models passed import, native placement/reopen, retention checks and the
CPU runtime probe. That probe evaluated 485 animation poses and 66 material
variant states, with authored graphs unchanged. These checks preceded the final
renderer fixes. See [the detailed glTF record](gltf-render-validation.md) for
source/build provenance and the separate hardware render-smoke outcome.

The corrected final build also passed **345/345 hardware lighting captures**,
covering all 153 models and every inventoried source variant at 128 × 96. Each
capture completed native import, upload, draw and readback; every PNG/PFM passed
artifact checks and every exported linear RGB component is finite. No renderer
provider fallback was reported. The pinned corpus remained unchanged. This is
render-smoke evidence, not per-sample visual or extension-semantic certification.

The first full hardware run passed 343 variants and exposed the two KTX2 metadata
failures. Its report and images remain retained. After the decoder correction,
both affected samples passed a hardware pilot; the full runner invalidated the
earlier build's successes and required the other 343 samples to render again.
The final full continuation exited zero in 140.36 seconds, in addition to that
separate two-sample pilot. Its editor executable SHA-256 is
`549efd1285aa153e7c0128249cafab1f85afd0a71aed4f81914ace22d6b68664`.

All six affected hardware regression executables passed after the renderer
corrections and before the final KTX decoder fix. Their runner verified that all
98 staged shader binaries remained
unchanged during execution. The common shader-set fingerprint is
`55572f356002078c6fab87eaf53f411bb0fd322b867fbb17ced7fa1346ea0a57`.

| Hardware regression | Result | Process duration |
| --- | --- | --- |
| Metric bump / curved and transformed normals | Passed | 27.39 s |
| HDR assets / environment-strength behavior | Passed | 27.27 s |
| Scattering / nested-medium transport | Passed | 31.53 s |
| Native primitive topology | Passed | 29.99 s |
| Material extensions | Passed | 26.88 s |
| Visibility buffer / conservative culling | Passed | 24.94 s |

The earlier integrated hardware batch also passed deformation motion,
image-based environment lighting, primary-mode combinations, ordered view layers,
light/shadow visibility, probe lighting and resource lifetimes. These cases are
identified by their earlier executable hashes in the raw report; they were not
all rerun after the final focused fixes. No software-renderer timeout is counted
as hardware evidence. API debug validation was requested for the final bump,
topology, material and visibility cases; it is not equivalent to full GPU shader
instrumentation.

The final PBRT run converted **23 of 32** reference root scenes through managed
import, managed reimport, placement and native reopen in 135.41 seconds. Kitchen,
staircase and bathroom now pass after the bump and coverage work. Nine scenes
still stop on explicit unsupported constructs. This local PBRT corpus has no Git
metadata, so no pinned upstream revision is claimed; all 32 root-document
SHA-256 values matched the recovered baseline.

The Blender 5.3.0 integration fixture passed in 9.10 seconds. Its managed main
file path is 273 characters; dependency paths are 317–329 characters. The test
retains a linked library, image and source-relative `//Tone.wav` evaluation
dependency, moves the original source directory out of reach, reimports with
stable native identities/hierarchy/fingerprints, then reopens native data with a
nonexistent Blender executable. This covers managed dependency recovery; it is
not an animation or arbitrary Blender shader equivalence test.

Four real editor workflows passed on the corrected final executable, with
isolated projects/preferences and no software-adapter request. The original 111
project files remained byte-identical after the run.

| Editor workflow | Verified behavior | Process duration |
| --- | --- | --- |
| Renderer/project settings | Finite and continuous path budgets, both path modes, settings save/reopen, denoising persistence, bounded probe/TAA completion and settled viewport reuse | 33.29 s |
| Imported animation | Playback, pause, seeking, clip UI and native reopen without changing authored documents | 1.85 s |
| Imported material variants | Native selection, Undo, save and reopen while retaining source assets | 2.92 s |
| Frame generation | Camera movement, overlapping popup UI, maximize/restore, disable and re-enable; 26 generated dispatches | 2.62 s |

These use `tests/workflows/renderer_authoring.py --hardware` and the three corresponding
scripts under `tools/validation/`. The renderer workflow still defaults to WARP
when its explicit hardware option is omitted. The aggregate editor runner
completed with exit zero in 41.30 seconds.

## Installed development build

The tested development build was installed to
`%LOCALAPPDATA%/Programs/TajemnikTV/TajsEngine`. Verification compared 119
installed files with the build outputs, including the executable, shader assets,
Agility runtime, signed FSR providers, import bridge and staged notices. Every
comparison matched. The existing editor preference file remained unchanged,
and the installed executable completed `--graphics-info` successfully with an
isolated validation profile. Its executable hash is the same one recorded above.

## Corrections made during continuation

- Descriptor publication retains immutable source heaps until every queued copy
  consumer retires. The regression gates a consumer asynchronously to expose
  premature source-slot reuse.
- Composition sky selection observes inherited visibility, document order and
  explicitly zero-intensity suns, without duplicating direct illumination.
- Fallback hemisphere illumination now obeys environment strength. Strength
  zero removes that reflected light while surface emission remains independent.
- Native metric bump mapping is shared across raster, visibility-buffer and ray
  surface evaluation, including signed float height data, UV transforms and the
  smooth-normal curvature term. Ray interpolation now transforms and normalizes
  vertex normals consistently with rasterization under nonuniform scale.
- PBRT diffuse reflection/transmission are preserved independently, material
  displacement maps to physical bump height, and shape alpha packs independent
  coverage with compatible reflectance UVs. Shape displacement remains an
  explicitly unsupported geometry operation.
- Blender managed reimport stages its declared dependency closure under a short
  temporary path, then restores original managed identities in reports. Relative
  evaluation-file paths resolve in their original owner, including linked
  libraries. Native documents retain no temporary source locations.
- KTX2 text metadata removes the Basis decoder's extra terminator as well as an
  optional source string terminator. This corrects two valid Khronos BasisU
  variants rejected during GPU upload. Unit cases verify actual horizontal and
  vertical pixel flips, channel swizzles and rejection of malformed/interior or
  excess NUL data, for both UASTC fixture encodings.
- Material roughness tests account for the shared FP16 surface product using
  independently computed adjacent representable values. The nested-medium test
  uses a statistically bounded many-sample Beer-law comparison because four
  dielectric boundaries invoke stochastic path termination. These are test
  oracle corrections; production precision and transport were not relaxed.

## Remaining qualification and implementation gaps

The complete WARP renderer suite is **not** qualified. An initial run encountered
30-second fence timeouts and a material test timeout; a diagnostic first-use
path shader also exceeded its bounded wait. Hardware cases are measured
separately and do not turn those failures into software-renderer passes.

Rendered glTF smoke checks establish draw/readback completion and finite output,
not reference-image agreement for every extension, animation or material variant.
Points and lines have native raster support; full-ray requests report the
documented raster-primary fallback because those primitives have no authored
physical ray thickness.

PBRT conversion is not PBRT renderer equivalence. Participating media, hair,
subsurface/measured/mix materials and dielectric interfaces with relative IOR
below one still require native representations. Blender import evaluates the
current frame and diagnoses unsupported shader/evaluation constructs; it does
not yet export an entire animated Blender scene.

The visibility implementation has whole-instance culling and a material resolve,
with ordinary lighting replay; it is not a meshlet/virtual-geometry renderer.
Terrain is an editable bounded heightfield, without streamed clipmaps or layer
painting. Sky uses RGB single scattering, without multiple scattering or clouds.
These ports do not establish complete Synapse feature parity or a universally
fully featured engine.

## Local evidence

Logs and raw machine-readable reports are retained under
`.codex/temp/continuation-20261208/` in the development checkout. Relevant roots
include `build-final.log`, `build-ktx-final.log`, `format-final.log`,
`cpu-ktx-final.log`, `cpu-renderer-ktx-final.log`, `hardware-validation/`, `hardware-validation-final/`,
`gltf-recovered/`, `gltf-render-hardware/`, `pbrt-final/` and `blend-final-b/`.
They include executable hashes,
commands, source revision and per-case output instead of relying on an earlier
session's success claims.
`editor-final-results.json` and `install-verification.json` retain the editor
workflow and installed-file evidence.
