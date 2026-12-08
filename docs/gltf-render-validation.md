# glTF hardware render smoke checks

`tools/validation/gltf_render_samples.py` consumes a `gltf_samples.py` inventory
or round-trip report. It verifies the corpus commit and clean Git state, checks
source hashes, and renders the selected source variants on a hardware adapter.
It also accepts the checked-in compact inventory when `--corpus` is provided.
The default pin is `e124e8d8d7330a5372bc2b4d00d39a4a9d7997ea`.

Build the native probe with the normal development assets:

```powershell
cmake --build cmake-build-clang-development --target tajs_gltf_render_probe
python tools/validation/gltf_render_samples.py `
  --inventory C:/Validation/gltf-roundtrip/report.json `
  --output C:/Validation/gltf-render-hardware `
  --probe-exe cmake-build-clang-development/tests/tajs_gltf_render_probe.exe `
  --exe cmake-build-clang-development/TajsEngine.exe `
  --assets cmake-build-clang-development/assets `
  --size 128x96 --mode lighting --timeout 180 --startup-timeout 180
```

The inventory supplies the source corpus path. Override it with `--corpus` when
the same clean revision is stored elsewhere. Output must be outside the source
corpus. `--model` and `--variant` accept case-sensitive globs and may repeat;
`--limit` selects a bounded pilot. With no selection filters every inventoried
source document is included, including binary, embedded and compressed variants.

## What runs

The native `gltf_render_probe` uses the same `capture::open_source_model` import
and automatic model-framing path as the editor's offscreen CLI. It creates one
hardware Device and Renderer for a batch, then replaces each source publication
without changing the source or saving a project. Readback completes each capture;
the probe clears the world, waits for retirement and prunes expired resources
before loading the next source. Pipelines remain resident across the batch.
The probe checks DXGI's software-adapter flag rather than inferring hardware
execution from a command-line option.

`--mode lighting` renders one composited lighting frame with hard shadows and
ambient occlusion disabled, at the default imported pose. It has no path sample
count. `--mode path` requests one independent path sample and one bounce. Both
write a display PNG, scene-linear RGB PFM, the engine's ordinary capture report,
and a separate smoke result. The manifest records the exact settings. The
optional `--exe` records the corresponding editor executable and an equivalent
editor CLI command; the executed command is explicitly the native batch probe.

Each sample records these conclusions separately:

| Evidence | Meaning |
| --- | --- |
| Render completion | The native import, upload, draw and readback returned successfully. |
| Artifact integrity | The PNG has matching dimensions, valid chunk CRCs and complete decompressed scanlines; the PFM has the expected complete RGB payload. |
| Finite linear pixels | Every exported RGB float is finite. Minimum, maximum, mean, negative and nonzero component counts are retained. A black or negative-channel image is not silently promoted to a visual pass. |
| Provider choices | Requested and effective providers and every fallback reason are copied from the engine capture report. |
| Visual fidelity | `not_run`: no reference-image comparison or human appearance review is implied. |
| Semantic fidelity | `not_run`: default-pose completion does not verify all animation times, material variants, texture semantics or extension behavior. Inventory obligations remain attached. |

Point and line source features remain visible in every relevant inventory row.
Their zero-area ray limitation is identified separately from observed provider
fallbacks. A path run reports `non_triangle_raster_primary` when the engine uses
its documented raster-primary fallback; this is not an independent full-ray
qualification. A raster lighting run does not claim to have exercised that
fallback.

## Recovery and provenance

Append `--resume` to continue an interrupted output directory. A completed sample
is reused only when its source, configuration, executable, staged DXIL/runtime
hashes and saved artifact hashes still match. A changed build produces new
attempts; old images and reports remain intact. Failed or timed-out samples
remain visible and retry only with `--retry-failed`. Samples that never ran can
resume normally. A pilot can be expanded by removing its selection filters on a
later resume.

Each attempt records the exact executed command, manifest hash, probe executable
hash, source hash, backend facts and isolated log paths. The aggregate report
also records shader and runtime-library hashes, the matching editor binary when
supplied, selected model/variant counts, and corpus preservation checks after the
run. JSON checkpoints are replaced atomically. Derived data and application
preferences are redirected under the output directory.

The driver has separate startup and per-sample timeouts. A hung process is killed
and waited for; completed results remain available. Import failures can continue
with an empty renderer, while upload/draw/readback failures end the native batch
and force a fresh process for the remaining sources. `--max-restarts` bounds this
recovery. Any sources left unrun after that bound stay unrun in the report.
Interrupting the driver also stops its active probe process. Run the hardware
lane separately from other GPU tests to keep failures and timings attributable.

## Recorded continuation coverage — 8 December 2026

The recovered CPU validation report covers **345 source documents from 153
models** at the pin above. Its counts were recomputed from the individual
records, including the nested native runtime results. A separate hardware
report now covers every one of those source documents on the corrected renderer
build. The two reports retain separate executable hashes and acceptance scopes.

| Check | Recorded result | Scope |
| --- | --- | --- |
| Corpus inventory | 345 documents, zero inventory errors | Clean, pinned source tree; all selected source variants included. |
| Native import | 345 passed | Each source imported into an isolated native project. |
| Native round trip | 345 passed | Imported Composition placement, saved Level and native reopen completed. |
| CPU runtime probe | 345 passed | Native asset reopen, finite geometry/material/light values, valid indices and finite animated camera projections. |
| Source feature retention | 345 passed, zero count mismatches | Camera, light, environment, animation, skin, channel, material-variant mapping, IBL mip/SH, morph and skinned-primitive counts. |
| Authored graph preservation | 345 passed | CPU evaluation left the serialized authored graph unchanged. |
| Hardware render smoke | 345 passed on the final generation | Actual hardware import/upload/draw/readback, valid display and linear artifacts, and finite RGB at 128 × 96. |
| Visual and semantic fidelity | Not run | No corpus-wide image-reference or extension-semantics qualification is claimed. |

The CPU run contains 485 sampled animation poses and 66 material-variant
evaluations. Animation clips were sampled at five normalized times: 0, 0.25,
0.5, 0.75 and 1. Repeated paused evaluations also checked geometry reuse. These
checks establish finite and repeatable execution at those times; they do not
compare the resulting poses or material appearances against independent
reference values.

Coverage includes 73 source documents with animation, 26 with skins, 10 with
morph targets, 38 with camera instances, 30 with light instances, one with an
image-based environment, and 22 with material-variant definitions. These are
document counts across variants, not counts of distinct models. All 15
inventoried source-variant directory names are represented, including GLB,
embedded buffers, Draco, meshopt, quantized geometry, BasisU/KTX2 and WebP.

The recorded CPU run predates the final renderer build, so its results remain
attached to these exact artifact hashes:

| Artifact | SHA-256 |
| --- | --- |
| `gltf-recovered/report.json` | `0cb1e922c6c16a59a6221028673e646004b2c5d74331122daf9fca60a0bf90b3` |
| `TajsEngine.exe` used by that run | `2786ce0087df1139d8ea8bc31925a01f79b4c29cf09a55f728ad55a88f5c2c57` |
| `tajs_gltf_runtime_probe.exe` used by that run | `038b203f771f75cff6034d8ff40c0391a8712e71f1e57b4f18eb73a22176ff44` |

The CPU report was created at `2026-12-08T09:28:14.039152+00:00` and is retained
in the continuation evidence directory. The hardware report below records its
own probe/editor, shader and runtime-library hashes.

### Final hardware result

The final hardware report completed at `2026-12-08T10:34:52.117545+00:00`
(11:34 CET). All **345 documents from 153 models** completed import, GPU upload,
draw and readback on the current generation. Every display PNG and linear PFM
passed its integrity checks. All **12,718,080 exported RGB components** were
finite, with zero nonfinite components. No provider fallback was reported, and
the pinned source corpus remained clean and unchanged.

This run captured one hard-shadow lighting frame per document at 128 × 96,
with ambient occlusion disabled, automatic source-model framing and the default
imported pose. GPU validation was disabled for this corpus smoke run. The
separate renderer regression gates cover their own validation settings. This
corpus result does not qualify every path-transport configuration, animation
time, material variant or rendered extension semantic.

DXGI verified a hardware adapter for all 345 captures. Recorded capabilities
were vendor ID `0x1002`, device ID `0x731f`, shader model 6.8, resource binding
tier 3 and direct heap indexing. GPU descriptor copy was unavailable on this
adapter. The runtime identity includes all 98 staged DXIL files and the staged
runtime libraries. Three source documents contain point/line primitives:
`MeshPrimitiveModes` in its ordinary and embedded variants, and
`PrimitiveModeNormalsTest`. They rendered through the lighting configuration;
this does not exercise or qualify their raster-primary path-tracing fallback.

| Final artifact | SHA-256 |
| --- | --- |
| `gltf-render-hardware/report.json` | `e6f63a753db266560b20bce3234627642f0a1cb1ab649ae592f2d128df5213d5` |
| `tajs_gltf_render_probe.exe` | `6e2d46700ed83e0e05a17cd4993415072f04ef17e9825b17167b920102e1e4da` |
| Corresponding `TajsEngine.exe` | `549efd1285aa153e7c0128249cafab1f85afd0a71aed4f81914ace22d6b68664` |
| Combined runtime/configuration fingerprint | `e9ba68eb1e2e3d4e0cd42734e0a466398dc433a38ac3f7c15c99bcf368edfd2b` |

Two corrected KTX2 variants were captured in a bounded pilot; the other 343
were captured in the following shared-renderer batch. Both batches exited zero,
without timeout, and use the exact same runtime fingerprint. Resume validated
the pilot's saved artifact hashes. The previous generation's successful
captures were invalidated by the changed runtime hash and were all rendered
again. Native batch durations were 2.082 seconds for the two-source pilot and
138.101 seconds for the remaining 343 sources; these are run records, not a
controlled performance benchmark.

A 24-image contact sheet and its hash-indexed selection manifest are retained
beside the report. It displays the actual PNGs at an exact 2× nearest-neighbor
scale, including both corrected KTX2 lamps and point/line geometry. It is an
internal appearance check only. The report continues to record visual and
semantic fidelity as `not_run`; no reference-image agreement is inferred from
the contact sheet.

### Failure history and correction

The first complete hardware attempt passed 343 of 345 documents. The
`glTF-KTX-BasisU` variants of `AnisotropyBarnLamp` and `StainedGlassLamp` failed
during texture upload with an invalid-orientation error. Their source metadata
was valid two-dimensional `KTXorientation = rd` with one file terminator. The
pinned Basis transcoder appended its own terminator; our adapter removed only
one and then interpreted the remaining terminator as an extra orientation
character.

The correction removes the transcoder's sentinel and the optional source
terminator separately, while preserving strict rejection of embedded or
trailing junk. Pixel regressions check all four horizontal/vertical orientations
and channel swizzles, both with and without source terminators. The source
assets were not changed. Both failed variants then passed the hardware pilot,
followed by the full current-generation qualification above.

The original aggregate remains as `report-before-ktx-fix.json`, SHA-256
`53d3722ca813ed496746148c74d7bff94b5677df05d20119e471a83b5fbc4295`.
The final aggregate also retains the old run summaries and individual failed
attempts. No failure was replaced with an import-only or visual pass.
