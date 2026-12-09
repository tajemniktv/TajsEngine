# Diagnostics validation

## Latest qualification

The subsequent **9 December 2026 live GPU/editor qualification** is recorded in
[Live diagnostics validation](diagnostics-live-validation.md). It includes the
native hardware contracts, the 16-run instrumentation-cost study, actual startup
attribution, ADLX observations, completed UI and PIX-marker workflows, RGP capture,
and the explicitly recorded FSR/PresentMon qualification limits.

The rest of this page preserves the **earlier CPU-only checkpoint**. Its deferred
GPU/UI statements describe that original window and are superseded only by the
specific later evidence in the live validation record.

## Historical CPU-only validation status

**The native development build, all eight selected CPU tests and the strict Tracy/native recorder probe passed after the recorder correction.** The probe retained all 600 frame summaries and all 3000 named native event records, with no drops, pending reservations or truncation. CPU contracts, a real Tracy connection and Windows process-dump output have been exercised. GPU/editor runtime qualification remains deferred; this is not a rendering-performance result.

A separate GPU job was active throughout this validation window. No editor launch, GPU rendering test, offscreen image capture, shader-counter run, hardware-counter collection or rendering benchmark was performed. The Tracy capture described below is a CPU-only probe that does not construct a graphics device.

The implementation and operating instructions are in [Diagnostics and profiling](diagnostics.md). The broader qualification matrix is in the [profiling and diagnostics plan](profiling-diagnostics-plan.md).

## Native build and CPU tests

The native Windows build used `cmake-build-clang-development`. The full editor, diagnostic tools and optional Tracy, PIX, ADLX, AGS and GPUPerfAPI integration sources compiled successfully. Compilation establishes that the selected SDK interfaces link in this configuration; it does not establish runtime compatibility or capture correctness on the GPU.

The final selected CTest run passed **8 of 8 tests**:

| Selected test | Recorded result | Scope |
| --- | --- | --- |
| `diagnostics.core` | Passed | Recorder/session contracts, concurrent staging/resize/clear, background collection, fixed stop boundaries, strict decoding, export and comparison qualification. |
| `diagnostics.submission` | Passed | CPU submission-lifecycle contract; no live native queue execution. |
| `diagnostics.timestamps` | Passed | Timestamp interpretation and validity contract; no hardware timestamp query. |
| `diagnostics.platform` | Passed | Native clock, hashing and bulk identity, process metrics, bounded failure-bundle and UTF-8 contracts. |
| `diagnostics.external_tools` | Passed | Python tool/import/runner contracts; no live external GPU capture. |
| `core.log_history` | Passed | Bounded log history and diagnostic integration contract. |
| `scene.project_authoring_session` | Passed | Project mutation, Undo/Redo and persistence, including diagnostics-only edits without render invalidation. |
| `settings.typed_scopes` | Passed | Typed concrete settings, validation, reset, serialization and missing-diagnostics migration. |

The Python suite separately reports **17/17 passing tests** in `tests/diagnostics_tools.py`. Those tests include exact 64-bit QPC preservation, explicit host-lifetime association and unresolved ambiguity, malformed/bounded input handling, bulk-content hashing, bounded subprocess logs and regression-plan contracts. This is the suite invoked by `diagnostics.external_tools`; these are not 17 additional native CTest cases.

Four adapter translation units also compile with Tracy and the vendor SDK definitions/includes removed: the core recorder, PIX marker wrapper, vendor telemetry and GPU counter adapter. This checks their optional-backend source paths; it is not a second full engine build or runtime GPU qualification.

The initial native selection passed 7/8: `diagnostics.core` failed because its fixture required a new root directory. The harness now creates a unique owned child beneath an existing root and preserves previous runs. The corrected core suite also passed twice against the same existing root in the portable GCC 14 C++23 build. The final native run includes this correction; the initial failed log is retained separately.

The broad native clang-tidy pass completed over **244 first-party translation units**, with **zero failed units, zero compiler errors and no missing selected sources**. It reported 5044 advisory warnings, counted per translation unit with repeated shared-header findings. A focused post-correction pass over **10 translation units** also completed with zero failed units/errors/missing sources and 135 advisory warnings. These are not warning-free results.

Material diagnostics findings were reviewed individually. The reported `shared_ptr` control-block leak follows ownership transferred through `std::future` and into the native view; no leak or ownership cycle was identified. The async closure warning follows an allowed allocating MSVC `std::map` move, with exceptions handled by the future/action paths. A separate real worker-launch recovery issue was fixed: the UI sets its busy state only after successful launch. The PIX adapter now uses the SDK's documented scalar string-copy switch to avoid the SDK block-copy reads past label terminators. No vendor source was edited, and marker cost still requires measurement.

## Tracy and native recorder probe

A real **Tracy 0.15** capture and CSV export demonstrated a connected client and visible `Probe.CpuWork` and `Probe.Sleep` zones from `TajsDiagnosticsProbe`. The fixture performs CPU work and intentional sleeps, publishes native frame records and never constructs a graphics device. This establishes the detailed CPU adapter's connection and zone-export path in the tested configuration.

An earlier qualification exposed a separate native-recorder issue: **2 of 600 frame records and 55 event records were lost to collector lock contention**. That artifact remains correctly marked truncated. The recorder was changed to fixed staging queues, a collector independent of UI visibility, and explicit reservation boundaries. The corrected probe enforces complete capture contents rather than merely accepting whatever records survived.

Final native results in `qualification-cpu-3/result.json`:

| Check | Result |
| --- | --- |
| Attempted / accepted / exported frames | **600 / 600 / 600** |
| Named native event records | **3000**: 600 `Probe.CpuWork` scopes and 600 `Probe.Sleep` scopes, each with a pending and completed endpoint, plus 600 unique sequence counters |
| Native session status | `complete=true`, `truncated=false` |
| Event/frame drops, queue overflow, history eviction | **0** |
| Pending final-cut reservations | **0 events / 0 frames**, enforced by the probe |
| Native probe / Tracy collector exit | **0 / 0** |
| Tracy CSV | **258 occurrences of each zone** inside the separate four-second detailed capture window |

The detailed Tracy window is shorter than the approximately six-second intentional-sleep probe. It is therefore expected to cover fewer than 600 zones. Native history and detailed Tracy coverage are different streams. The connection changes during this fixture and are recorded; this is not an eligible static rendering A/B benchmark. Complete native collection establishes functional correctness for this fixture, not zero instrumentation overhead or unlimited sustained throughput.

The portable contracts also exercise 12,288 events and 1,536 frames across concurrent collection/resize and repeated staging reuse, exact overflow accounting, a deliberately paused publication, fixed stop cuts, and background history advancement before any snapshot can drain it.

## Windows process-dump helper

The explicit external helper has been exercised on Windows with a CPU test target:

| Case | Recorded result | What it establishes |
| --- | --- | --- |
| Normal user-mode dump | Exit `0`; `complete=true`; **127032 bytes**; `MDMP` file signature | The helper wrote a completed Windows minidump and its sidecar report for the tested process. |
| Explicit full-memory request with a **1 MiB** limit | Exit `2`; incomplete result | The configured byte limit stops this request and reports failure instead of presenting the bounded partial artifact as a completed full-memory dump. |

These checks do not establish automatic crash capture, a dump from an actual hung editor, or complete full-memory collection. Cancellation and timeout are cooperative DbgHelp callbacks, not a hard wall-clock deadline. No exception context, kernel dump, driver recovery or GPU capture is claimed.

## Supplemental AMD information

The explicit `--diagnostics-ags-info` command succeeded without creating a GPU device and reported:

| AGS-reported field | Value |
| --- | --- |
| Adapter | Radeon RX 5700 XT |
| Compute units / workgroups | 40 / 20 |
| Local memory bytes | 8573157376 |
| AMD software version | `26.11.2` |
| Driver version | `25.10.45.29-261112a-206089C-AMD-Software-Adrenalin-Edition` |

This is supplemental AGS device/driver information from an explicit read-only query. No AGS-created device or AGS extension capability was tested. It does **not** qualify GPUPerfAPI, ADLX sampling, PIX/RGP markers, any architecture-dependent external profiler, or the native rendering device's effective capabilities.

## Evidence locations

The native evidence root for this checkpoint is:

```text
E:\dev\TajsEngine\.codex\temp\diagnostics-20261209\
```

| Evidence | Path relative to that root | Notes |
| --- | --- | --- |
| Native configuration and full build | `configure-suite.log`, `build-suite.log` | Completed development build with the optional SDK integrations. |
| Final CPU/Tracy qualification | `qualification-cpu-3/result.json`, `qualification-cpu-3/probe.tracy`, `qualification-cpu-3/tracy-zones.csv`, `qualification-cpu-3/session/session.json` | Complete native fixture and actual Tracy zone evidence. |
| Earlier recorder-loss evidence | `qualification-cpu-2/result.json` | Retained 598/600 frames; correctly marked truncated. |
| Dump qualification | `qualification-dump-1/result.json` | Normal and bounded full-memory requests. |
| Completed dump and sidecar | `qualification-dump-1/dump/process.dmp`, `qualification-dump-1/dump/dump.json` | Completed 127032-byte dump. |
| Bounded dump sidecar | `qualification-dump-1/bounded-dump/dump.json` | Explicit 1 MiB full-memory cap result. |
| Supplemental AGS output | `ags-info.txt` | Plain-text output from the explicit read-only command. |
| Broad static analysis | `analysis/summary.json` and associated logs | 244 first-party units; zero errors, advisory warnings retained. Predates the final recorder correction. |
| Focused final static analysis | `analysis-final/summary.json` and associated logs | 10 units after correction; zero errors, advisory warnings retained. |
| Selected native CTest logs | `ctest-initial.log`, `ctest-final.log` | Initial 7/8 and final 8/8 are retained separately. |
| Optional-backend compilation | `fallback-objects/results.json` | Four units, all exit 0 with Tracy/vendor SDKs disabled. |

These are local validation artifacts, not files distributed with the source tree. `delivery.json` records the delivered source revision, build configuration, optional SDK identities, executable hashes and review-install path. Earlier evidence remains scoped to the version identified above; the final build, selected tests and strict probe include the recorder correction.

## Remaining qualification and implemented limits

| Area | Current evidence and limitation |
| --- | --- |
| Native Diagnostics UI | Compiled. Live page layout, Freeze/Resume, window close/reopen, capture controls and settled-view behavior have not been exercised in the editor during this window. |
| GPU timestamp identity | CPU contract tests passed. Actual fence/readback ordering, queued view changes, final settled frames, cancellation and closed-owner delivery still need native GPU exercise. |
| CPU and GPU timing overhead | No insertion-cost study, disabled/enabled comparison or frame-budget result. Scope elapsed time is not CPU busy time. |
| Shader ray counters | Variants compiled. No hardware run, overflow qualification, count sanity test or instrumented-versus-normal output check. Counter timing cannot serve as a baseline. |
| PIX / RGP / RGA / RMV / GPU Reshape / WPA / uProf | Optional markers or explicit external launch routes exist where described in the guide. Their installation, launch or compilation does not establish an actual qualified capture. |
| ADLX | Adapter compiled; telemetry collection, LUID matching, stale/unsupported metrics and provider behavior have not been hardware-qualified. |
| GPUPerfAPI | Worker compiled. No enumeration, sample, multipass replay or driver qualification was attempted. A separate worker cannot isolate a driver failure. |
| PresentMon | Synthetic import and attribution contracts passed. No live capture or FSR generated/displayed-frame classification was tested. Imports remain separate JSON artifacts; native UI observations and automatic lifetime-anchor generation are not implemented. |
| Regression runner | Planning/parser and output-handling contracts passed. No A/B workload was executed. No rendering speedup, visual equivalence or real-time responsiveness claim follows. |
| Memory | Process totals, DXGI budget/usage plumbing and engine-owned GPU resource events are implemented. They are not a comprehensive CPU allocation-by-callsite ledger or a complete physical-residency model. |
| Crash/hang integration | Explicit bounded native failure bundles and the manual external dump helper exist. Automatic out-of-process crash monitoring and DirectXDumpFiles integration are not implemented. DRED runtime behavior remains unqualified. |

## Next qualification window

After competing GPU work has stopped, validate the native Diagnostics pages and capture controls, settled final-frame collection and view/window changes, PIX and RGP marker visibility, timestamp stability, ADLX mapping/staleness, ray-counter output equivalence, and live PresentMon attribution. Qualify GPUPerfAPI separately against the actual driver before attempting a counter session. Measure disabled/enabled instrumentation costs before treating captured timings as a baseline.

Then run named cold/warm Cornell, interaction/animation, import, terrain/sky, multiple-window, resize/tab-return and FSR cases with fixed scenes, settings, camera, output quality, driver and cache declarations. Retain CPU startup, scene GPU intervals, host composition, generated outputs and display observations as separate populations. No performance speedup or general WYSIWYG responsiveness result is claimed by the CPU-only validation above.
