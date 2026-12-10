# Project settings and path transport verification — December 8, 2026

This record covers [issue #183](https://github.com/tajemniktv/TajsEngine/issues/183):
concrete Project Settings, the per-view raw Reference override, descriptor binding
selection, and the investigated path-transport slowdown. It records the available
evidence for this change; earlier validation records do not qualify this source tree.

The native development build, focused Cornell comparison, eight hardware renderer
checks, live editor workflows, native storage test, selected CPU repeat and focused
static checks passed. This qualifies the documented scope on the recorded device;
it is not an exhaustive engine, hardware or asset-corpus qualification.

## Change and environment

Project Settings now stores one concrete set of rendering choices, with typed
method selectors and per-field reset to shipped defaults. Schema-one projects
resolve their previous defaults and selected profile once; schema-two saves store
every concrete value. Opening a legacy project does not rewrite it. Reference is
a temporary view choice that preserves normal settings, shares the finite path
budget and bypasses denoising, TAA, FSR and frame generation. Bounded descriptors
select the actual bounded renderer implementation. See
[Project render settings](../reference/project-render-settings.md) for the complete contract.

The path change adds a separately compiled opaque-vacuum shader alongside the
general optical/participating-media variant. Eligible scenes select the specialized
variant; the general variant remains available for scenes requiring its transport.
The comparison below verifies the selected variant and the resulting raw image for
the Cornell fixture. It does not establish equal performance across scene types.

| Item | Recorded configuration |
| --- | --- |
| Authoritative source base | `4c4f11e64e0a7b98829f6f3fe9fd30ec9298ecb3` |
| Build | Windows `development`, assertions enabled, FSR enabled |
| Native compiler | clang 22.1.3 |
| Shader tools | Slang 2026.23.1; DXC 1.10.2611 |
| D3D12 runtime | Agility SDK 722 |
| Adapter | AMD Radeon RX 5700 XT |
| Driver | `32.0.21045.29003` |
| Native artifact directory | `E:\dev\TajsEngine\.codex\temp\settings-pt-20261208` |

The comparison summary is `cornell-specialized-summary.json` in that artifact
directory. It retains the five cases, three interleaved trials per case, complete
timings and all 15 raw-image pairs.

## Reproduction inputs and commands

`runtime-baseline.json` records the archived runtimes and hashes every extracted
fixture file. The before runtime is retained in `runtime-before`; the older runtime
remains in the preceding expansion's `installed-previous` directory. Build and
shader hashes above identify which artifacts were compared. Commands, output
reports, logs and raw PFM files remain beside the summary.

The build uses an isolated archived Lab fixture through the existing test-root
setting, rather than changing authored project content:

```text
cmake --preset development -Dtajs_lab_directory=E:/dev/TajsEngine/.codex/temp/settings-pt-20261208/baseline-source/projects/Lab
cmake --build --preset development -- -j8
```

For each runtime, the large Reference case uses a fresh output directory and:

```text
TajsEngine.exe --open <fixture>/Content/Levels/Cornell.tlevel --size 640x480 --capture-dir <new-output> --capture-report <new-output>/report.json --timings --linear --path-samples 4 --path-bounces 3
```

The ordinary-lighting cases use a separate copy of the same fixture whose schema-one
project defaults request `path_transport=true`, `reference_samples=4` and
`reference_bounces=3`. Their command replaces the two `--path-*` arguments with
`--output lighting --technique hard`; `--path-samples` would select Reference instead.
Runs alternate before/candidate three times per case. Read the final capture's
`stages.reference.milliseconds`, verify its sample/bounce counts and camera, and
compare the bytes of its `artifacts.linear` file. `benchmark_specialized.py` and
`summarize_specialized.py` in the artifact directory retain the executed loop.

The committed editor workflows accept the same built executable and fresh output
directories:

```text
python tools/validation/project_settings_editor.py --exe <build>/TajsEngine.exe --output <new-output> --hardware --timeout 300
python tests/workflows/renderer_authoring.py <build>/TajsEngine.exe --hardware --artifacts <new-output>
python tools/validation/frame_generation_editor.py --exe <build>/TajsEngine.exe --project <fixture>/Lab.tproject --level <fixture>/Content/Levels/Cornell.tlevel --output <new-output> --timeout 300
ctest --test-dir cmake-build-clang-development -R ^assets.native_storage$ --output-on-failure --timeout 300
```

## Recorded gates

| Gate | Result | Scope and limits |
| --- | --- | --- |
| Native build 3, including compiled specialization | **PASS**, 122.602 s | Build duration; not a rendering benchmark |
| Build 2 non-GPU suite | **PASS**, 43 of 43 tests | Earlier candidate's CPU/asset/model coverage; followed by the final selected CPU repeat |
| Cornell specialized-path comparison | **PASS**, 15 of 15 paired raw PFM hashes identical | Five matched cases, three interleaved trials each; captures report `opaque_vacuum` |
| Focused PBRT transport hardware gate | **PASS**, 59.188 s | `--hardware --debug-layer`; optical/media transport, clipped boundaries, opaque light connections, alpha shadows and camera history |
| Final selected CPU repeat | **PASS**, 5 of 5, 0.58 s | Settings, frame plan, project authoring session, scene units and document view state; `cpu-final-2.log` |
| Formatting | **PASS**, 45 C/C++ files | Pinned clang-format 22.1.3; `check-format.log` |
| Focused static analysis | **PASS**, 8 translation units, zero errors | Pinned clang-tidy 22.1.3; advisory findings remain, with no automatic semantic fixes; `tidy/summary.json` |
| Reference path | **PASS**, hardware/default validation, 53.945 s | Raw accumulation, finite/continuous budgets, authored materials, volumes and primary projection |
| Path reconstruction | **PASS**, hardware/API layer, 64.684 s | Exact finite batches, raw-history preservation, normal denoising and unfiltered Reference |
| Textured scene | **PASS**, hardware/default validation, 114.115 s | Automatic/Bounded texture and raw-path parity, policy-mismatch rejection, 260 views and sampling beyond slot 255 on Automatic |
| Primary modes | **PASS**, hardware/API layer, 52.166 s | Material/identity, primary-route and path history contracts |
| Camera projection | **PASS**, hardware/API layer, 52.681 s | Finite/infinite/orthographic and reflected cameras, seven primary routes, coverage, tangent normals and sky |
| Scattering transport | **PASS**, hardware/default validation, 71.151 s | Thin scattering, retroreflection, volume energy, colored scattering and nested media |
| Material extensions | **PASS**, hardware/API layer, 51.742 s | Iridescence, native specular/glossiness, anisotropic GGX and authored tangent provider parity |
| Project Settings editor workflow | **PASS**, hardware, 57.678 s | Left reset bounds, default-icon absence, Undo/Redo, enum and effect retention, live Automatic/Bounded/Automatic/Bounded switches, save/reopen and three Reference cycles |
| Renderer authoring editor workflow | **PASS**, hardware, 6.481 s | Finite/continuous path controls, both outputs, retained display choices, settled viewport reuse and probe/TAA refinement |
| Frame-generation editor workflow | **PASS**, hardware, 2.679 s | 26 generated dispatches with camera motion, popup, resize, disable and re-enable; no frame-quality or latency claim |
| Native-storage CLI workflow | **PASS**, WARP captures, 79.31 s | Concrete settings listing/reset/persistence alongside the existing managed-native-storage checks |

The hardware gate's 59.188 seconds includes cold process setup and test execution.
It is not a per-frame performance measurement. `--debug-layer` requires API
validation; it does not enable GPU-based shader instrumentation. No full GPU-based
validation result is established by that run.

The eight renderer commands and exact binary hashes are in
`gpu-specialized/report.json`. Editor/native-storage commands and outcomes are in
`ui-validation.json`. The settings workflow's three sessions retain UI event traces
and their hashes under `ui-project-settings/`. Repeated Reference switching and
reopening left both the saved `.tproject` and `.tlevel` hashes unchanged. The reset,
label and value bounds were disjoint, with the reset control on the left.

Static diagnostics are advisory: 123 unique locations/messages were reported,
including repeated shared-header findings. Focused review found no new defect in
the schema callback initialization, retained menu captures, async preview exception
transport or guarded thumbnail optional access. This is not a warning-free claim.

### Binary identity

These SHA-256 values distinguish the measured binaries from nearby builds:

```text
Build 3 editor executable:
ecde0aa7c7a137c4726858eacb1bdbb5093565b1ceaee2572c7c668222bd2f26

Build 3 opaque-bindless DXIL:
983272ecdaf3c25f6e9c761483ce4dbfa2871695d31df2c3d5cedb532a628b07

Archived installed b957 baseline executable:
a486011566b66a7bf210933573ccc2bdad4274215aea4816ca524ad51b2458f7

Older 35c runtime executable:
549efd1285aa153e7c0128249cafab1f85afd0a71aed4f81914ace22d6b68664
```

## Matched Cornell measurements

The fixture comes from `git archive b957b2435baef0e33bf50ccc861220d56104da87 projects/Lab`,
extracted outside the live project directory. The user's removed Lab project was not
restored. Its camera is position `(0, 1.35, -5.9)`,
45-degree field of view, near plane `0.05` and far plane `15`. Small captures are
160 × 120; large captures are 640 × 480. Every case accumulates **four total
samples, one sample per frame**. Bounce limits are part of each case below.

The measured quantity is the **GPU path-stage duration on the fourth frame**.
It is neither the complete frame time, process wall time nor the sum of all four
accumulation frames. Values are medians from three interleaved trials. The before
column uses the archived installed b957 executable identified above; the after
column uses build 3's compiled opaque-vacuum specialization.

| Case | Output and budget | Before, ms | Specialized, ms |
| --- | --- | ---: | ---: |
| `ref160b1` | Reference, 160 × 120, 1 bounce | 3.56984 | 1.55348 |
| `ref160b3` | Reference, 160 × 120, 3 bounces | 11.31078 | 2.55712 |
| `ref640b3` | Reference, 640 × 480, 3 bounces | 212.44061 | 44.99042 |
| `normalpath160b3` | Ordinary Path lighting, 160 × 120, 3 bounces | 10.20599 | 3.24936 |
| `lighting640b3` | Ordinary Path lighting, 640 × 480, 3 bounces | 161.92236 | 29.41151 |

For the two large cases, the measured path stage is **4.7219× faster for Reference**
and **5.5054× faster for ordinary Path lighting**. All 15 paired raw PFM hashes are
identical, and capture reports confirm selection of `opaque_vacuum`. This establishes
an improvement for these measured cases without changing their captured raw output.
It does not establish a whole-frame speedup of the same size, or general equivalence
for every material, medium and geometry combination.

## Regression isolation and the unsuccessful runtime-only branch

An earlier comparison used the older 35c runtime with the matched fixture. Its
640 × 480, three-bounce path-stage timings were 79.46514 ms for Reference and
61.2627 ms for ordinary Path lighting. The matched pre-fix current measurements
were 213.67915 ms and 162.61816 ms respectively: approximately **2.69×** and
**2.65×** slower. A 50× regression was not reproduced by this comparison.

Adding a runtime-only branch in build 2 did not recover the slowdown:

| Case | Control, ms | Runtime-only branch, ms |
| --- | ---: | ---: |
| Reference, 640 × 480, 3 bounces | 212.80686 | 225.89923 |
| Ordinary Path lighting, 640 × 480, 3 bounces | 161.4484 | 182.32439 |

The separately compiled specialization produced the improvement recorded above.
These measurements distinguish the successful change from the runtime-only
attempt. They do **not** prove whether register allocation, spills, occupancy,
instruction scheduling or another compiler/hardware effect accounts for the
difference. That explanation requires shader analysis and/or hardware profiling.
The general optical/media variant remains part of the implementation; the focused
hardware gate checks relevant transport behavior separately from the opaque timing
fixture.

## Cold start and profiling limits

The first process using the compiled specialization took **28.174 seconds**. Later
160 × 120 capture processes took approximately **0.46 seconds**. These are process
durations and include work outside the GPU path stage. The cold-start difference
has not been attributed to a particular CPU operation because the necessary CPU
scopes were not recorded. It must not be merged into the steady capture timings
or described as a measured shader-execution cost.

The material-extension fixture's existing CPU progress messages provide a separate,
coarse attribution: renderer construction begins at 0.207 s and resize begins at
51.401 s. Thus 51.194 s of that API-validation test is inside renderer construction.
The log does not divide that interval into individual pipeline creation, allocation
or other constructor work. It is not the same run as the 28.174 s capture process.

The engine has a per-pass GPU timestamp foundation. The profiling audit also found
that queued editor presentation can combine a completed timing sample with the
latest frame plan, which may describe a different queued frame. Synchronous
captures wait for completion and pair the measured result correctly; that is the
path used for the Cornell comparison. The editor attribution issue must be
considered before treating a displayed timing and provider label as one capture.

This change does not establish a full profiler. CPU phase attribution, external
hardware-counter/ISA analysis and exact queued-frame metadata pairing remain
separate diagnostic work. Build success, CPU tests, API validation, GPU-based
validation, raw-image comparisons, visual review and performance measurements
remain distinct forms of evidence.
