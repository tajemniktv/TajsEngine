# Diagnostics review follow-up

Review baseline: PR #187 at `45ca32347e9f8bd55d7f01385f842dc780b96a16`, 9 December 2026.
This follow-up verifies the open review findings against that revision and fixes the remaining
concrete problems. It does not reinterpret the historical timing and external-tool qualifications
in [live validation](diagnostics-live-validation.md) as measurements of the follow-up executable.

## Correctness changes

| Area | Result |
| --- | --- |
| Settings identity | Scene frame summaries preserve the host's `context.settings_revision` and separately export the effective `render_settings_identity`. Strict comparisons retain detection of changed render options even when the host revision is zero. |
| Document selection | The completed-frame selector, capture context and frame menu use the same host/view filter and exclude background thumbnails (`view_id == 0`). Document asset previews remain inspectable under their own view identities. Raw history retains their evidence. |
| Retained-history loss | Exported dropped-event/frame counts include overwritten history, staging losses and additional export-limit trimming. Pending publication still makes coverage incomplete. Startup exports retain historical-workload qualifications. |
| Capture list | Only visible catalog rows and adjacent overscan rows construct UI widgets; the full scroll extent and stable catalog-index selection remain available. |
| HUD | Completed scene timing is retained independently of HUD visibility. Showing it after a settled frame does not require another render. |
| Submission failures | `fail(SubmissionError::None, code)` is ignored. A real first failure remains authoritative. |
| Probe | The CPU qualification probe requires successful native-clock installation and uses a wide Windows entry point for Unicode output paths. |
| Workload input | The regression runner rejects non-object configuration/workload entries and invalid typed bounds/flags as input errors, before creating outputs or launching workloads. |
| Capture location | Failure to establish the private profile capture path leaves capture/export actions explicitly unavailable. It no longer falls back to a common temporary directory or a relative working-directory path. Telemetry remains independent. |
| Ownership | Session, update, render-completion, AGS and counter-worker lifetime guards cannot be copied. These are preventive lifetime guarantees; no accidental-copy crash was reproduced. |
| Scope classification | Recurring inactive-view retirement is an Editor scope, rather than a Startup scope. |

The review also motivated focused extraction of diagnostics option parsing, standalone commands and
CLI manifest construction, graphics/telemetry policy application, and retained-history preparation.
These retain the existing subsystem ownership. The retained-history conversion is tested without
constructing a GPU device. Direct standard-library includes were added to the diagnostics header.

## Capture format and comparison compatibility

`render_settings_identity` is an optional additional frame field in session schema version 1.
The renderer's existing hash function guarantees a nonzero result. The updated reader accepts old
artifacts with the field absent, and the writer does not fabricate it for those records. Explicit
zero, noninteger values and unknown fields are rejected. In-memory zero means absent, not a
successful settings identity.

Older readers that require the original exact field set will reject new extended records. This is
intentional fail-closed behavior. Updated native and Python analysis paths reject mixed old/new
scene-field semantics instead of treating the old hash-valued `settings_revision` as an editor
revision. Both local revision changes and effective option changes within a capture are checked.
Historical all-legacy artifacts remain readable and analyzable without being rewritten.

## Findings already addressed in the validation commit

The open comments were checked against current code; the following fixes already existed before
this follow-up:

- Native fence waits join through recorded fence/queue/submission mappings. Resource retirement
  joins to terminal submission/fence evidence, independently of final COM release.
- Direct shadow-map and depth-pyramid allocations call resource tracking.
- GPU marker owners are noncopyable; Present records persist vsync/proxy information; device-removal
  HRESULT payloads preserve their unsigned 32-bit bits.
- ADLX clock discontinuity and uncertainty are exported and shown. Frozen shader-counter requests
  come from the selected completed frame. Process page faults are observable.
- Thumbnail completion cannot satisfy the Next-frame trigger. The follow-up closes the remaining
  menu and initial capture-context paths.
- CLI pre-trigger length uses recorder policy instead of an unconditional ten-minute override.
- Recovery permits syntactically valid incomplete sessions while retaining their incomplete state.
- Tracy sources require the pinned clean Git checkout. Missing artifact inputs clear derived hashes.
- Regression runs reject incomplete/truncated/lossy sessions and pending final publication.
- Aggregate manifest text is bounded before export, with an additional written-header size check.

## Static-analysis triage

The SonarQube report inspected here was explicitly for `40756aa3c11f620e3ac852289271be40804d4382`,
analysed at 02:43 UTC on 9 December, not for the review baseline. Its 575 open findings comprise
551 code smells, 18 bugs and 6 vulnerabilities. Those labels are scanner classifications.

| Finding family | Assessment |
| --- | --- |
| SonarQube common-temp capture fallback | Addressed by the explicit unavailable-capture state above. |
| SonarQube resource-owner copy suggestions | Noncopyable guards added at the concrete ownership sites. Existing call sites did not copy them. |
| SonarQube `LARGE_INTEGER::QuadPart` warnings | No replacement justified. These are native Win32 output contracts; Microsoft's QueryPerformanceCounter example reads `QuadPart` directly. |
| SonarQube async/shared-pointer leak | Ownership moves through the worker future to the diagnostics view; it is released through `shared_ptr`. No raw ownership escape or reference cycle found. |
| SonarQube process-dump handle leak | The successful `CreateFileW` handle is held by a noncopyable RAII owner and closed on normal/exceptional exit. The reported symbolic path assumes the owner stayed null. |
| SonarQube queue-destructor throw | Cancellation is called only while the single-owner submission is Recording, matching its precondition; observer exceptions are contained. No failing lifecycle was reproduced. |
| SonarQube lock-balance warning | The background collector's `unique_lock` explicitly unlocks around collection and relocks for its wait; final unlock leaves the destructor nonowning. |
| SonarQube/Semgrep local path and executable arguments | These are explicit local CLI operations, with argument-list process launch and no command shell. There is no remote service or hook sandbox accepting less-trusted requests. Adding shell quoting or an invented path sandbox would change the intended tool. |
| Semgrep Python before 3.6 compatibility | The screenshot workflow already requires Python 3.11 for `hashlib.file_digest`; that requirement is now stated in its module documentation. |
| Semgrep activation delay | Four bounded retries allow asynchronous foreground/compositor updates; every attempt still checks the target PID and visible-window ownership. The delay does not qualify a screenshot by itself. |
| Codacy buffer warnings | Fixed-array text copy bounds its length and preserves UTF-8 boundaries. Counter conversion copies one validated 64-bit slot into one double. Callback/method names resembling `read` are not unbounded C read calls. |
| Codacy loop-closure warning | The mocked call was synchronous; its output path is now explicitly bound per iteration to prevent future late binding. |

CodeScene complexity thresholds and Codacy's general zero-new-issues policy are not silently
suppressed or treated as runtime failures. Relevant responsibilities were extracted where that
improved reviewability; broad unrelated rewrites and blanket memory-order/exception-policy changes
were not justified by these findings. GitHub exposed 50 Codacy annotations for the 962-issue check;
this review does not claim individual inspection of all 962 provider findings.

Primary references for the platform/runtime triage:
[Microsoft LARGE_INTEGER](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-large_integer-r1),
[Microsoft QueryPerformanceCounter](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancecounter),
[Python hashlib.file_digest](https://docs.python.org/3/library/hashlib.html#hashlib.file_digest).

## Validation

The following results are from the follow-up source, built with the development preset on the
RX 5700 XT machine. These are correctness checks, not new performance measurements.

| Check | Observed result |
| --- | --- |
| Full development configure/build | Passed; editor, native tools and tests rebuilt with optional profiling integrations enabled. |
| CPU contracts | 11/11 relevant CTests passed. The Python tests within those CTests comprise 29 external-tool, 7 capture-analysis and 11 overhead-study cases (47 total). |
| CLI extraction parity | 14 valid/error command cases matched the previous executable's stdout, stderr and exit code exactly. |
| Hardware GPU runtime | Passed with API validation on and GPU-based validation off. Immutable completion, final settled results, query toggles, settings revision/content identity and resource-retirement/COM-owner joins passed. All four bindless/bounded and opaque/optical counter variants had exactly zero linear-image difference from their noncounter counterparts. |
| Live Diagnostics UI | Passed with 199 semantic events and 21 visible-window screenshots; every screenshot was rehashed. Both exported captures were complete and untruncated, with zero dropped events/frames or pending publication. Record across closure, Next frame, Freeze/Resume, settings Reset/Undo/Redo/persistence, view selection and ADLX readings were exercised. Authored levels stayed unchanged. |
| Capture-list virtualization | 2,000-entry catalog passed top/bottom/return navigation; 15 row widgets at the top and 19 at the bottom, rather than one widget set per catalog entry. |
| Missing profile folder | Capture storage controls were disabled with an explicit reason; telemetry/UI continued and no capture directory was written under TEMP or the working directory. |
| Unicode native probe/recovery | Polish, Chinese and emoji output path passed: 600 frames, 3,000 events, native QPC at 10 MHz, complete/untruncated with no losses/pending publication. Seven native commands verified strict incomplete rejection, explicit inspection, recovery preserving incompleteness/records, and malformed JSON rejection before output. |
| Legacy analysis compatibility | Existing 16-run, four-repetition observer study was reanalysed successfully, retaining its original recorded executable identity. This is not a new timing measurement. |
| Formatting/static analysis | Pinned clang-format 22.1.3: 21 files, zero failures. Focused clang-tidy: 16 translation units, zero failed units/compiler errors; advisory warnings remain. |

The default software-adapter runtime test failed with an access violation in the installed
`d3d10warp.dll` during the first uninstrumented optical-media draw. That DLL is Microsoft's WARP
software implementation used by the D3D12 device; this does not add a D3D10 engine backend.
The hardware run above passed. The faulting module alone does not establish whether the underlying
cause is in the driver or the workload.

A separate clean worktree at the exact previous revision `45ca32347e9f8bd55d7f01385f842dc780b96a16`
was rebuilt with the same toolchain and existing local dependencies, with downloads disabled.
Its single WARP attempt also passed immutable completion and the opaque counter comparison, then
failed to finish the optical-media case. Windows Error Reporting recorded exception `0x0000087d`
through `KERNELBASE.dll`; the process subsequently reached the helper's 240-second bound and was
terminated. The follow-up's direct `0xc0000005` access violation is a different exception signature.
This establishes a pre-existing WARP qualification gap, not an identical root cause or proof that
all engine code is correct. The separately rebuilt executable/shader identities were recorded;
this was an exact-source baseline comparison, not an identical-binary experiment. No speculative
driver workaround or rendering-path change is included.

Microsoft documents that WARP supports D3D12 despite the historical DLL name:
[WARP redistributable overview](https://devblogs.microsoft.com/directx/warp-is-now-redistributable-with-your-windows-applications/).

Temporary evidence is kept under `.codex/temp/pr187-review-20261209/`, including build/CTest/CLI
logs, `analysis/summary.json`, `ui-1/report.json`, `ui-artifacts-verified.json`,
`editor-review-ui-3/verification.json`, `capture-native/verification.json` and the WARP crash trace.
The first two additional UI attempts are retained as failed harness attempts: the validator needed
to wait for automatic catalog refresh, then use the supported prefix-wait operation. Neither
required a production change. Generated captures, logs, dumps and images are not source files.

The earlier PIX/RGP/FSR/PresentMon/Tracy observations and their explicit limitations remain in
[the original live-validation record](diagnostics-live-validation.md). They were not all repeated
for this follow-up. No GPUPerfAPI hardware-counter qualification or full FPS/display claim is added.
