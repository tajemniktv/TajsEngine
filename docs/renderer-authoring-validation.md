# Engine/editor verification — December 8, 2026

This is the earlier authoring-port milestone, before the recovered expansion and
its subsequent fixes. Its successful runs do not qualify the later source tree.
See [the expansion validation record](engine-expansion-validation.md) for the
continuation's build, corpus, hardware and editor results, including unresolved
WARP qualification.

This record covers the authoring, primitives, materials, model imports, and
standalone TajsRenderer behavior port in this change. The implementation boundaries
are described in [renderer-port.md](renderer-port.md),
[asset-authoring.md](asset-authoring.md), and [toolchain.md](toolchain.md).

The native build used the `development` preset, clang-cl/LLD 22.1.3, CMake 4.4.2,
Agility SDK 1.722.1-preview (SDK 722), Slang 2026.23.1, and DXC 1.10.2611. Shader
outputs target SM 6.8. The integration suite used WARP on the Windows development
machine; subsequent hardware validation used its Radeon RX 5700 XT. Neither
instrumented validation times nor WARP execution times are performance benchmarks.

## Completed integration run

With `TAJS_INTERACTIVE_EDITOR_TESTS=ON`, the final source passed **57 of 57 selected
CTest cases in 400.58 seconds**, including the expanded material, refraction,
shadow-control, and primary-mode regressions. The selection contains 50
noninteractive cases and seven interactive editor workflows.
`renderer.warp_capture`, which expands the all-output WARP capture matrix, was
excluded; full-scene evidence uses the bounded Radeon matrix below. An earlier
integration run also passed all 57 cases before the final visual corrections.

The seven editor workflows run isolated projects and preference directories with
`--warp`:

| Workflow | Verified behavior |
| --- | --- |
| `editor.material_pending_save` | Pending material edits, document ownership, saving, and reopening |
| `editor.composition_authoring` | Editing reusable source hierarchies and linked instances |
| `editor.hierarchy_creation` | Entity creation and hierarchy actions |
| `editor.entity_authoring` | Component and entity authoring through editor actions |
| `editor.primitive_authoring` | New primitives, parent placement, Undo/Redo, shared default material, one-placement material instances, asset renaming, and save/reopen |
| `editor.renderer_authoring` | Exact finite path limits, continuous accumulation and stopping, both path modes, saved settings, probe/TAA completion, and settled viewport reuse |
| `editor.model_import_workflow` | Missing-image dialog and Cancel, strict non-image failures, recovery and Save All, reopened Reimport, explicit texture repair with Undo/Redo, linked placement, and TGA/DDS file drops |

The renderer workflow compares scene-frame counts, sample counts, and viewport
bounds while opening/closing Output, choosing the current output, and changing
selection. It waits for actual sample or refinement progress instead of assuming
a fixed WARP frame duration. A separate diagnostic reached five samples in three
scene frames, then retained those counts through subsequent UI presentations.

The noninteractive suite includes the four primary/transport combinations,
64-bit surface identity, motion, alpha coverage and ordered layers, matched-IOR
transmission, raw-preserving path denoising, light-tree traversal, cascaded
directional shadows, bounded probe updates, and warm-versus-fresh lighting
comparisons. Asset cases cover strict and recovery import, native transactions,
material inheritance/replace/clear, slot identity through source reordering,
relinking, and offline native persistence.

The native workflow caught and corrected a Windows locator defect: serialized
forward-slash paths and equivalent native backslash paths could be mistaken for
different import sources after reopening. The shared path comparator now
normalizes separators before ordinal case-insensitive comparison. Regression
coverage includes drive and UNC spelling, consistent ordering, duplicate
transaction destinations, stable reopened imports, and rejection of genuinely
different locators until explicit Relink.

## Hardware validation

Before the visual corrections, all five targeted renderer executables passed on
the Radeon with `--hardware --validate`: `primary_modes`, `view_layers`, `path_reconstruction`,
`light_visibility`, and `probe_lighting`. This mode requires the D3D12 debug layer,
enables GPU-based shader validation, and treats reported warnings and errors as
failures. No debug-message filters were added. The sequential run completed in
573.93 seconds, including instrumented shader setup and test execution.

The checks cover shared primary products and mode changes; ordered alpha and
transmission layers; finite path accumulation and display filtering; many-light
traversal and warm/fresh shadow consistency; and incremental/fresh probe lighting.
This establishes those cases on the target adapter; it is not a hardware-wide
compatibility or performance claim.

An earlier explicit WARP validation attempt exposed absent optimized-clear
metadata on three new primary targets. Their resource creation now supplies
format-matched zero clear values. The corrected full GPU-validation WARP rerun
exceeded its 300-second budget and was terminated; it is not counted as a pass.
The five successful hardware runs used the corrected targets.

The six renderer tests named in [renderer-port.md](renderer-port.md) also expose
`--debug-layer` for required API validation without GPU shader instrumentation.
This is a distinct diagnostic mode; `--validate` retains full validation and wins
if both flags are supplied. After rebuilding this diagnostic addition, all six
passed on the Radeon, and `primary_modes` also passed on WARP. The five renderer
cases took 0.62–1.28 seconds each with hardware API-only validation; the resource
lifetime case took 17.29 seconds and WARP primary modes took 28.13 seconds. These
are process durations for different test workloads, not frame-time benchmarks.

After the final shader and depth changes, all six API-validation executables
passed again on hardware, together with the existing local-lighting,
motion/surface, and reconstruction cases. The new regressions verify partial
closed-glass coverage, unlit and constant-metal classification, and the selected
sun's shadow control across hard, filtered, soft, and ray visibility with both
primary modes. The full CTest run above also exercises the updated cases on WARP.

The final `view_layers` and `light_visibility` executables also passed full
hardware GPU-based validation after all corrections, in 94.16 and 245.56 seconds
respectively. These are instrumented process durations. The final pass added no
debug-message filters and reported no validation warning or error.

## Actual reference assets and native authoring

Both cases used original files under `.codex/references/assets` and wrote isolated
test projects under `.codex/temp/renderer-real-imports-01`.

| Reference | Native imported group | Result |
| --- | --- | --- |
| SpeedTree White Oak / `White_Oak_LowPoly.fbx` | One Composition, one mesh, two material sections, two materials, eight source/derived textures | Strict managed import succeeded with its DDS dependencies |
| Orbitrator / `Orbitrator_NoRig.fbx` | One Composition, two meshes, three material sections, three materials, zero textures | Strict import failed atomically on its broken texture connection; explicit missing-texture recovery succeeded |

For each model, the native CLI placed two linked instances, moved one, saved a
shared material edit, reimported with stable IDs and the edit preserved, and
reopened the Level with the fixture's managed source directory temporarily
unavailable. Original reference files were not renamed or modified. The importer
left Orbitrator's unconnected PNG files unassigned; it did not invent FBX links.

A subsequent isolated Orbitrator fixture explicitly authored the three material
sets whose PNG prefixes exactly match `Materia`, `Material.004`, and
`Material.002`. Nine native textures provide base color, DirectX normals, and
packed ORM data (R = occlusion, G = roughness, B = metallic). Material factors,
texture bindings, a new single placement, and a framed camera were saved through
the native CLI. The 1400 × 1000 hardware capture was visually reviewed with the
textured character present. This is documented manual authoring, not recovered
source linkage; the mapping manifest preserves source hashes and channel choices.
The original project and PNGs remained unchanged. The named emissive map was left
unassigned because the source did not supply its physical emission intensity.

That workflow exposed and closed a CLI gap: texture import was available but
texture assignment was not. `--set-material-texture`, `--clear-material-texture`,
and `--reset-material-texture` now use the existing ordered asset transaction.
The expanded `assets.native_storage` case passed, checking saved bindings,
Material Instance clear/inherit behavior, mixed command order, and no partial
writes for invalid references, kinds, properties, or later scalar failures.

## Radeon captures and visual review

The bounded review matrix produces 16 PNGs and 16 scene-linear PFMs:

| Capture | Resolution and budget |
| --- | --- |
| Eight Lab levels, filtered Lighting | 640 × 360 |
| Cornell, all four primary/transport combinations | 384 × 216; path Lighting uses 16 spp / 3 bounces |
| Cornell independent Path Reference | 640 × 360; 32 spp / 3 bounces |
| TransmissionLab independent Path Reference | 480 × 270; 32 spp / 8 bounces |
| Strict raw White Oak FBX, filtered Lighting | 640 × 640 |
| Strict raw White Oak FBX, independent Path Reference | 384 × 384; 16 spp / 3 bounces |

The orchestrator checks successful reports, requested/effective providers with no
fallback, exact sample budgets, artifact dimensions, and complete finite,
nonnegative PFM data. Source projects and reference sidecars are hashed before
and after. Only an isolated Lab copy receives comparison-setting edits.

The first matrix completed successfully in 24.23 seconds, but visual inspection
found two defects that its numeric checks could not detect. Closed refractive
meshes let their far faces overwrite entrance-face transmission. Local shadow
filters compared sloped receivers against a constant depth across neighboring
taps, causing false self-shadow stripes. The corrected renderer retains the
nearest full-coverage refractive boundary and uses analytic receiver-plane depth
correction for point/spot hard and filtered shadows. Raster geometric normals now
represent triangle planes, while smooth and mapped material shading retains the
interpolated vertex normals.

The new shadow test failed on the prior shader and passed after correction. The
expanded closed-glass test passed on Radeon and WARP, including triangle-order
reversal, partial coverage, absorption, thin sheets, picking, and ordinary alpha
layers. A per-section depth prepass prevents both boundaries of a partially
covered refractor from accumulating as independent coverage. Retained transmission
settings no longer alter unlit or provably constant full-metal classification;
software primary and raster primary agree. Follow-up
hardware checks also passed for primary modes, path reconstruction, probes,
resource lifetimes, local lighting, motion/surface products, and reconstruction.
The second and final third 16-image matrices passed. The inspected final Cornell,
MaterialStudio, and TransmissionLab images show the reported broad stripes and
black-panel defect removed. These images do not establish that every shadow edge
or screen-space approximation is artifact-free.

White Oak is visibly textured with leaf coverage in both captures. Its raw FBX
materials retain imported blending and cutoff zero; no foliage-mask threshold was
inferred. The old `Test.tlevel` has no authored camera and its objects lie behind
the fallback view, so its original-view capture contains background only. The
other Lab captures preserve their authored cameras. Low-sample path images remain
noisy and are not claimed as converged references. Process durations and report
GPU timings (final frame only) are different measurements.

## Build, packaging, and analysis

- Pinned formatting and format checks passed for 99 touched first-party C++
  files. Vendored ufbx files were excluded and retain their recorded upstream
  hashes.
- Focused clang-tidy completed nine translation units with zero errors. Advisory
  diagnostics were reviewed in context; no blanket semantic fixes were applied.
- OBJ, the first-party FBX adapter, TGA, and DDS fixture suites passed portable
  ASan/UBSan checks. That harness uses test-only DirectX POD declarations and a
  PNG adapter; the unchanged ufbx object was not sanitizer-instrumented. The
  Windows suite separately exercises the native codec and project stack.
- Final installation staged the executable, matching app-local D3D12 core, and
  all **62 runtime asset/notice files**, including both `ViewLayerDepth` variants.
  The executable, core, and runtime assets matched the build staging bytes.
  The installed executable reported SDK 722 / SM 6.8 on both Radeon and WARP,
  created a project, imported the FBX fixture, and rendered the saved textured
  Orbitrator Level at 1400 × 1000 on hardware. The source project stayed unchanged.
  The developer validation DLL is deliberately absent from the installed package.
- All 108 pre-existing files under `projects/` matched their original SHA-256
  values byte for byte, including the user's Transmission Lab and material edits.

The initial native build reported two initializer warnings in untouched
`scene_hierarchy.cpp` and `entity_duplication.cpp` tests. New FBX aggregate
initialization warnings were corrected without changing the vendor source.
The final incremental build and all shader variants completed without warnings;
explicit initialization removed the path shader's guarded-dataflow warnings.

## Reproducing the selected suite

From a Visual Studio x64 developer shell at the repository root:

```powershell
cmake --preset development -DTAJS_INTERACTIVE_EDITOR_TESTS=ON
cmake --build --preset development --parallel 8
ctest --test-dir cmake-build-clang-development --output-on-failure -j 2 -E "^renderer[.]warp_capture$"
```

The optional editor cases are serial and use isolated files. Renderer test
executables select WARP by default; `--hardware` is an explicit opt-in. The small
renderer cases also accept `--validate` for the D3D12 debug layer and GPU-based
validation on the selected backend. The documented six cases additionally accept
`--debug-layer` for API-only validation.

Final local evidence under `.codex/temp/` includes `renderer-complete-tests.log`,
`renderer-final-render-build.log`, `renderer-final-api/results.json`,
`renderer-final-gpu/results.json`, `renderer-captures-03/results.json`, and
`renderer-install-smoke-02/results.json`. Source-import and material-mapping
evidence is retained in `renderer-real-imports-01/results.json` and
`renderer-orbitrator-materials-01/mapping-manifest.json`. Earlier validation phases
remain in `renderer-hardware/` and `renderer-api-validation/`. Individual Python
editor workflows print their isolated artifact directories and retain semantic
JSON traces; CTest also writes `Testing/Temporary/LastTest.log`.

## Verification boundaries

Controlled hardware timing comparisons have not been performed. The machine has
Windows Developer Mode enabled. Startup on an ordinary
non-developer installation, other drivers, and execution on a physical Tier 1
adapter were not established by this run.

This pass supports static FBX and the documented DDS variants. Animation,
skinning, morphs, BC6/BC7 source decoding, and the parked renderer capabilities
listed in [renderer-port.md](renderer-port.md) remain outside its implemented
scope. Ordered refraction retains its documented per-section and opaque-source
limits; the raw path reference remains separately available.
