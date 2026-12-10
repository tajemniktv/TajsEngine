# Profiling and diagnostics suite

Status: retained architecture contract, original source audit and qualification plan. Implementation has proceeded with **Tracy selected** as the detailed CPU backend. See the [implemented workflows](../guides/diagnostics.md) and [profiling PR and validation notes](https://github.com/tajemniktv/TajsEngine/pull/193) for the current delivery; the original audit below describes the pre-integration source, not the present feature inventory.

Prepared: December 9, 2026. Audited engine revision: [`36d0bb1`](https://github.com/tajemniktv/TajsEngine/commit/36d0bb147817a6d4f74258d9b40999e8cdb2bef1). Its engine/editor source is unchanged from the settings and path specialization delivery, `17431e8`; the intervening merge changes workflow guidance only. The target development machine is Windows 11, Ryzen 7 5800X and Radeon RX 5700 XT. Actual tool, driver and metric availability must be discovered on that machine.

This plan follows the existing [source boundaries](../architecture.md), [concrete project settings contract](project-render-settings.md), and [lightweight development workflow](../guides/development-workflow.md). It relates to the existing finite performance work item [#174](https://github.com/tajemniktv/TajsEngine/issues/174). Historical capability issues are context, not assignments or proof of implementation.

## 1. Recommended direction

Build an engine-owned diagnostics experience around reliable identities and measurements, and integrate specialist libraries through narrow adapters.

- Keep native CPU clocks, D3D12 timestamp queries, DXGI information and native API capability queries as the baseline. The editor must remain useful without any vendor library or external profiler installed.
- Give TajsUI a dedicated Diagnostics workspace, a compact optional HUD, local capture history, comparisons, startup investigations and links to detailed external captures.
- Fix GPU completion collection and metadata attribution before adding more metrics.
- Integrate PIX event instrumentation. Qualify its visibility separately in PIX and RGP on the actual RDNA1 driver.
- Use RGP, RGA, RMV, PIX and Windows tracing as external specialist tools. Preserve exact shaders, symbols and resource identities so their results can be connected to the engine.
- Use a small native recorder for bounded frame summaries, coarse phase spans and sparse lifecycle events. Prefer an optional Tracy client for detailed CPU tracing initially. Keep its stream and viewer behind the engine instrumentation interface. Perfetto is the stronger alternative if owning a complete native trace-analysis UI becomes the immediate priority; do not build both full backends in the first increment.
- Evaluate ADLX as an optional native telemetry adapter, subject to its SDK distribution terms and measured behavior. Use AGS for a specific useful extension or information gap. Put GPUPerfAPI counter work in a controlled capture/replay process after driver qualification.
- Keep ordinary interactive rendering, progressive accumulation, UI composition, generation and actual presentation separately observable. Instrumentation must not silently change quality or recreate the removed quality-profile system.

The outcome should answer: **what work happened, for which scene/view/settings, on which thread or queue, what it waited for, which image the user saw, and how the instrumentation affected the result.**

### Evidence boundaries

The source audit and external documentation review are complete. No new GPU capture, marker-visibility test, timestamp-stability measurement, SDK integration, installation, driver change or performance benchmark was performed for this planning task. All thresholds and acceptance tests below are proposed work. The previous Cornell comparison remains scoped to its [recorded binaries and conditions](../validation/settings-path-validation.md).

## 2. Current implementation audit

Links in this table point to the audited revision. Code inspection establishes behavior and instrumentation opportunities; it does not rank the runtime cost of unmeasured operations.

| Area | Existing implementation | Gap or consequence |
| --- | --- | --- |
| GPU intervals | [GpuTimestamps](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/graphics/diagnostics/gpu_timestamps.cpp) resolves adjacent timestamp differences using the queue frequency. Reuse follows completion fences. | No raw-clock/correlation record, view/submission identity, history or rich validity state. The current timestamp placement measures queue intervals, not a complete presented frame. |
| Queued result attribution | [Renderer::record](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/renderer/frame/renderer.cpp#L449) reads an older slot and later publishes the newest plan. | [The editor](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/editor/editor.cpp#L683) can display old timings with new plan/sample metadata. |
| Final result collection | Timestamp readback is collected when a later scene recording reuses the slot. | A finite PT or otherwise settled view may never publish its last frame's timing. Add a collector independent of subsequent scene rendering. |
| Synchronous captures | [Renderer::draw and capture](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/tools/capture/capture.cpp#L182) wait and read the submitted slot. | Existing synchronous Cornell results are correctly paired; the editor defect does not invalidate them. |
| HUD and rendering dock | [Workspace](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/editor/workspace.cpp#L1239) and [diagnostics dock](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/editor/workspace_panels.cpp#L1352) show latest stages/providers and bars. | No correlated CPU timeline, result age, capture sessions, comparisons, resource history or full startup view. |
| Editor FPS | [EditorWindows](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/editor/editor_windows.cpp#L180) smooths wall intervals between CPU returns from submit/Present. | This is host cadence, not scene-render rate or measured screen cadence. |
| GPU ms | HUD sums renderer stage intervals. | This excludes later host UI composition and SDK-owned generation/presentation work. Do not label it total GPU frame latency. |
| UI instrumentation | [UI compositor](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/ui/d3d12_compositor.cpp) and editor track cumulative CPU/UI/GPU counters, with compositor GPU timing used by UI scripts. | Useful automation evidence, but no complete per-window frame envelope. |
| Frame generation | [FSR generation](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/graphics/presentation/fsr_frame_generation.cpp#L86) counts successful generated dispatch outputs. | Generated output is not proof of display. SDK proxy presentation needs separate identity and observation. |
| System telemetry | [SystemUtilization](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/platform/system_utilization.cpp#L73) samples PDH roughly once per second. | CPU is whole-system; GPU is the busiest engine on the selected adapter across processes. Add scope, timestamps, validity and age rather than implying engine/pass utilization. |
| Memory and uploads | [Device](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/graphics/d3d12/device.cpp#L185) exposes DXGI budget information and upload statistics; resources have names. | No allocation/retirement/residency timeline or complete per-owner CPU/GPU memory accounting. |
| DRED and validation | [DRED formatter](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/graphics/diagnostics/device_removed.cpp) exists. [Forced enablement](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/graphics/d3d12/device.cpp#L102) is inside GPU-based validation initialization. | Separate DRED, API validation and GPU-based validation policies and report their effective states. |
| Capture report | [Schema 1 report](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/tools/capture/capture_report.cpp#L125) records final-frame stages, providers, dimensions, samples, integrator and memory/upload data. | It explicitly has final-frame scope. Add a separate versioned session/series format; do not silently reinterpret its existing fields. |
| External integrations | Native queue/list/resource names and some PSO names exist. | No PIX event markers, CPU/GPU clock calibration, Tracy, Perfetto, ADLX, GPUPerfAPI, AGS or PresentMon integration was found in the audited engine/editor/tools. |

### Startup and renderer-switch opportunities

The previous startup observations warrant measurement, but similarity to a TajsGodot freeze does not establish a shared cause.

The current [Renderer constructor](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/renderer/frame/renderer.cpp#L114) eagerly constructs its pipeline owner. [FramePipelines](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/renderer/frame/frame_pipelines.cpp#L304) synchronously reads shader binaries and creates many PSOs, including both path variants. No application pipeline-library cache was found; this says nothing about driver-internal caches.

[Renderer destruction](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/renderer/frame/renderer.cpp#L162) waits for device idle. Descriptor-policy replacement, previews and thumbnails can construct renderers. [Inactive render views are reclaimed after five seconds](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/editor/editor.cpp#L261), so returning to a view can recreate its renderer. FSR context changes also have wait/release/create paths.

Instrument those paths before choosing shared PSO ownership, persistent caching, asynchronous warm-up, a different reclamation policy or narrower retirement fences. Those are optimization candidates, not conclusions of this audit.

## 3. Measurement contract

### Separate signals and identities

| Signal | Definition | Required interpretation |
| --- | --- | --- |
| Editor update interval | Monotonic time between update starts | Includes scheduling/pacing gaps; separate from work performed inside the update. |
| CPU phase elapsed | End minus begin for a named scope | Wall duration includes descheduling and waits. It is not automatically active CPU time. |
| CPU Running / Ready / Waiting | OS scheduling evidence when collected | Keep unavailable without a suitable provider; an empty scope gap is not proof of idle. |
| Submission call | CPU time in command submission | Does not measure GPU completion. |
| CPU fence wait | CPU interval and target fence/submission | Distinguish blocking, polling and timeout from useful work. |
| GPU queue dependency | Wait/signal relationship on queues | `ID3D12CommandQueue::Wait` enqueues GPU work; its API call is not a CPU fence wait. |
| GPU stage interval | Raw query tick difference divided by that queue's frequency | Preserve boundary placement and instrumentation state; not an isolated shader instruction cost. |
| GPU frame envelope | Explicitly instrumented submission/queue interval(s) | Do not sum overlapping queues, nested spans or overlapping stages and call it latency. |
| Scene submissions/completions | New scene render records per view | UI-only refresh and image reuse are not new scene frames. |
| Path progress | Starting sample index, new samples, accumulated samples, budget and reset reason | Report sample rate, per-sample cost and time to the chosen budget separately. |
| Present calls | Entry/return and call-to-call intervals for a host swap chain | A return or successful call is not a display observation. |
| Display observations | Provider-observed display changes and classifications | May be delayed, derived or unavailable; not a physical photon measurement. |
| Generated output | FSR/driver output identity and source-frame links where available | Separate produced, submitted and observed-on-display states. Unknown remains unknown. |
| Device telemetry | Source-stamped sensor/aggregate sample with observation interval | Temperature, clocks and utilization are not per-pass counters. |
| Memory | Named allocation/budget/working-set/commit/residency signal | Do not conflate owned bytes, resident VRAM, DXGI budget or whole-process memory. |

Use counts divided by elapsed time for aggregate rates. Store duration series as the primary observations. Quantiles and any 1% low display must declare the population, window and formula. Small samples must not imply a reliable tail estimate.

CPU aggregation must identify inclusive versus exclusive scope time and the threads included. Parallel worker time can exceed elapsed frame time; summing all thread scopes does not establish a frame's critical path.

### Validity and provenance

Every value needs a source, scope, units, sample time or interval, availability and collection configuration. Distinguish `Valid`, `Pending`, `NotRecorded`, `Unsupported`, `Cached`, `Canceled`, `Dropped` and `Error`. Age/staleness is additional metadata, not a zero value. A valid zero-duration interval can occur at the measurement's granularity.

Record requested and effective capabilities independently: compiled backend, runtime library present, initialization result, API/device feature support, selected implementation, enabled instrumentation and failure reason. A D3D12 feature query remains authoritative for native rendering support; AMD libraries may supply extra information.

### Clock domains

Keep raw QPC ticks/frequency, raw GPU ticks/frequency per queue, external trace timestamps, and telemetry clocks distinct. D3D12 provides per-queue frequency and CPU/GPU calibration; its timestamps are bottom-of-pipe observations. Copy-queue timestamp support requires its own capability query. Calibration can drift around idle on some hardware. [D3D12 timing][s-d3d-timing]

Store calibration samples and their validity intervals. Refresh and check them across long idle, suspend, device recreation and discontinuities; retain an uncertainty/invalid mapping state. Align domains only when supported by evidence. Do not silently call `SetStablePowerState` to make the charts line up.

ADLX metric timestamps use epoch milliseconds. Preserve them and bracket collection with the engine's monotonic clock; detect wall-clock changes and report uncertain alignment. Never treat telemetry epoch milliseconds as QPC or GPU ticks. [ADLX monitoring interface][s-adlx-monitor]

## 4. Real-time WYSIWYG contract

The diagnostics suite must measure the actual editor experience: input, edits, animation and changing scene state should produce visible updates while the UI remains usable. A static view can legitimately reuse a completed image. The test is whether required changes are serviced, not whether an unchanged scene is rerendered on every loop iteration.

The audited engine has real animation playback: [AnimationSystem::advance](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/scene/animation.cpp#L399), [LevelViewport::tick_animation](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/editor/level_viewport.cpp#L102) and detached-window updates are implemented. The host currently clamps applied elapsed time to 50 ms. Trace raw elapsed and applied animation dt separately. This audit does not establish a general fixed-step physics/simulation scheduler.

### Frame lineage

Keep separate identities for editor update, simulation step when present, scene revision, view/camera/settings revision, scene render, command recording, actual queue submission, composition, present call and generated output. The relationships are not one-to-one.

```mermaid
flowchart TD
  E["Input, edit or animation"] --> W["World and view revision"]
  W --> R["Scene render record"]
  R --> S["Queue submission"]
  S --> F["GPU completion observation"]
  R --> C["Scene-image version"]
  C --> H["Window composition"]
  U["UI-only update"] --> H
  C --> G["Generated output"]
  G --> P["Presentation record"]
  H --> P
  P --> D["Display observation"]
```

A composition records which version of each viewport image it consumed. These arrows express lineage, not extra CPU waits: scene work and composition can be recorded in the same command list and ordered on the GPU. Completion is an independent observation. Presentation observers see the top-level swap chain; they cannot discover offscreen viewport freshness without these engine links. Record unresolved links explicitly, especially with an asynchronous SDK proxy.

### Required observable behavior

- Camera movement, object transforms, materials, lights, environment and animation generate explicit render demand. Preserve pending demand while the GPU or presentation slot is busy.
- Record invalidation reasons, extraction/publication revisions, last completed image revision, and the revision used by each composition.
- Show scene-image age and pending-work reasons. Use observed states such as `Settled`, `Updating`, `Waiting on GPU`, `Loading assets` and `Creating pipelines`; do not invent a bottleneck from one duration.
- Retain UI responsiveness and separately measure whether GPU/display progress is blocked. CPU input processing alone is not proof that the screen updated.
- Distinguish scene-only, overlay-only, UI-only, reused-image, generated and observed display events.
- Reference remains progressive and may be slower than an interactive goal. Finite accumulation completion does not mean the normal viewport should ignore later edits. Moving the camera or changing radiance resets the appropriate history.
- A target frame budget is a diagnostic goal, not permission to change samples, resolution or providers silently. Report all effective quality decisions. Keep Reference's raw transport and bypass rules intact.
- Test active detached windows, multiple views, tab return after reclamation, resize, minimization/restore and frame generation. Label hidden/occluded/paced periods rather than mixing them into active interaction statistics.

For interactions, report at least input/edit-to-published-world, to first scene completion, and to first composed/observed frame containing that revision when correlation exists. Name the last signal software-observed latency; physical input-to-photon needs separate measurement hardware.

## 5. Architecture and data ownership

### Module boundaries

| Owner | Responsibility |
| --- | --- |
| `engine/core/diagnostics/` (proposed) | Stable IDs, instrumentation front end, CPU phase/counter values, sparse events, bounded summaries, validity and session metadata. No Windows, renderer, editor or AMD types. |
| `engine/platform/diagnostics/` (proposed) | Monotonic clock implementation, thread naming, native process/system measurements, OS wait/tracing and presentation observation adapters. |
| `engine/graphics/diagnostics/` | GPU query ownership/collection, queues/submissions/calibration, markers, resources, DRED and optional vendor adapters. No dependency on `FramePlan`. |
| `engine/renderer/diagnostics/` (proposed) | Render-plan/settings/camera/sample snapshots, pass vocabulary, workload counters and joins to graphics submissions. |
| Assets, Project, Scene and UI owners | Emit their own import/DDC, transaction, animation, extraction, publication, layout and composition events through the shared front end. Preserve the dependency-free ECS target. |
| `editor/diagnostics/` (proposed) | TajsUI workspace, HUD, history, capture commands, comparisons and tool launch/import. Consumes the data contract. |
| `tools/profiling/` (proposed), existing capture host | Headless workloads, session manifests, series/export, replay, comparisons and backend qualification. |

The following names describe proposed types, not APIs already present:

| Record | Essential contents |
| --- | --- |
| `CaptureManifest` | Session/run identity; source and dirty-state identity; executable/shader/PDB hashes; build/compiler options; OS/driver/device identities; tool versions; scene/assets/settings/camera; validation and instrumentation state; capture conditions. |
| `CpuPhase` / `LifecycleEvent` | Stable label, thread, parent/job/transaction ID, clock domain, begin/end or instant, work/wait reason and related resource/view IDs. |
| `RecordedGpuBatch` | Query token, queue and recording identity, stage labels and raw query ownership. It is not yet a submission. |
| `CompletedGpuBatch` | Actual submission/fence, raw timestamps, frequency/calibration reference, stage execution/status, completion/cancellation/loss state. |
| `CompletedRenderFrame` | Immutable scene/view/settings/camera revisions, requested/effective plan, variant/shader identity, extents, sample range/reset reason, joined GPU batch results and CPU work links. |
| `CompositionRecord` / `PresentationRecord` | Host/swapchain generation, contributing scene-image versions, present entry/return, generated/source lineage and separate external display observation. |
| `TelemetrySample` | Provider, device/process scope, value/unit, source timestamp, monotonic collection bracket, interval, support/error and age. |
| `ResourceEvent` | Stable allocation/resource/asset/view identity, owner, size/format/heap, creation, retirement, fence completion and final release. |
| `DiagnosticEvent` | Severity/category, exact message/code, thread/queue/pass/shader/resource link, session context and effective validation state. |

### Submission and completion lifecycle

1. Capture immutable render metadata before advancing histories or sample counters. Allocate a recording token.
2. Record queries and work. Through the submission owner, record actual execution and the fence when it is published; do not guess the next fence or tag work on a later UI frame.
3. Distinguish abandoned-before-execution, executed-but-unfenced, fenced, presentation/validation failure, completed and device-lost/completion-unknown states. A thrown submit call is not proof that work was unsubmitted: current [Device::submit_to](https://github.com/tajemniktv/TajsEngine/blob/36d0bb147817a6d4f74258d9b40999e8cdb2bef1/engine/graphics/d3d12/device.cpp#L210) executes work before presentation, retirement and validation. Immediately release unsubmitted queries only for a confirmed pre-execution abort. After execution, retain resources until confirmed completion or safe device teardown, including a failure before fence publication.
4. Poll completion independently of scene rendering. Read and publish each completed record exactly once without waiting solely to update diagnostics.
5. Keep query resources and minimal metadata alive through completion even when a view closes, switches renderer or settles. Avoid retaining whole scene graphs for diagnostics.
6. Join generic graphics results with renderer-owned metadata. Publish one immutable record to consumers; retire the separate mutable timing/plan getter combination for diagnostic use.

This handles the currently missing final finite frame as well as policy changes while old work is pending. A UI-only submission must never relabel an older scene result.

### Bounded recording and detailed traces

The native recent-history ring keeps frame summaries, coarse CPU phases, GPU stages, telemetry references and sparse events. Use preallocated/thread-local producers, stable labels, batched drains and a worker for file output. Expose dropped-event counts, capacity use and collector/HUD overhead. Backpressure must not block scene recording to preserve a diagnostic sample.

Detailed CPU zones, stacks, locks and allocation streams should initially belong to the selected trace library, not a second homemade full trace format. One scope interface can accumulate coarse phase totals and emit detailed backend events only when requested.

With Tracy, use explicit capture state and bounded session duration/storage. Its on-demand mode records only while connected; ordinary disconnected recording can accumulate substantial memory. A capture memory limit stops capture rather than rotating a ring. Therefore our pre-spike history contains summaries/context; detailed pre-spike CPU tracing requires an already-armed trace. A trigger cannot reconstruct earlier unrecorded stacks. [Tracy manual][s-tracy-manual]

Record actual detailed-trace coverage and connection changes. Launching the collector first does not prove its handshake completed before the earliest engine scopes. Start/stop/reconnect during an open scope must preserve truncated/incomplete state. The early native recorder supplies coarse startup evidence outside detailed coverage; OS traces are needed for process-loader/CRT work before the engine recorder starts.

Export native summaries and sparse timelines to documented formats. A Perfetto export of those records is an engine timeline, not a full conversion of a Tracy recording. If full native CPU-trace browsing becomes a near-term requirement, choose Perfetto SDK/Trace Processor deliberately as the primary detailed backend instead of reverse-engineering Tracy's private stream. Its C++/SQL analysis interface is reusable; the TajsUI views and query integration remain our work. [Perfetto SDK][s-perfetto-sdk] [Trace Processor][s-perfetto-processor] [Trace export][s-perfetto-export]

## 6. Integration choices

The [AMD tools index][s-amd-tools] is a discovery map; each selected tool's own current API, license and support documentation controls its integration.

| Candidate | Recommendation | Integration boundary and qualification |
| --- | --- | --- |
| PIX event runtime | Embed the small runtime/wrapper | MIT headers/runtime. Stable CPU/GPU labels and resource names; test compiled/effective state and actual capture output. [Source][s-pix-events] |
| PIX application/API | External tool, optional editor capture/launch adapter | Capture APIs require the installed tooling and the appropriate capturer DLL. Target the intended window. An API success/no-op stub is not proof a file was captured. [Capture API][s-pix-capture] |
| RGP | External execution analysis | RX 5000/D3D12 support is documented; RDNA1 marker visibility is a separate qualification. Public repository is not a full embeddable profiler implementation. [RGP][s-rgp] [Repository][s-rgp-repo] |
| RGA | External CLI/analysis artifact producer | Compare actual general/opaque shaders, registers, scratch and ISA with execution evidence. D3D12 analysis uses the AMD driver. MIT source can inform a narrow reuse if useful. [RGA][s-rga] |
| RMV | External GPU-memory investigation | Relate named resources/heaps to owners, budgets and retirement. RX 5000/D3D12 support is documented. [RMV][s-rmv] |
| ADLX | Optional native monitoring adapter after packaging review | Driver-provided runtime, individual metric/interface support discovery, worker sampling. Custom SDK license; public GitHub access is not a permissive redistribution grant. [SDK][s-adlx] [License][s-adlx-license] |
| GPUPerfAPI | Optional controlled capture/replay backend | Actual MIT library. Device/driver/counter qualification, lifecycle and clock policy matter; see below. [GPA][s-gpa] |
| AGS | Optional information/extension adapter | MIT-distributed SDK with prebuilt closed implementation. Native capabilities stay authoritative. DX12 extensions require AGS device creation. [AGS][s-ags] |
| Tracy | Preferred first detailed CPU backend | Embeddable BSD-3-Clause client plus external viewer. User zones are distinct from privileged OS sampling; use a bounded, explicit recording session. [Source][s-tracy] |
| Perfetto | Native timeline export; alternative primary trace backend | Apache-2.0 SDK supports Windows in-process app tracing. Does not automatically provide Windows scheduler sampling. Native full analysis requires deliberate viewer/query integration. [SDK][s-perfetto-sdk] |
| PresentMon | External correlated capture first | Later evaluate its service SDK or lower-level ETW library. The service API requires a matching installed service/runtime. Do not embed its overlay/CEF UI. [Repository][s-presentmon] [Service][s-presentmon-service] |
| PIX Timing / WPR / WPA | External CPU execution, waits, I/O and memory analysis | Complement scopes with OS scheduling and samples; preserve symbols. [PIX timing][s-pix-timing] [WPA][s-wpa] |
| AMD uProf | External Zen CPU investigation | Ryzen 5000 support exists, but current 6.0 EBP/IBS is disabled on Windows with Hyper-V enabled. Report availability; do not change Hyper-V/VBS to make a chart appear. [Support][s-uprof-support] [Limits][s-uprof-limits] |
| FrameGauge | Workflow and reporting reference | MIT Godot/GDScript addon. Borrow HUD/session/spike/comparison ideas; use native collectors and explicit metric semantics. [FrameGauge][s-framegauge] |
| AMD Lab Notes | Measurement/experiment reference | Primarily Instinct/ROCm teaching material. Its CDNA/HIP register examples do not establish RDNA1/Slang behavior. [Lab Notes][s-lab-notes] [Register example][s-lab-registers] |
| Ryzen guide | Hypotheses and methodology | Apply to measured extraction, PSO, submission and asset costs. Do not copy cache-deletion/system-tuning examples into normal editor behavior. [Guide][s-ryzen] |
| Resource Optimizer | Study/future Linux reference | CPU NUMA/tiered-memory and IBS/LBR tooling with Linux kernel/eBPF dependencies; no immediate Windows/D3D12 dependency role. [Source][s-resource-optimizer] |

Tracy's ordinary CPU scopes do not require privileged sampling. Its Windows sampling/context switches require elevation of the profiled process; its documented hardware PMU sampling is Linux/WSL, not a native Windows Zen-counter backend. Configure automatic collection explicitly so an elevated editor does not unexpectedly start expensive sampling or wait-stack collection. Keep native GPU queries authoritative and leave Tracy's additional D3D12 query collector off by default. [Tracy manual][s-tracy-manual]

### ADLX adapter

Query each metric and the supported sampling interval/history limits. Start with its documented 1,000 ms sampling cadence unless measurement justifies another supported interval. Keep this on a worker and publish immutable samples. Use the GPU LUID interface when available to match the actual DXGI adapter; unsupported mapping remains explicit. [Monitoring][s-adlx-monitor] [GPU identity][s-adlx-system]

One service owns the balanced tracking start/stop calls, polling and history policy. Diagnostics panes subscribe to it instead of independently starting or clearing ADLX's shared tracking buffer.

Device-wide temperature, power, fan, clocks, voltage, utilization and memory may be useful context. Their availability on this exact device/driver is untested. ADLX FPS does not replace presentation observation. Monitoring must not use tuning, fan, overclock, power or driver-feature setters.

The SDK's actual agreement includes object-code distribution and end-user requirements. Review the selected adapter's packaging before publishing SDK headers/helpers or promising redistribution. A local optional evaluation is different from shipping a public-source integration; dynamic loading alone does not settle the license obligations. [ADLX license][s-adlx-license]

### GPUPerfAPI capture worker

The current README documents an RX 5000 TDR regression on Adrenalin versions newer than 25.9.1. The recorded Windows driver `32.0.21045.29003` has not been mapped to an Adrenalin package version in this audit. Treat qualification as unresolved and keep this backend opt-in. The README also limits supported consumer use to discrete-counter sessions. [GPA known issues/API][s-gpa-readme]

GPA initialization must precede D3D12 queue creation; teardown must precede device destruction. Use a separate capture process, controlled by the editor, so requesting counters does not silently rebuild the live viewport device. This worker is an engine tool linked to the same rendering code, not another renderer implementation. It still shares the physical GPU with the editor: record or intentionally quiesce competing GPU work during measurement. Process separation does not isolate a driver TDR. [GPA lifecycle/replay][s-gpa-usage]

Hardware counters are also a shared resource. Serialize or decline overlapping counter collection by GPA and external tools, report busy/unavailable state, and record the owning collector. A separate process does not grant exclusive hardware access. [GPA synchronization][s-gpa-readme]

Explicitly request `kGpaOpenContextClockModeNoneBit` for the first adapter. GPA's default flags request profiling clocks. Record clock policy and telemetry; balance session/context/library lifetime on normal, canceled and error paths. Never promise cleanup after forced termination or driver failure. [Clock flags][s-gpa-types]

Discover counters per supported session: UUID/name, description, unit, raw/derived classification, sample type and pass count; retain documented bounds when available rather than assuming a general range getter. Counter samples must be non-nested. Multipass runs need the same workload and sample IDs. [Sample contract][s-gpa-sample]

For PT replay, restore camera, scene, descriptors, RNG/sample index, accumulation input, temporal histories and dispatch dimensions before each counter pass. Merely resubmitting the same command list after it changed its input buffers is insufficient. Verify output and state identity; use a single-pass set if valid replay is unavailable. Label counter runs separately from native uninstrumented timing.

### Marker and external-capture qualification

Use a shared vocabulary, for example `Scene.Extract`, `RayScene.Refit`, `GPU.Primary`, `GPU.Path.Opaque`, `GPU.Path.Media`, `GPU.Denoise`, `GPU.FSR`, `UI.Compose`, `Present`, with numeric frame/view/submission correlation. Keep CPU and command-list events distinct.

RGP documents native PIX annotations, a modified PIX-header bridge and AGS user markers. The current AMD Extended PIX Markers support table does not list RX 5700 XT. Query the actual annotation feature; Agility 722 alone is not evidence that native markers reach RGP. AGS extensions require a deliberate device-creation path. [RGP markers][s-rgp-markers] [AMD support table][s-amd-agility]

Create a tiny nested-marker fixture and inspect it in both PIX and RGP. Confirm labels, hierarchy, selected view/window and IDs. Measure markers, queries and any bridge independently under representative workload; do not assume interchangeability or zero overhead.

For PIX, load only the capturer appropriate to the requested capture type, and verify an actual usable artifact. Current documentation notes no-op stubs when instrumentation is compiled out, and `PIXGetCaptureState()` is not a reliable Windows live-state query. [Programmatic capture][s-pix-capture]

PIX GPU Capture timing is replay analysis and can serialize work that overlapped across queues in the live application. Keep it separate from live Timing Capture/native measurements. [PIX GPU captures][s-pix-gpu]

## 7. Diagnostics beyond timings

### CPU, jobs, assets and memory

Instrument startup; editor updates; command dispatch/Undo/save; animation; extraction/publication; import stages; file reads/decompression/texture preparation; DDC hit/miss and bytes; BVH build/refit; uploads; preparation; command recording/submission; UI layout/text/composition; and each wait/pacing category.

Async work carries job/transaction IDs through enqueue, ready, start, finish, publication and cancellation. A task crossing threads must use flow links rather than a falsely nested thread-local scope.

CPU memory views distinguish engine-tagged allocations, allocator reserved/committed bytes, process private commit and resident working set. Start with named pools and high-water marks; detailed allocation stacks and OS heap tracing are opt-in. No claim that instrumenting engine allocations accounts for every allocation in a driver or third-party library.

GPU memory views distinguish resource size, allocation/heap size, local/nonlocal budget/usage, requested residency, observed residency where available, upload staging, deferred-retirement bytes and descriptors. Link resources to assets/views/subsystems. Do not double-count aliased memory or claim that a resource's logical byte size equals resident physical memory.

### Rendering and transport diagnostics

Provide per-pass requested/effective method, fallback reason, inputs/outputs, cache state, work count and resource references. Useful counters include submitted/culled objects, draw/dispatch counts, upload bytes, triangle/BVH sizes, refit/build counts, path samples and reset reasons, probe updates, reconstruction resets and terrain work.

Detailed software-ray counters are a separate instrumented shader variant: primary/secondary/shadow rays, rays by bounce, node/AABB/triangle visits, hit/miss/alpha rejection, medium steps, stack occupancy/overflow and termination reasons where implemented. Record the counting definition and sampled population. Aggregate locally when possible; atomics and extra registers can perturb the kernel. A heatmap/counter capture is not the ordinary performance baseline.

Shader diagnostics connect source/Slang entry, defines, binding route, DXIL hash, PSO/root signature and RGA/RGP artifacts. Compare general and opaque kernels using both execution time and hardware evidence. Lower register count or higher occupancy alone is not a success criterion.

### Correctness, device loss and hangs

Separate API validation, GPU-based validation, DRED breadcrumbs/page-fault/context capture, shader instrumentation and performance recording. DRED has measurable cost and must be configured before device creation; validation settings are part of every capture's provenance. [DRED][s-dred] [GPU validation][s-gbv]

Retain a local failure bundle with build/driver/shader identities, last completed/submitted records, resource names, error messages and DRED output. Diagnostic writers must not wait on a failed GPU. A CPU hang/startup watchdog can report outstanding scopes and heartbeat age; a missing heartbeat alone does not prove a deadlock. Stack collection or fault injection belongs to explicit diagnostic work.

Evaluate GPU Reshape externally for bindless descriptor/indexing, initialization and concurrency faults. Its D3D12/DXIL support makes it a candidate; exact Slang/SM6.8/FSR compatibility remains untested. [GPU Reshape][s-gpu-reshape]

RGD currently requires RDNA2/RX6000 or newer; it is not the crash-capture solution for this RX5700XT. RRA is also not a viewer for the engine's arbitrary compute BVH. [RGD][s-rgd] [RRA][s-rra]

Evaluate newer DirectX Dump Files as an additional capability-probed route. Microsoft documents OS/runtime requirements and runtime/application context even without vendor-specific hardware data; its current AMD hardware-detail table lists RX7000/9000. Query support and verify actual output instead of assuming SDK presence supplies shader-wave data on RDNA1. Keep DRED. [DirectX Dump Files][s-dxdmp]

## 8. Dedicated Diagnostics workspace

The existing small rendering panel becomes an entry point. The full workspace uses TajsUI and a shared selection model: session, host/view, frame/time range and resource/pass. It can remain open while the scene runs; freezing the analysis selection does not pause the engine unless the user requests it.

| View | Main questions and contents |
| --- | --- |
| Overview | Current CPU update/phase cost, scene GPU intervals, scene/UI/display rates with explicit labels, pending work, image age, path progress, memory and telemetry. Show source/age on inspection. |
| Timeline | CPU coarse phases/jobs/waits; GPU queue stages/dependencies; scene/composition/present lineage; telemetry and diagnostic markers. Correlated time ranges only. Open the linked detailed CPU/external trace for deeper data. |
| CPU | Native phase/task aggregates, import/DDC and allocation summaries, with active-versus-wait evidence when available. Initially open linked Tracy captures for detailed zones, call stacks and locks; full native trace browsing is a separate integration choice. |
| GPU | Pass hierarchy, requested/effective plan, per-pass distributions, resources, barrier/dependency context, selected shader variant and optional counters. |
| Presentation | Scene completions, host presents, generated outputs and observed displays; pacing, dropped/not-observed frames, image freshness and software-correlated interaction latency. |
| Startup and transitions | Phase waterfall for launch, project open, first viewport, tab return, renderer/binding change, resize and FSR reconfiguration; first interactive/first scene/first observed display milestones. |
| Memory | CPU allocation/commit/working-set views and GPU heaps/resources/budgets/retirement, with owners and history. |
| Shaders and rays | PSO creation history, source/binary identity, instrumented ray statistics/heatmaps and links to RGA/RGP results. |
| Diagnostics | Validation/device-loss/import/shader messages linked to timeline/resources; requested/effective diagnostics and availability reasons. |
| Captures and comparison | Local sessions, raw series, exact workload/configuration differences, before/after distributions and matched quality artifacts. |
| Device and tools | Native caps, driver/package identities, supported telemetry/counters, tool versions, marker backend and qualification results. |

Controls should be short: `Record`, `Stop`, `Capture startup`, `Capture next frame`, `Arm spike capture`, `Compare`, `Open in tool`, `Export`. Capture actions are separate from recording settings. Use a compact status such as `Recording · CPU scopes + GPU stages`; do not show every implementation detail in ordinary viewport flows.

Borrow FrameGauge's local session history, retained spike context, selectable HUD and before/after workflow. Use worker-based export so stopping a capture does not freeze the editor. Spike context supports an investigation; it is not an automatic causal diagnosis. [FrameGauge][s-framegauge]

### Project Settings

Use concrete granular values with the existing left reset controls. No diagnostics quality profiles or inheritance layer.

| Category | Proposed settings |
| --- | --- |
| Collection | CPU coarse scopes, detailed trace backend/categories, GPU stage queries, marker backend, workload counters and instrumented shader selection. |
| History and recording | Summary-ring duration/byte cap, session file cap, sampling/detail, selected hosts/views, trigger thresholds and pre/post-trigger windows. |
| Device telemetry | Provider, individually enabled metrics, requested supported sampling interval, history and stale-sample policy. |
| Validation and failures | API layer, GPU validation, DRED components, dump retention/detail and symbol/artifact retention. Show restart requirement and effective support. |
| External tooling | Enabled capture adapters, counter selection/replay controls, permitted tool integration and explicit clock policy. |
| Display and budgets | HUD metrics, graph windows, target budgets, comparison/statistical definitions. Budgets annotate results and do not silently change renderer quality. |

Machine-specific paths, window layout and selected local session are editor preferences. They do not alter project rendering or measurement policy. A one-session capture command records its actual options in the manifest; it does not create a saved profile or rewrite project settings.

Startup tracing needs a bootstrap path before full project loading. Keep a minimal bounded early recorder, then record when project diagnostics settings become effective. Device-creation-only settings must be applied at their required lifecycle point and disclosed as requiring restart; do not pretend they applied live.

## 9. Session files, automation and comparisons

Use one local session directory with a versioned manifest, frame series, sparse events, telemetry, diagnostics and artifact index. Link optional `.tracy`, Perfetto, PIX, RGP/RMV/RGA, PresentMon, images and failure files by session identity and explicit anchors. Preserve each external artifact's native format/version; a link does not imply perfect cross-tool clock alignment.

The manifest records all comparability inputs: source/dirty state, executable/shader hashes, scene/assets, camera/units, selected project settings and Reference override, resolution/internal scale, sample/bounce/RNG/history state, present/frame-generation policy, adapter/driver/tool versions, validation/counter/marker states, background workload and power/thermal observations when available. Do not infer driver-package labels from a different version string.

Keep the existing schema-1 final-frame report readable. Introduce a new session schema and explicit migration/version checks. Export JSON/CSV plus a readable summary; optionally export native sparse timelines to Perfetto. Large artifact writes and report generation happen off the UI/render threads with bounded buffering and visible failure/truncation states.

Sessions and tool communication are local by default. Remote tracing or uploading a capture is an explicit action. Record redaction/export choices without changing the original measurement; source paths, object names and imported asset content can be part of a detailed artifact.

Headless tools should support deterministic workloads, warm-up/measurement windows, repeated interleaved comparisons, startup/transition scenarios and graceful partial reports. Names/CLI details are implementation work, not new supported commands claimed by this document.

Expose the same capability, session, frame, resource and comparison data to scripts and agents through stable structured output. An eventual local tool/MCP adapter should call these existing commands rather than inventing a second measurement path. Include data-quality flags and evidence links in machine-readable summaries so automated analysis cannot silently treat an unavailable counter or a correlated spike as an established cause.

Comparisons show raw series, median/tails with sample count, absolute and percentage deltas, and configuration differences. Reject or visibly qualify incompatible workloads. Match raw output for deterministic changes; for noisy/approximate methods include common samples/seeds or quality/error evidence at equal cost. Keep quality, correctness, validation and performance evidence distinct.

## 10. Qualification and overhead experiments

### Independent instrumentation experiments

| Experiment | Compare | Required observations |
| --- | --- | --- |
| Native collector | Compiled/disabled, enabled without HUD, HUD visible | CPU update/recording/waits, GPU stages, presentation, memory, dropped records and observer self-cost. |
| Markers | Off/on; PIX route; RGP fallback route | Actual names/hierarchy in both tools, CPU/GPU deltas and variance. |
| GPU queries | Off/on, different scope density, idle/resume | Query capacity/reuse, calibration behavior, resolution/variance and complete final-frame collection. |
| Detailed CPU trace | Disconnected/off, attached, stacks/scheduling enabled separately | Memory/time overhead, connection/startup behavior, capture limits and missed pre-trigger detail. |
| Telemetry | Off, PDH, ADLX at supported intervals | Poll duration, process/device scope, jitter, staleness and interference with frame pacing. |
| Counter capture | Native baseline, GPA single-pass, GPA replay | Device/driver stability, same inputs, clock policy, pass count, output identity and counter validity. |
| Validation | API layer, GPU validation, DRED components, shader validation independently | Correctness findings and cost; these runs stay out of ordinary speed claims. |
| Export/history | HUD hidden/visible, recording/draining/export | UI responsiveness, bounded memory/storage, file-write spikes and incomplete-session recovery. |

Use representative CPU-bound and GPU-bound work, not only an empty marker microbenchmark. Include matched warmed paths, fresh-process startup and renderer-transition captures. Preserve raw runs and interleave paired conditions. Report absolute overhead as well as percentages and variability; do not subtract a microbenchmark constant from every real frame.

Initial engineering target: basic summaries and coarse scopes should be unobtrusive enough for daily development, with a provisional goal below 1% median cost on representative workloads and no newly introduced recurring hitch. This is a target to test and revise, not a measured guarantee. Detailed traces/counters/validation have separate disclosed budgets.

### Workload matrix

| Workload | Why it belongs |
| --- | --- |
| Empty/idle editor, settled view and UI-only interaction | Collector/HUD baseline; final-result collection without new scene work; no fake zero-cost frames. |
| Cornell Reference and ordinary path lighting | Compare general/opaque variants, finite/continuous accumulation, sample budgets and reset causes. Include a medium/transmissive fixture that requires the general variant. |
| Larger textured/instanced scene | Culling, descriptors, uploads, extraction and BVH build/refit; Automatic/Bounded choices within their actual capacity. |
| Camera, transform, light and material edits | WYSIWYG freshness, queue pressure, temporal invalidation and software interaction latency. |
| Animation and detached windows | Raw/applied dt, active view scheduling and multiple host/swapchain attribution. |
| Terrain and sky changes | Workload changes, cache invalidation, resource/update cost and representative dynamic content. |
| PBRT/glTF/FBX/Blender import and warm reload | File/process/import/DDC/extraction/upload stages, errors and cache provenance; format qualification remains separate. |
| FSR upscaling/generation, resize and re-enable | Internal/output dimensions, generated lineage, presentation observation and context recreation. |
| Startup, first preview, tab return after reclamation, descriptor switch | PSO creation/read, renderer lifetime, GPU retirement, memory and time to useful interaction. |

Run dynamic scenarios with a defined camera/edit/animation sequence and fixed quality options. Repeated static captures do not establish real-time WYSIWYG performance. Do not delete driver caches or change system tuning as an incidental way to produce a cold run; declare the exact known cache condition.

### Acceptance cases

1. A plan/settings switch while GPU work is pending cannot change that work's reported identity.
2. The final finite PT frame is collected without submitting another scene frame; settled, closed and switched views publish once or report explicit cancellation/loss.
3. Failed/aborted recording is not attached to an unrelated later submission. Test errors after execution but before fence publication, and presentation/validation errors after a fence exists. Retain executed resources safely. Ring/query exhaustion is reported, not silently reused.
4. UI-only/overlay-only/reused-image work has correct scene lineage. Multiple hosts and regenerated swap chains do not collide.
5. GPU ticks/frequencies/calibrations survive long idle and recreation with explicit discontinuity handling; unknown correlation does not produce invented negative/precise latency.
6. GPU queue dependencies, CPU blocking/polling waits, OS descheduling, frame limiting and message idle are distinguishable when their source data exists.
7. Unsupported libraries/metrics, WARP and non-AMD adapters retain baseline diagnostics and explain unavailable optional features.
8. Telemetry identifies the rendering adapter, retains source cadence/age and survives clock discontinuity and library failure.
9. PIX/RGP markers appear as expected in captured evidence. API success alone is not the acceptance test.
10. GPA uses the required lifecycle, explicit no-clock-change policy, qualified driver and identical replay inputs; all normal error/cancel paths close resources.
11. Real-time edits/animation remain serviced during profiling and export; image age and applied animation dt expose stalls.
12. Frame-generation production and display observations remain distinct; unavailable frame classification is not guessed.
13. Startup captures begin early enough to explain initialization. An already-running warm editor is not a substitute for a startup capture.
14. Corrupt/incomplete/oversized session files fail clearly; unknown future schemas do not silently reinterpret units.
15. Counter/marker/validation/HUD overhead is measured independently, with raw results and exact versions retained.
16. Starting, stopping or reconnecting detailed tracing mid-scope preserves cut/incomplete spans and actual coverage. A pre-trigger history claim includes only data that was genuinely being recorded.

## 11. Implementation sequence

Stages are dependency-ordered proposals, not newly created assignments, estimates or release commitments.

| Stage | Concrete deliverable | Exit evidence |
| --- | --- | --- |
| 1. Trustworthy records | Immutable render metadata, actual-submission association, independent completion collection, corrected labels/status/age. | Pending switches, final finite frame, closing view, UI-only and canceled-recording tests. Preserve synchronous capture results. |
| 2. Startup and CPU phases | Early bounded recorder, named CPU/work/wait/PSO scopes, frame lineage, detailed CPU backend prototype. | Captured cold/warm launch, first preview, tab return and descriptor switch; execution versus waits qualified with PIX/WPA where needed. |
| 3. GPU markers and timelines | Stable marker vocabulary, queue calibration, full host/scene scope separation, tested PIX/RGP backend. | Actual captures on the 5700XT and instrumentation/stability A/B results. |
| 4. Native Diagnostics and sessions | HUD, Overview/Timeline/Startup, local history, series/export, trigger recorder and comparisons. | Usable capture-to-investigation workflow, bounded recording/export, measured overhead and WYSIWYG scenarios. |
| 5. Resources and presentation | Allocation/retirement views, process/system signal separation, PresentMon association, FSR lineage. | Matched multi-window and generation evidence, no invented scanout/latency, memory totals with clear ownership. |
| 6. AMD adapters and shader analysis | Qualified ADLX packaging/runtime, optional AGS benefit, GPA worker/replay, linked RGA/RGP artifacts. | Per-device availability, supported counter sessions, clock policy, replay and driver tests. Unsupported routes remain optional. |
| 7. Deeper diagnostics | Instrumented ray variants, shader validation, failure bundles, optional dump routes, CPU allocation/detail expansion. | Correctness/overhead captures and real investigations supported by the suite. |
| 8. Regression workflow | Named Lab workloads, automated comparable runs, artifact identities, quality evidence and trend reports. | Repeatable before/after results with known variance; local hardware execution and lightweight reporting. |

The highest-value first investigation after stages 1–3 is the Cornell general/opaque shader pair, followed by renderer construction and tab/policy switching. The former needs GPU hardware evidence; the latter needs CPU scopes, scheduling/I/O evidence and queue-wait attribution.

## 12. Decisions and unresolved qualification

| Decision | Recommended choice | Alternative and tradeoff |
| --- | --- | --- |
| Ownership | Engine owns semantics, state correlation and TajsUI experience; libraries own specialized collection/analysis. | A complete custom profiler duplicates sampling, symbolization and tool maintenance before it answers current questions. |
| Detailed CPU trace backend | Tracy client initially for immediate deep analysis; native summary UI stays independent. | Perfetto SDK/Trace Processor is preferable if complete native trace browsing is required immediately, at the cost of more UI/query integration. Select one primary backend before implementing that stage. |
| AMD counter lifecycle | Dedicated replay worker controlled from the editor. | In-process GPA needs initialization before queues or an explicit restart, with measured baseline cost. |
| ADLX distribution | Optional local adapter evaluation; settle actual SDK packaging terms before publication. | Ship a permitted adapter package once terms are resolved; keeping it external remains an option. |
| Presentation | External PresentMon capture first, linked by engine identities. | Service API can support richer live UI later but adds an installed matching service/runtime dependency. |
| Always-on detail | Bounded summaries/coarse history, independently selectable detailed collectors. | Detailed tracing from process start provides more context but needs explicitly controlled memory, time and overhead. |

Still unmeasured: actual ADLX metrics/cost, driver-package mapping and GPA qualification, counter availability, native/fallback RGP marker visibility, timestamp/calibration stability, external tool compatibility with this Slang/FSR build, observation of generated frames, and the precise hardware mechanism behind path specialization. No part of this document promotes those unknowns to supported features.

## Sources

Repository evidence is linked at the audited revision above. External sources were checked on December 9, 2026; record selected versions again when implementing or qualifying a backend.

[s-d3d-timing]: https://learn.microsoft.com/en-us/windows/win32/direct3d12/timing
[s-amd-tools]: https://gpuopen.com/tools/
[s-pix-events]: https://github.com/microsoft/PixEvents
[s-pix-capture]: https://learn.microsoft.com/en-us/windows/pix/get-started/programmatic-capture
[s-pix-timing]: https://devblogs.microsoft.com/pix/timing-captures-new/
[s-pix-gpu]: https://devblogs.microsoft.com/pix/gpu-captures/
[s-rgp]: https://gpuopen.com/rgp/
[s-rgp-repo]: https://github.com/GPUOpen-Tools/radeon_gpu_profiler
[s-rga]: https://gpuopen.com/rga/
[s-rmv]: https://gpuopen.com/rmv/
[s-adlx]: https://github.com/GPUOpen-LibrariesAndSDKs/ADLX
[s-adlx-license]: https://github.com/GPUOpen-LibrariesAndSDKs/ADLX/blob/main/ADLX%20SDK%20License%20Agreement.pdf
[s-adlx-monitor]: https://github.com/GPUOpen-LibrariesAndSDKs/ADLX/blob/main/SDK/Include/IPerformanceMonitoring.h
[s-adlx-system]: https://github.com/GPUOpen-LibrariesAndSDKs/ADLX/blob/main/SDK/Include/ISystem2.h
[s-gpa]: https://gpuopen.com/gpuperfapi/
[s-gpa-readme]: https://github.com/GPUOpen-Tools/gpu_performance_api/blob/master/README.md
[s-gpa-usage]: https://gpuopen.com/manuals/gpu_performance_api_manual/usage/
[s-gpa-types]: https://github.com/GPUOpen-Tools/gpu_performance_api/blob/master/include/gpu_performance_api/gpu_perf_api_types.h
[s-gpa-sample]: https://gpuopen.com/manuals/gpu_performance_api_manual/api_functions/gpa_beginsample/
[s-ags]: https://github.com/GPUOpen-LibrariesAndSDKs/AGS_SDK
[s-rgp-markers]: https://gpuopen.com/manuals/rgp_manual/user_debug_markers/
[s-amd-agility]: https://gpuopen.com/learn/amd-directx12-agility-sdk-october-2026/
[s-tracy]: https://github.com/wolfpld/tracy
[s-tracy-manual]: https://github.com/wolfpld/tracy/blob/master/manual/tracy.tex
[s-perfetto-sdk]: https://perfetto.dev/docs/instrumentation/tracing-sdk
[s-perfetto-export]: https://perfetto.dev/docs/getting-started/converting
[s-perfetto-processor]: https://perfetto.dev/docs/analysis/trace-processor
[s-presentmon]: https://github.com/GameTechDev/PresentMon
[s-presentmon-service]: https://github.com/GameTechDev/PresentMon/blob/main/README-Service.md
[s-wpa]: https://learn.microsoft.com/en-us/windows-hardware/test/wpt/cpu-analysis
[s-uprof-support]: https://docs.amd.com/r/en-US/63856-uProf-release-notes/2.-Supported-Processors
[s-uprof-limits]: https://docs.amd.com/r/en-US/63856-uProf-release-notes/CPU-Profiling
[s-framegauge]: https://github.com/FN1p/FrameGauge
[s-lab-notes]: https://github.com/amd/amd-lab-notes/blob/release/README.md
[s-lab-registers]: https://github.com/amd/amd-lab-notes/blob/release/register-pressure/README.md
[s-ryzen]: https://gpuopen.com/learn/ryzen-performance/
[s-resource-optimizer]: https://github.com/amd/resource-optimizer
[s-dred]: https://learn.microsoft.com/en-us/windows/win32/direct3d12/use-dred
[s-gbv]: https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-d3d12-debug-layer-gpu-based-validation
[s-gpu-reshape]: https://gpuopen.com/gpu-reshape/
[s-rgd]: https://gpuopen.com/manuals/rgd_manual/
[s-rra]: https://gpuopen.com/radeon-raytracing-analyzer/
[s-dxdmp]: https://devblogs.microsoft.com/directx/directx-dump-files-are-now-released/
