# Diagnostics and profiling

TajsEngine owns the measurement identities, bounded history, project collection policy and native Diagnostics window. Tracy is the selected detailed CPU tracing backend. PIX events, AMD telemetry/counters and external profilers are optional adapters. A library being compiled or a tool being installed is **not** evidence that its capture works on a particular driver.

The [architecture and qualification plan](../reference/profiling-diagnostics-plan.md) describes the measurement contract and workload matrix. This guide describes the implementation and how to use it.

## What each measurement means

| Signal                  | Meaning                                                                                                                                                                                        |
|-------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Editor update CPU time  | Elapsed time inside the editor update. Named scopes include descheduling and nested waits.                                                                                                     |
| CPU wait                | A separately tagged blocking interval, with the operation/fence where available.                                                                                                               |
| Scene GPU stages        | Completed native queue timestamp intervals for an immutable render plan, settings, camera, extent and sample batch.                                                                            |
| Submission GPU envelope | Explicit timestamp pair surrounding the queue's recorded work. It may contain scene and UI work; it is not a displayed-frame latency.                                                          |
| Composition             | A host-window composition and the scene-image version it used, including image reuse.                                                                                                          |
| Submit CPU              | Elapsed time in the submission path, including its nested work and waits. This is separate from the exact Present call.                                                                        |
| Present CPU             | Entry-to-return time for the actual swapchain Present call. An incomplete call is not a valid duration; a successful return does not establish display time or generated-frame classification. |
| Display observation     | An external PresentMon observation; only explicit process/swapchain lifetime matches are joined.                                                                                               |
| ADLX sensors            | Device-wide samples with their source epoch timestamp, QPC observation bracket, age, units and per-metric availability.                                                                        |
| Process memory          | Whole-process private commit and working set, including libraries. It is not an allocation-by-callsite ledger.                                                                                 |
| DXGI memory             | Local/nonlocal budget and usage. Engine resource allocation events are a separate ownership signal, not physical residency.                                                                    |
| Software ray counters   | Counts from opt-in shader atomics. They perturb the workload and are not AMD hardware counters or baseline timings.                                                                            |

The native record format distinguishes valid, pending, not recorded, unsupported, cached, canceled, dropped and error states. Zero remains a possible measurement. GPU raw ticks, per-queue frequency and calibration remain separate from CPU QPC and telemetry timestamps. No stable-power-state or driver tuning is applied.

## Project settings

Project Settings contains a separate **Diagnostics** section. Its concrete settings are serialized in `diagnostics_settings`; they do not change the renderer's quality settings or introduce profiles/inheritance. Editing diagnostic policy supports normal project Undo/Redo and reset-to-default controls. A diagnostics-only edit does not reset path accumulation or recreate the renderer.

| Group      | Controls                                                                                                                                                  |
|------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------|
| Collection | Native recorder, coarse CPU scopes, sparse events, Tracy zones, observer insertion cost, GPU queries, markers, resource events, software ray counters.    |
| History    | Recent event/frame capacity, capture record limits, pre/post-trigger windows, spike threshold.                                                            |
| Telemetry  | Poll interval and stale age, process memory, system load, DXGI budgets, opt-in ADLX metrics.                                                              |
| Validation | API layer, GPU-based validation and the three DRED features independently. These are device-creation settings; the UI reports effective state separately. |
| Tools      | Explicit external-tool integration policy. Executable locations remain machine-local.                                                                     |
| Display    | HUD, history window, CPU and scene-GPU budget annotations. Budgets do not silently change quality or pacing.                                              |

Normal project defaults leave ADLX, ray atomics, API/GPU validation and forced DRED features off. The Debug build can have its own effective debug-layer default; inspect effective device state. An optional backend being absent must leave portable diagnostics usable.

CPU-only commands:

```powershell
TajsEngine.exe --diagnostics-info
TajsEngine.exe --open projects/Lab/Lab.tproject --list-diagnostics-settings
TajsEngine.exe --project projects/Lab/Lab.tproject --set-diagnostics-setting pre_trigger_ms 5000
TajsEngine.exe --project projects/Lab/Lab.tproject --reset-diagnostics-setting pre_trigger_ms
```

Use your actual `.tproject` path. Setting commands persist project changes; `--diagnostics-info` does not create a GPU device.

## Native investigation workflow

Open the **Diagnostics** drawer tab. Drag the tab away from the drawer to float it, or drag its floating title bar back onto the drawer to dock it. The panel includes Overview, Timeline, CPU, GPU, Presentation, Startup, Memory, Shaders and rays, Diagnostics, Captures, and Device and tools.

1. Select a completed render and inspect its host/view, scene/settings revisions, submission/fence, extent and path sample batch. Completion collection does not depend on recording another scene frame, so a settled finite PT view can publish its last result.
2. Freeze the analysis selection to inspect stable history while the editor and collection continue.
3. Record/Stop a native session, arm a spike, capture the next naturally completed scene frame, or export retained history/startup events. The next-frame action does not secretly force additional rendering.
4. Use Captures to list local sessions and compare two sessions. The comparison reports distributions and explains rejected conditions; the original sessions retain the raw records. Failure bundles and interrupted exports are labeled and cannot be selected for comparison. Use the CLI for inspecting their records.

The UI is a coarse investigation view. Connect Tracy for detailed CPU zone browsing. Native pre-trigger history cannot reconstruct detailed Tracy data from a period when Tracy was disconnected. Historical startup export covers only retained events; start a session from launch when startup coverage matters.

Scopes cover editor phases, rendering extraction/animation, command recording/submission/waits, renderer/pipeline construction, shader reads, FSR context work, imports/DDC, procedural terrain/sky generation and composition. A long CPU scope is a lead for investigation, not proof of active CPU execution; OS scheduling evidence belongs in PIX/WPA/uProf.

## Native sessions and comparison

```powershell
TajsEngine.exe --open path/to/project.tproject --diagnostics-session path/to/new-session
TajsEngine.exe --open path/to/level.tlevel --capture-dir path/to/new-images --path-samples 64 --path-bounces 3 --linear --diagnostics-session path/to/new-session --diagnostics-context "cache_state=fresh process; caches retained" --diagnostics-context phase=progressive_reference
TajsEngine.exe --diagnostics inspect path/to/new-session
TajsEngine.exe --diagnostics export path/to/session path/to/new-export
TajsEngine.exe --diagnostics compare path/to/before path/to/after --output path/to/new-comparison.json
```

The capture command renders on the GPU. Session creation and exports require new destinations. The native session contains bounded JSON records, CSV series, and a real Perfetto protobuf export. Perfetto export represents native records; it does not convert or replace Tracy's detailed stream. The decoder rejects unknown schemas, duplicate keys, malformed types/ranges and excessive input sizes. Interrupted exports retain clearly marked partial artifacts instead of silently becoming complete sessions.

Native producers publish through fixed staging queues: 4096 event records and 1024 frame summaries. The process recorder drains these into the configured recent-history rings on an independent collector with a 10 ms target cadence, including when the Diagnostics window is closed. Producers do not acquire the history reader's mutex. Queue capacity is finite: genuine overflow, history eviction and incomplete producer publication remain separate reported conditions. Producer insertion cost and collector drain cost have separate counters; neither includes the whole cost of the UI, export or an external profiler.

Stopping a session freezes the producer reservation boundaries and gives already-reserved records a cooperative 100 ms collection grace. A producer still pending at that boundary makes the saved artifact incomplete; it does not silently become a successful capture. The grace is not a hard wall-clock deadline because lock acquisition and history copying can extend it. New records after the frozen boundary belong to later history, not the stopped session.

Strict comparison requires complete coverage, known scene/camera/settings/extent/cache/phase identity, matching device/driver/build configuration, matching instrumentation, and exact asset-content hashes. Executable/shader hashes may differ for a code comparison and are reported. Intra-capture configuration changes, path resets, mixed extents or ambiguous view mapping make a static comparison incompatible. A capture can still be useful for a transition investigation.

The editor refreshes its embedded Git revision and dirty flag at each build, including incremental builds without reconfiguration. Tracked, staged and untracked changes count as dirty; ignored build outputs do not. The generated header changes only when these values change, and only its two consumers need recompilation. Missing Git metadata leaves the provenance fields absent. This identifies the source state observed at build time; executable and shader hashes still identify the actual artifacts.

The comparator's percentiles use **nearest rank**, including p50; p95/p99 have a sample-sufficiency flag and should not be treated as a reliable tail from a tiny population. Nested CPU scopes are inclusive. Multiple threads or GPU queues are not summed into a fictitious critical path.

`TajsEngine --diagnostics compare` exits 0 for comparable conditions, 2 for incompatible/insufficient coverage, and 1 for an input/I/O error. The original sessions remain unchanged. Artifact hashing runs on the capture worker and is recorded as instrumentation work, not presented as free. Native project identity includes material/scene assets and bulk payloads, not merely the project filename.

Use `TajsEngine --diagnostics inspect path/to/failure --allow-incomplete` to explicitly inspect a failure bundle. Incomplete sessions remain ineligible for comparison. Interactive captures with unsaved project state do not claim an exact on-disk scene identity; save the project before collecting a static A/B pair.

## Build and connect Tracy

Tracy is optional in generic source builds and enabled explicitly for the development configuration used for this delivery. Source is pinned to v0.15.0, commit `f2a4f2529e7e71844c9e434b877770a21ecf7587`.

```powershell
cmake --preset development -DTAJS_TRACY=ON -DTAJS_TRACY_SOURCE_DIR=C:/tools/tracy-0.15.0
cmake --build --preset development --parallel 4
```

`TAJS_TRACY_FETCH=ON` is a separate explicit opt-in if a local checkout is unavailable. Both source routes require Git to verify the pinned revision and a clean checkout, including untracked files; build Tracy out of source. No dependency download is triggered by the default build. The adapter uses on-demand CPU zones, localhost-only connections and no broadcast/source-code transfer. OS sampling/context-switch collection, automatic stack collection and frame images are disabled by this initial configuration. No second Tracy D3D12 query system is installed beside native queue queries.

Launch the matching Tracy viewer/capture executable and attach locally. A CPU-only functional fixture is available:

```powershell
tracy-capture.exe -a 127.0.0.1 -s 4 -m 64 -o probe.tracy
# In another terminal, while capture is waiting:
TajsEngine.exe --diagnostics-probe path/to/new-probe-session
tracy-csvexport.exe -f Probe probe.tracy
```

The fixture records `Probe.CpuWork` and `Probe.Sleep`; it creates no graphics device. Its elapsed values include intentional sleeps and are not a CPU or GPU performance benchmark.

## CPU allocation and observer study

The Memory page and native capture counters now report **requested CPU bytes
owned by the native recorder**: its fixed implementation and inline staging
queues, plus live and peak heap bytes of its retained event/frame vectors.
The history peak includes old and new storage briefly coexisting during
configuration changes. The ledger does not see snapshot or export buffers,
Tracy's heap, other engine allocations, allocator metadata or GPU allocations.
Process private commit and peak working set remain separate OS measurements.
Disabling OS process-memory sampling does not disable native recorder counters.

Use a Tracy-enabled Windows Development build and a matching local
`tracy-capture.exe`, with no other Tracy target running:

```powershell
python tools/profiling/cpu_observer_study.py --exe ./cmake-build-clang-development/TajsEngine.exe --tracy-capture C:/tools/Tracy/tracy-capture.exe --out .codex/temp/cpu-observer
```

The same executable runs `cpu_scope_pair` and `cpu_scope_and_frame` in three fresh-process conditions:
collection disabled, native recorder, and native recorder with an attached
Tracy client. Use a multiple of six trials so each execution order occurs
equally often. The runner saves every batch and Tracy trace and reports paired
per-iteration deltas. A dropped publication or changed Tracy connection fails
the trial. A local recorder runs without background collection and drains on
the probe thread at each batch boundary. Producer-only and producer-plus-drain
wall times are separate metrics; neither measures asynchronous editor collection.
Control retains the disabled fast-path checks and the local recorder; this is the cost of enabling
collection in that build, not a comparison with a build without instrumentation.
No GPU, session export, external collector CPU time or editor-frame estimate is
included. Do not compare noisy runs or extrapolate the microbenchmark to FPS.


## PIX and AMD integrations

| Adapter    | Build option / runtime action                                            | Scope                                                                                                                        |
|------------|--------------------------------------------------------------------------|------------------------------------------------------------------------------------------------------------------------------|
| PIX events | `TAJS_PIX_SDK_ROOT` points to extracted WinPixEventRuntime SDK           | Named native queue/pass/composition markers. Marker visibility must be checked independently in PIX and RGP.                 |
| ADLX       | `TAJS_ADLX_SDK_ROOT`, then enable ADLX in project diagnostics            | Read-only current metrics on a worker, matched by rendering-adapter LUID. Individual unsupported metrics remain unavailable. |
| AGS        | `TAJS_AGS_SDK_ROOT`; explicit `--diagnostics-ags-info ABSOLUTE_DLL_PATH` | Supplemental device/driver information only; it does not create an AGS device or claim extensions on the native device.      |
| GPUPerfAPI | `TAJS_GPA_SDK_ROOT`; `TajsGpuCounters` worker                            | Explicit, separately qualified discrete hardware-counter collection. No automatic profiling clock policy.                    |

SDK locations are cache settings, not checked-in vendor sources. SDK helpers/headers are not copied into the public repository. The build installs the relevant Tracy/PIX notices for the components it packages. Keep optional SDK distribution decisions separate from local evaluation.

GPUPerfAPI is deliberately an external process linked to the same engine renderer. Its global initialization precedes device/queue creation, session/context cleanup precedes device destruction, and library destruction follows device destruction. The adapter requests `ClockModeNone`, discovers counters and pass requirements, enforces nonnested samples and declines overlapping engine counter workers.

```powershell
TajsGpuCounters.exe --backend-info
TajsGpuCounters.exe --library C:/tools/GPA/GPUPerfAPIDX12-x64.dll --driver-qualified --driver-package VERIFIED_VERSION --enumerate --output counters.json
TajsGpuCounters.exe --library C:/tools/GPA/GPUPerfAPIDX12-x64.dll --driver-qualified --driver-package VERIFIED_VERSION --scene path/to/Cornell.tlevel --counter COUNTER_NAME --max-passes 1 --output capture.json
```

Only `--backend-info` avoids GPU work. The other commands require an explicitly qualified driver, especially on RX 5000 where upstream documents driver-specific TDR issues. They must not run alongside another GPU job. A separate process does not isolate a driver failure or reserve the GPU. Multipass capture reconstructs a fresh first-sample renderer and checks raw output identity; hardware replay qualification is still required before trusting those results.

Software ray instrumentation is a different route: enable `ray_counters` to use separately compiled bounded/extended/bindless diagnostic variants. Normal shader roots and variants remain unchanged. The diagnostic buffer records traversal/query/path counts, stack high-water values and overflow, and is read only after its actual submission completes. The result is explicitly marked instrumented.

## External tools and presentation

`tools/profiling/diagnostics_tools.py` stores machine-local tool locations and launches tools only on explicit request. It supports Tracy, PIX, RGP, RGA, RMV, PresentMon, WPA, uProf and GPU Reshape as external workflows. Registration, launch and PresentMon import use this standalone CLI; they are not embedded in the native Device and tools page. The project's external-tools setting controls native editor actions such as opening the capture folder; it does not govern separately invoked command-line tools.

```powershell
python tools/profiling/diagnostics_tools.py register tracy C:/tools/Tracy/tracy-profiler.exe
python tools/profiling/diagnostics_tools.py info
python tools/profiling/diagnostics_tools.py launch tracy -- path/to/capture.tracy
python tools/profiling/diagnostics_tools.py presentmon --pid 1234 --seconds 10 --output new-present.csv
python tools/profiling/diagnostics_tools.py import-presentmon new-present.csv --pid 1234 --anchors host-lifetimes.json --output imported-present.json
```

PresentMon capture uses QPC output and its own named session, without elevation or stopping an existing trace. Import preserves exact 64-bit QPC values, original columns and provider frame-type classifications. Display status recognizes `DisplayedTime` and `MsUntilDisplayed`, recording which provider column supplied it. Their meanings remain distinct: the former is a displayed duration, the latter is latency from Present to display. `MsBetweenDisplayChange` describes the preceding displayed frame and is not used as a substitute status. No displayed duration is an absolute timestamp. An anchor file is an array of `{process_id, swapchain_address, host_id, swapchain_generation, begin_qpc, end_qpc}` lifetimes. Missing or ambiguous association remains unresolved; a top-level swapchain observation cannot independently identify an offscreen viewport's source frame. No generated-frame classification is guessed.

The importer writes a separate JSON artifact. It does not populate the native Presentation page or automatically obtain validated lifetime anchors from a running editor. Supply externally established anchors when available; without them, host and scene association remain unavailable. Parsing synthetic CSV fixtures does not qualify a live PresentMon capture or a driver's frame-type reporting.

Shader binaries, symbols, source revision and build identity should accompany RGA/RGP/PIX artifacts. Tool launch success is not shader-analysis or capture qualification. RGD and other architecture-dependent tools can be unavailable on RX 5700 XT; that does not remove native DRED or failure capture.

## Failure and hang investigation

Caught runtime failures attempt to save a bounded native failure bundle without waiting for GPU completion. DRED breadcrumbs, contexts and page-fault diagnostics follow their independent device-creation settings. A failure bundle records recent engine evidence and is not a full OS dump.

An explicit external helper can dump an unresponsive editor:

```powershell
TajsProcessDump.exe --pid 1234 --output path/to/new-dump
TajsProcessDump.exe --pid 1234 --output path/to/new-full-dump --full-memory --max-mib 4096 --timeout-ms 60000
```

It uses Windows `MiniDumpWriteDump` from a separate process, records target image/PID/creation time, writes a sidecar report, enforces a byte limit on every write and supports cooperative cancellation. A failed dump remains `.partial.dmp`. It does not elevate, collect a kernel dump, manufacture an exception context, change GPU state or upload output. The target can pause while a dump is taken; this is an investigation action, not an ordinary performance run. The deadline depends on DbgHelp reaching callbacks and is not a hard wall-clock guarantee. Full memory is explicit and can include loaded project data.

Process totals and engine resource events are implemented; a comprehensive engine CPU heap ledger, automatic out-of-process crash monitor and DirectXDumpFiles crash integration are not claimed. Detailed scheduling/heap investigation can use the external OS tools. These extensions should use the same session/artifact identities instead of introducing incompatible timing semantics.

## Reproducible runs

`tools/profiling/workloads.json` seeds named Cornell Reference and ordinary-lighting startup workloads. The runner supports user-supplied workload files, fresh-process repetitions, interleaved A/B then B/A order, explicit cache/background/phase declarations, raw linear image hashes, original native sessions and partial reports.

```powershell
python tools/profiling/regression.py plan --before path/to/before/TajsEngine.exe --after path/to/after/TajsEngine.exe --output path/to/new-runs
# Execute only after competing GPU work has stopped:
python tools/profiling/regression.py run --before path/to/before/TajsEngine.exe --after path/to/after/TajsEngine.exe --output path/to/new-runs --background-workload none
```

Planning performs no rendering or output-directory creation. Execution keeps process startup/load/render/readback/export wall time distinct from scene GPU samples. Declared warmup exclusion applies to the separately reported scene series; authoritative native comparison covers the entire original session and says so. Raw output equivalence, condition compatibility and timing differences are separate fields. The runner never clears driver caches or changes clocks.

Pass `--lab path/to/Lab` if the native Lab fixtures live outside the checkout. Workload files can use `{lab}` and `{repo}` placeholders. The runner does not invent or regenerate missing scene assets.

Add deterministic edit/animation, larger scenes, terrain/sky, imports, multi-window, resize, tab-return and FSR scenarios from the plan before making broad real-time viewport claims. A static Cornell run alone cannot qualify WYSIWYG responsiveness.

## Source owners

- `engine/core/diagnostics`: bounded recorder, immutable records, session export/read/compare and Tracy frontend.
- `engine/platform/diagnostics`: native clocks, process telemetry, artifact identity, failure bundles and process dumps.
- `engine/graphics/diagnostics`: timestamp/calibration/submission lifecycle, PIX markers, resource lifetimes and vendor adapters.
- `engine/renderer/diagnostics`: completed render context and software ray instrumentation.
- `editor/diagnostics`: native investigation model, pages, capture catalog and project-policy application.
- `tools/profiling`: CPU probe, session CLI, counter/dump workers, external tool broker and regression runner.

## Primary references

- [Tracy v0.15.0](https://github.com/wolfpld/tracy/tree/v0.15.0)
- [D3D12 timing](https://learn.microsoft.com/en-us/windows/win32/direct3d12/timing)
- [PIX events](https://github.com/microsoft/PixEvents)
- [ADLX](https://github.com/GPUOpen-LibrariesAndSDKs/ADLX)
- [GPUPerfAPI usage and lifecycle](https://gpuopen.com/manuals/gpu_performance_api_manual/usage/)
- [GPUPerfAPI upstream support/known issues](https://github.com/GPUOpen-Tools/gpu_performance_api)
- [PresentMon](https://github.com/GameTechDev/PresentMon)
- [MiniDumpWriteDump](https://learn.microsoft.com/en-us/windows/win32/api/minidumpapiset/nf-minidumpapiset-minidumpwritedump)
