# WARP timeout recheck

[Validation index](README.md) · [Issue #173](https://github.com/tajemniktv/TajsEngine/issues/173)

The December 11, 2026 run used the Development executable from `6a6b3e3`
(SHA-256 `b9d18d32008323f93d38c6ca87652b7aafd9dcf7726853a7abd8920184c4c8f5`).
The host was Windows 11 Pro Insider Preview build `26320.10137`. WARP used the
Microsoft software adapter and `d3d10warp.dll` version `10.0.26100.10137`, with Agility SDK 722.
The hardware control used the Radeon RX 5700 XT, driver `32.0.21045.29003`.
Processes used existing caches and the Development validation default.

| Case | WARP result and last progress | Hardware control |
|---|---|---|
| `GraphicsRuntimeDiagnosticsGpu.Contracts` | Failed after 98 s with SEH `0x87d`. The automatic-binding opaque comparison completed. The automatic optical-media comparison started at 24×16, 4 samples and 2 bounces, then failed. | The 90 s run reached the bounded-binding opaque comparison. The retry under a 120 s process bound passed in 61 s. |
| `RendererDeferredPipelinesGpu.SwitchCancelAndRetry` | 30 s fence limit, 36 s total. The pipeline-worker readiness assertion succeeded before the first draw. | Passed in 5.4 s. |
| `RendererMaterialExtensionsGpu.Contracts` | 30 s fence limit, 31 s total. The first raster draw (zero-film metallic baseline, 0 lux) began, with readback still pending. | Passed in 9.8 s. |
| `RendererPrimaryModesGpu.Contracts` | Stopped after 468 s. The test thread was unwinding in command-queue release, with a worker active in `d3d10warp.dll`. | Passed in 0.9 s. |
| `RendererReferencePathGpu.Contracts` | Stopped after 160 s. The test thread was also unwinding in command-queue release, with a worker active in `d3d10warp.dll`. | Passed in 0.8 s. |
| `GraphicsResourceLifetimesGpu.Contracts` | 30 s fence limit, 42 s total. Last marker was test entry. | — |
| `RendererTextureSamplingGpu.BoundedDescriptors` | Passed in 0.1 s. | — |

WARP produced one pass, three fence timeouts, two processes stopped during queue
teardown, and one exception failure. No case skipped. The outer bounds on the
two stopped cases were enforced by stopping the individual test processes after
collecting debugger stacks. CTest records those cases as failures.

On a follow-up Development build (SHA-256
`d5df89f5e9528cba670503879a17f76df75b4a8b1d04691299156bac332f43d6`), CDB stopped
at the fence exception in the first lighting draw in `deferred_pipelines.cpp:64`.
Pipeline preparation had already reported Ready.
The teardown stacks show why a 30-second fence
deadline may fail to bound a test process. Active driver CPU work can coexist
with a fence that makes no observable progress. The sampled stacks leave open
whether that work could eventually finish and which engine inputs trigger it.
The optical-media exception was a separate observed failure. This run leaves
WARP unqualified as a required CI gate.

To recheck, follow the [Development test guide](development-validation.md).
Select each test with `--test --gtest_filter=<case>`, add `--test-hardware` for
controls, and impose an outer timeout per process. If a case outlives the fence
deadline, capture all thread stacks before stopping it. Raw logs, CTest JUnit,
the debugger stacks and hardware-control results from this run are retained
under `.codex/artifacts/validation/warp-173/`.

## NuGet runtime comparison

On the same host with Agility `1.722.1-preview`, Windows WARP and NuGet WARP
`1.0.13` passed `RendererTextureSamplingGpu.BoundedDescriptors`. The test ran
6,912 sampling cases. Each newer NuGet WARP package available in the feed at
the time failed either device creation or that test. Stable `1.0.14` through
`1.0.23` and the `1.65535.20-preview` package reported device removal during
the test. Previews `1.65535.22-preview` and `1.65535.23-preview` failed device
creation with `0x80070057`.

WARP `1.0.23` passed device creation, a buffer copy and a simple compute
readback. Six rendering tests, including the bounded texture case, failed
with `DXGI_ERROR_DEVICE_REMOVED` in under one second each. TajsEngine pins
`1.0.13` for local Development and CI under its internal development and
testing license. CI checks the runtime identity and runs the bounded texture
case. [Microsoft WARP package](https://www.nuget.org/packages/Microsoft.Direct3D.WARP/1.0.13)

The broader WARP failures also reproduced with `1.0.13`. Deferred pipelines,
material extensions and primary modes hit the fence limit. Runtime diagnostics
and the reference path hit the 85-second process limit. Raw comparison logs
are retained under `.codex/artifacts/validation/warp-173-nuget-rollout/`.
