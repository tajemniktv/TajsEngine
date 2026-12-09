# Live diagnostics validation — 9 December 2026

## Recorded outcome

**The native development build, eleven selected CPU CTests and the hardware GPU
diagnostic contract fixture passed.** The Diagnostics UI workflow completed with
21 verified screenshots and two complete captures. Sixteen controlled Cornell
runs passed capture-coverage, workload-identity and exact-image checks. They
measured selected GPU instrumentation costs and identified substantial synchronous
pipeline-creation time during the first observed startup. These are observations
from one device/driver, not a general rendering speedup or editor frame-budget
claim. [Evidence locations](#evidence-locations) identifies the retained artifacts.

PIX and RGP produced native captures after the earlier failed attempts. PIX's
engine queue exposes named scopes, correlation IDs and verified nesting. RGP's
trace opens with API events, but named engine markers were not visible in the
inspected user-event view. ADLX returned live supported metrics. PresentMon's
retained CSV now imports its actual display-status columns correctly. FSR output
recording and native Present joins passed, while sustained interpolation and
generated display lineage remain unqualified. GPUPerfAPI was deliberately
rejected as unqualified before counter collection.

The [earlier CPU-only checkpoint](diagnostics-validation.md) retains the strict
Tracy/native recorder probe, process-dump tests and static-analysis evidence.
Operating instructions are in [Diagnostics and profiling](diagnostics.md), and
the intended broader suite is in the [diagnostics plan](profiling-diagnostics-plan.md).

## Environment and provenance

| Field | Recorded value and scope |
| --- | --- |
| Build | Windows `cmake-build-clang-development`, `RelWithDebInfo`, D3D12 hardware adapter. |
| Adapter | AMD Radeon RX 5700 XT; vendor `1002`, device `731f`, subsystem `e4101da2`, revision `193`. |
| Native driver version | `32.0.21045.29003`, read through the selected adapter. |
| AMD software package | `26.11.2`, from the separate AGS information query retained in the earlier checkpoint. |
| Native CPU clock | QPC; frequency **10,000,000 ticks/s** in the inspected sessions. GPU queue ticks retain their own frequencies. |
| Observer-study source identity | Manifest revision `40756aa3c11f620e3ac852289271be40804d4382`, with `source_dirty=true`; the exact executable/shader hashes below identify the tested working build. |
| External tools used | Tracy 0.15 from the earlier CPU probe; Microsoft PIX `2612.02`; Radeon Developer Panel `3.5.1`. Installation is not itself capture qualification. |
| Background declaration for observer study | User declared the GPU free; no concurrent engine/tool job was launched for the 16 runs. Driver and disk caches were retained, without flushing or clock tuning. |

The observer-study executable SHA-256 is
`7288b9f49b1e3792e58698e42c2fde34f3592a95e6777a792a36d5841e0a777d`.
Its shader-tree SHA-256 is
`0b89399d0c301bc53e84239b3947c384e0d5817bc69d7b682f2f390add17bf95`.
These hashes apply to that study; later builds or merged source revisions do not
inherit its measurements merely because they share a branch name.

## Native contracts and automated checks

The final native CPU selection passed **11/11** in `ctest-resume.log`:
`diagnostics.core`, `diagnostics.submission`, `diagnostics.timestamps`,
`diagnostics.platform`, `diagnostics.external_tools`,
`diagnostics.capture_analysis`, `diagnostics.overhead_study`,
`core.log_history`, `scene.project_authoring_session`,
`settings.typed_scopes`, and `editor.document_views`.
The Python external-tool suite contains **26 passing contracts**. The
capture-analysis and observer-study suites separately contain **5/5** and
**9/9** passing CPU contracts. These Python cases are contained in their CTests,
not additional native CTest cases.

The full development build passed after the final fixes. Its second incremental
build ran the source-identity checker without recompilation or relinking. A
separate CMake/Ninja/clang-cl fixture passed 16 provenance cases, including clean,
dirty, tracked/untracked/staged changes, commit changes without reconfiguration,
linked worktrees, missing Git metadata, and stable unchanged builds. The generated
header refreshes before compilation and rewrites only when its contents change.

The resumed review fixed document capture triggers accepting background thumbnail
completions (`view_id == 0`). The document-view contract now verifies that those
completions remain in raw history but cannot select or stop a document capture;
main host zero remains valid.

Pinned clang-format checked **44 touched C++ files with zero failures**. The
earlier full clang-tidy pass covered **245 translation units with zero failed
units/compiler errors**. The final focused pass covered the three changed
consumers/tests with zero failed units/compiler errors and 122 advisory findings
counted per translation unit. These are not zero-warning claims.

The [hardware diagnostic fixture](../tests/graphics_runtime_diagnostics.cpp)
completed with `adapter=hardware api_validation=1 gpu_validation=0`. This is a
run with D3D12 API validation enabled, **not GPU-based validation**. It exercised:

- Actual GPU timestamps, valid adjacent intervals, query-capacity rejection,
  query-count overflow rejection, and disabled-query `NotRecorded` results.
- Three deliberately delayed submissions retaining their original camera, view,
  settings, sample and fence identities, including final settled completion
  without another Scene submission and delivery while the owner closes.
- Immutable completed packets across query-slot reuse and timestamp toggling.
- Canceled recording, one-time terminal publication, and fence-to-submission
  mapping. The post-execution error case injects failure metadata after real
  execution; it does not induce a physical driver reset or an actual DXGI
  `Present` failure.
- Effective marker enable/disable behavior and resource-event policy changes.
  Marker emission in this fixture alone does not establish visibility in PIX/RGP.
- Ray-counter overflow/error reporting, reset, high-water and readback behavior.

Four software-ray variants produced **exactly equal, finite, nonblack linear
images** with and without shader counters. The fixture used 24×16 pixels, four
samples per pixel, two bounces and one finite point light:

| Binding route | Transport | Maximum component difference | Sample counter | Traversal-query counter |
| --- | --- | ---: | ---: | ---: |
| Automatic, actual bindless shader | Opaque vacuum | **0** | 1536 | 1746 |
| Automatic, actual bindless shader | Optical media | **0** | 1536 | 2168 |
| Forced bounded shader | Opaque vacuum | **0** | 1536 | 1746 |
| Forced bounded shader | Optical media | **0** | 1536 | 2168 |

The opaque image had 1152 positive RGB components and the optical image 189;
equality was not obtained from two empty black outputs. Counters were explicitly
instrumented, non-overflowing and assigned a different semantic settings identity
from the ordinary shader. These small fixtures qualify the tested diagnostic
paths; they do not establish renderer correctness for every material or import.

## Startup and warmed frame time are different costs

The initial Cornell smoke completed eight 320×240 Scene frames at three bounces,
accumulating samples 0→8. All eight GPU results were valid; the session was
complete and untruncated with no losses. External process duration was **33.11 s**,
while the recorded Scene GPU pass sums totaled **87.14235 ms**.

The dominant recorded startup scope was `Renderer.Pipelines.CreateAll` at
**31,709.349 ms**. Its largest nested pipeline creations were:

| Nested pipeline-creation scope | Inclusive wall time |
| --- | ---: |
| Software reference pipeline | 19,534.981 ms |
| Diffuse probe pipeline | 5,522.889 ms |
| Opaque software reference pipeline | 4,457.909 ms |
| Hybrid reflection pipeline | 2,130.752 ms |

The parent scope, graphics-creation wrappers and individual creation calls are
nested and must not be added together. The ten explicit CPU fence waits totaled
**89.007 ms**, with a maximum of **15.051 ms**, and were nested inside retirement
and submission scopes. They remain waits, not useful CPU execution.

This places the observed long startup inside synchronous pipeline creation.
The scopes include driver execution, blocking and descheduling; they do not by
themselves establish the driver's internal compilation/cache mechanism. Nor does
this startup result establish a regression in the warmed path tracer.

The first later counter-enabled process took **23.2965034 s**. It spent
**21,763.1079 ms** in `Ray.Diagnostics.CreatePipelines`, nested within
`Renderer.Prepare`; ordinary `Renderer.Pipelines.CreateAll` took only
**59.3259 ms** in that same run. Subsequent instrumented-pipeline creation took
**10.1239, 9.9413 and 10.3115 ms**. That is consistent with warmed caches, but no
cache flush or driver-internal trace was used to prove the mechanism.

## Sixteen-run instrumentation-cost study

The study used four isolated, immutable copies of the same Cornell project,
**320×240**, **64 samples per pixel**, **three bounces**, one sample per Scene
frame, and exact linear PFM output. Four repetitions rotated the case order:
control → markers off → timestamps off → ray counters, with a different case
first in each repetition. Every run used a fresh process, the same executable
and shaders, retained caches and disconnected Tracy. FSR and frame generation
were not active in this path-reference workload.

The control enabled native CPU scopes, sparse events, observer-cost measurement,
GPU timestamps and GPU markers, with ray counters disabled. Each other case
changed exactly one flag: `gpu_markers=false`, `gpu_timestamps=false`, or
`ray_counters=true`. Other project and diagnostic settings remained equal.

All **16 processes exited 0**. Every session retained all 64 consecutive Scene
records with no collection loss, incomplete marker or pending final reservation.
The analyzer verified executable/shader identity, one static rendering population,
actual timestamp/instrumented-shader status, exact captured workload identity,
and the native hashes of the retained project copies. A separate content digest
removed only the `.tproject` `diagnostics_settings` object and proved the remaining
render content equal across cases. That normalization is specific to this study;
normal session comparison remains strict about diagnostic settings.

All 16 final PFMs had SHA-256
`f9b00c62a5a0da1acb4b81ef4bef5cfa7bed31d7fe74dfaee10206fa3650ad6d`.
The 12 timestamp-enabled sessions additionally passed the capture analyzer's
lineage, raw GPU tick/frequency, per-frame pass-sum, extent and sample checks
over all 64 frames. The four timestamp-disabled sessions correctly reported
`NotRecorded`, with no GPU time substituted from another frame or treated as zero.

The first **eight Scene frames** of each run were excluded from warmed series,
leaving **56 observations per run**. Medians use nearest-rank p50, including the
lower central observation for an even population, consistently with the native
session analyzer. Ranges below span the four per-run medians:

| Condition | CPU recording median range | Scene GPU pass median range | Process-duration range, including startup |
| --- | ---: | ---: | ---: |
| Control | 22.9–31.1 µs | 10.16204–10.19656 ms | 1.396754–1.444573 s |
| Markers off | 23.0–25.5 µs | 10.17416–10.19760 ms | 1.401317–1.495816 s |
| Timestamps off | 22.4–25.0 µs | **Unavailable** | 1.398917–1.455278 s |
| Ray counters | 28.1–31.0 µs | 11.41112–11.46456 ms | 1.518285–23.296503 s |

The four matched ray-counter GPU deltas were **+12.09% to +12.55%**. Marker GPU
deltas ranged from **−0.192% to +0.350%**, with mixed signs. The CPU differences
are small in absolute time and vary between runs. Four repetitions do not
establish statistical significance, zero marker cost, or an exact timestamp cost.
The counter case's first long startup is retained explicitly; it is not folded
into a GPU frame-time figure or silently discarded from process-duration data.

CPU recording wall time, GPU pass intervals, explicit CPU waits and whole-process
duration are separate signals. Scene GPU pass sums do not include every queue gap,
editor composition or physical display interval. No presentation-rate inference
follows from this offscreen study. Because native collection stayed active in
every condition, **total native-recorder overhead and connected Tracy cost remain
unmeasured**. The report deliberately sets `normal_regression_comparable=false`.

Reproduce the read-only analysis after copying the sources to the native checkout:

```powershell
python tools/profiling/overhead_study.py `
  "E:\dev\TajsEngine\.codex\temp\diagnostics-live-20261209\observer-cost-1\runs.json" `
  --warmup 8 --samples 64 `
  --output "E:\dev\TajsEngine\.codex\temp\diagnostics-live-20261209\observer-cost-1\analysis.json"
```

The output must be a new path. This command launches no engine, GPU test or
external profiler. [Analyzer contracts](../tests/python/diagnostics_overhead_study.py)
cover unavailable GPU durations, changed images/projects, unintended policy
differences, control drift, failed processes, Tracy reconnection and native hash
ordering. The [capture analyzer](../tools/profiling/analyze_capture.py) separately
checks timing/lineage and reports inclusive versus recorded-child-exclusive CPU
wall scopes; it does not claim sampled CPU busy time.

## Editor and telemetry evidence

The ordinary editor control completed with exit 0. The acknowledgment-based
native Diagnostics workflow subsequently **passed** in `ui-6/report.json`,
retaining **21 independently hash-verified client screenshots**, 199 semantic
log events and its final completion record. It covers Freeze/Resume while live
collection progresses, frame selection/pages, settings/reset/Undo/Redo/persistence,
HUD changes with Diagnostics closed, recording across close/reopen, the next
completed Scene after a settled view, and switching to a second Scene and back.
Authored level files were unchanged.

The manual capture retained **116 frame records, two Scene records and 2,258
events**; the next-frame capture retained **54 frame records, one Scene record
and 1,074 events**. Both were complete, with zero dropped events/frames, pending
reservations or truncation. Their executable SHA-256 is
`7637339ae3ba025e73639803bd31c64527456f1854ccf73ce70453504624acc1`.

The resumed build passed the same workflow again in **`ui-8/report.json`**:
21 hash-verified screenshots, 199 semantic events and unchanged authored levels.
Its manual session retained **117 frames, two Scenes and 2,276 events**; its
next-frame session retained **50 frames, one Scene and 1,014 events**, with zero
loss, pending publication or truncation. This run uses the later
`f3ae6c73a3839ba24f7da134cc1655cafb530146efcc4a38d371fa5badb90e90`
executable.

The intervening `ui-7` attempt was rejected before accepting any screenshots
because another window obscured the editor. The `ui-8` qualification wrapper
activates only each PID-verified target; one capture also required temporary
topmost placement, restored immediately after capture. All nine ownership/
visibility probes still had to pass. The original source harness and semantic
assertions were unchanged.

The earlier `ui-3` run remains a failed harness attempt: its final screenshot
lost the window handle after the editor exited. The later success does not
rewrite that earlier result. Screenshot acknowledgments now keep the test
window alive until capture ownership and visibility are verified.

ADLX was enabled with a **500 ms** sampling interval in that live UI run. Seven
of ten metric rows returned actual supported readings: GPU utilization, GPU and
memory clocks, temperature, hotspot temperature, GPU power and GPU memory. Board
power was unsupported; fan and voltage were disabled. This establishes live
provider availability for those requested metrics on this adapter. It does not
qualify every ADLX feature, all polling intervals, long-run stability or exact
cross-clock alignment. ADLX values are device telemetry, not per-pass counters
or presentation timing.

## FSR and PresentMon evidence

The original FSR interaction workflow passed across camera movement, popup
interaction, resize, disable and re-enable. Its complete session retained **31
Scene records, 71 Present records and 9,297 events**, including **26 recorded SDK
output events** joined to their enclosing native proxy Present calls. No drops,
pending reservations or truncation occurred; outputs spanned swapchain generations
2, 3 and 4.

All 26 output events carried previous-source image zero. An additional run on the
resumed build appended **96 consecutive camera-step operations**. The editor
workflow exited successfully, retaining **80 Scene records, 169 Presents and
20,644 events** overall. The appended segment contained **49 Scene/output/Present
joins**, **96 Disable scopes**, and **zero nonreset previous-source joins**.
Its stricter continuity qualifier correctly exited 1 with `status=unqualified`;
a successful workflow exit does not override that result.

This exposes the existing reset policy under scripted scheduling. The script
waits for a Present between commands and can force UI-only presentations even
without explicit wait commands. The relevant prepare/stop/frame-ID rules and
caller scheduling were compared with main revision
`4737ed32cc270cd32b0f6903d1ec4858fb730bbb`; they predate this profiler PR.
No change to the provider's temporal-history policy was made to force a pass.
Ordinary unscripted interpolation and generated display remain unqualified;
these observations do not establish a profiler-induced regression.

A separate PresentMon 2.6.1 capture exited 0 and retained **95 CSV rows**.
The initial importer overlooked the installed provider's `MsUntilDisplayed`
column. The corrected importer and focused contracts now recognize both that
schema and `DisplayedTime`, preserving their separate units/semantics and the
original raw columns. Fresh reanalysis found **80 observed display statuses and
15 provider-reported not-displayed statuses**. All 95 frame-type strings were
`Application`. All 95 host associations remain unmatched because no validated
process/swapchain lifetime anchors were supplied.

`MsBetweenDisplayChange` describes the preceding displayed frame, not the
current frame's status or an absolute scanout timestamp. See the
[provider's column definitions](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md).
The first displayed observation can have no preceding interval. No generated
frame classification, native Scene association, physical FPS increase or exact
display latency correlation is inferred.

Fresh reanalysis is in `fsr-1/PresentMon/reimport-current-schema.json` and
`imported-present-current-schema.json`. The original reports retain their
historical all-unavailable interpretation. The source CSV SHA-256 is
`0237922a6a8505c33dee04e20452391ff5a05c4848aa46a65bb1ce19715581eb`.

The sustained run and the later PIX capture use executable SHA-256
`f3ae6c73a3839ba24f7da134cc1655cafb530146efcc4a38d371fa5badb90e90`.
CPU checks were allowed to run concurrently with this behavioral qualification;
its timing is not a performance benchmark.

## External tools and remaining qualification

| Area | Evidence at this checkpoint | Remaining qualification |
| --- | --- | --- |
| PIX | The single owning launch/capture session succeeded: `pix-moving-6/cornell.wpix`, **4,352,203 bytes**, replay image and native event CSV. Engine-queue marker decoding, IDs and nesting passed native export and visual inspection. | Hardware counters and detailed timing analysis were not requested or qualified by this capture. |
| RGP / RDP | `rgp-moving-1/cornell.rgp`, **7,605,654 bytes**, captured after Scene readiness and camera motion. Tool/editor exited 0; all 120 scripted moves completed. RGP 2.7.1.13 opened the trace and displayed API events. RDP logged peak-clock selection and restoration; this is not baseline timing. | User-event grouping and explicit engine-marker searches did not expose named engine scopes in this trace. Marker visibility remains unqualified. The older `rgp-smoke-2` crash is retained; the later success does not establish its cause or universal stability. |
| GPUPerfAPI | The worker correctly wrote a structured rejection report into a new nested output directory. No GPUPerfAPI counter calls were made. | Device/driver qualification, enumeration, sampled values and multipass replay remain unqualified. |
| PresentMon / FSR | Live SDK output/native Present joins and a real 95-row provider capture were exercised; current-schema reanalysis reports 80 observed displays. | Sustained nonreset interpolation, validated native host/Scene/display association and generated-frame display classification remain unqualified, as detailed above. |
| RGA / RMV / GPU Reshape / WPA / uProf | Explicit launch paths and documented roles exist. | No successful new capture or analysis by these tools is established by this window. |
| CPU and memory profiling | Native scope/Tracy recording, process totals and resource events have scoped evidence. | OS sampling/wait attribution, a complete CPU allocation-by-callsite ledger and physical residency analysis are not claimed. |
| Failure diagnostics | Earlier bounded bundles and manual process-dump fixtures passed. | No deliberate GPU reset, real DRED fault qualification or automatic external crash monitor was exercised. |
| Broader renderer workloads | The controlled Cornell and small ray fixtures passed their stated checks. | Import, terrain/sky, animation, larger multi-window workloads, renderer switching and sustained WYSIWYG latency budgets still need their own named measurements. |

The PIX engine queue's full context name is
`Graphics Queue 1 (Direct graphics queue)`; the default queue is
`AMD FSR PresentQueue`. Exporting the full engine context produced **5,532 rows**,
including eight `GPU.Submission.Envelope`, eight `UI.Composition.Complete`,
three `Renderer.Scene`, and three each of culling, surfaces, visibility,
lighting and preview markers. Scene/UI scopes nest beneath submission envelopes
with recorded correlation IDs. The CSV export succeeded with GPU plugins disabled
and no hardware counters requested. The shorter source queue name alone caused
the earlier `No context` error.

The [GPUPerfAPI README](https://github.com/GPUOpen-Tools/gpu_performance_api/blob/master/README.md)
documents an RX 5000 TDR issue on Adrenalin versions newer than 25.9.1. The
separate clock-mode fix in 26.7.1 does not remove that notice. AMD software 26.11.2
therefore does not qualify this RX 5700 XT for counter collection by version
alone. A worker subprocess does not isolate a device reset. This GPA restriction
is separate from the observed RGP capture failure; one is not evidence of the
other's cause.

The inspected [PR187 check snapshot](https://github.com/tajemniktv/TajsEngine/pull/187/checks)
reported CodeQL, Cubic and Semgrep passing; Codacy required action, and CodeScene
and Sonar reported failures in the known quality/style scope. This is not an
all-green CI claim. The final PR check state is reported separately for the delivered commit after
reconciling the planning document from main; this historical snapshot must not be
presented as the delivered commit's status. The historical CPU-only
static-analysis warning counts remain available in the earlier validation record.

## Evidence locations

Native artifacts for this later window live under:

```text
E:\dev\TajsEngine\.codex\temp\diagnostics-live-20261209\
```

| Evidence | Path relative to that root |
| --- | --- |
| Native configuration and builds | `configure-live.log`, `build-live.log`, `build-editor.log`, `build-gpu-runtime-2.log` |
| Native CPU tests | `ctest-live.log` (8), `ctest-final-live.log` (10), `ctest-resume.log` (11) |
| Hardware timestamp/lifecycle/ray contracts | `gpu-runtime-2.log` (UTF-16 text); the prior `gpu-runtime.log` is retained separately. |
| Initial eight-sample Cornell smoke | `smoke/session/session.json`, `smoke/capture.json`, `smoke/images/`, `smoke.log` |
| Sixteen-run study commands, exits, wall durations and PFM hashes | `observer-cost-1/runs.json` |
| Study native sessions and linear images | `observer-cost-1/<repeat>-<case>/session/session.json` and `images/Cornell-path-reference.pfm` |
| Immutable study project copies | `observer-cost-1/Projects/<case>/` |
| Ordinary editor control | `editor-control/editor.log` |
| Completed UI workflows | `ui-6/report.json`, `ui-8/report.json`, their screenshots and `Profile/Programs/TajemnikTV/TajsEngine/captures/` sessions |
| Earlier failed UI harnesses | `ui-3/report.json` (exit race), `ui-7/report.json` (occlusion); `ui_focus_review.py` records the later focus-assistance wrapper |
| Basic PIX artifact, replay image and first event list | `pix-smoke/cornell.wpix`, `pix-smoke/capture.png`, `pix-smoke/events.csv`, `pix-smoke/pixtool*.log` |
| Successful moving PIX capture and named markers | `pix-moving-6/result.json`, `cornell.wpix`, `events-engine.csv`, `marker-visibility.json`, `pix-engine-markers-client.png` and native logs |
| Earlier PIX attempts | `pix-moving-1` through `pix-moving-5`, including explicit PIXTOOL17 attach rejections |
| Successful RGP capture and marker inspection | `rgp-moving-1/result.json`, `cornell.rgp`, `tool.log`, `marker-visibility.json`, `user-events-client.png` |
| Earlier RGP frame-8 failure | `rgp-smoke-2/result.json`, `editor.log`, `rdp.log`; no capture artifact |
| Explicit unqualified GPA rejection | `worker-rejected/nested/report.json` |
| FSR workflow and native Present joins | `fsr-1/fsr-diagnostics.json`, `fsr-1/DiagnosticsSession/session.json` |
| Sustained FSR qualification (unqualified) | `fsr-sustained-1/sustained-lineage.json` and its native session/logs |
| PresentMon provider capture and corrected reanalysis | `fsr-1/PresentMon/`, including `reimport-current-schema.json` |
| Resumed full/no-change builds and formatting | `configure-resume.log`, `build-resume.log`, `build-resume-nochange.log`, `format-resume.log` |
| Full and final focused static analysis | `analysis-live/summary.json`, `analysis-resume/summary.json` |
| Build-identity integration fixture | `build identity 4jawdzli/verification.json` |

These files are local validation evidence rather than distributed source files.
Failed attempts and original executable identities remain preserved. A later
successful run does not rewrite an earlier failure or qualify an unmeasured
provider path.
