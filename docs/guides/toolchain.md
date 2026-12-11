# Windows compiler and shader toolchain

## Pinned graphics packages

The Windows build compiles every Slang entry and material-binding variant to **Shader Model 6.8**. It uses these project-local packages:

| Package | Version | Purpose |
| --- | --- | --- |
| Direct3D 12 Agility SDK | `1.722.1-preview`, exported SDK version `722` | Headers and application-local D3D12 runtime |
| Direct3D WARP | `1.0.13` | Application-local x64 software renderer for development and CI |
| Slang | `2026.23.1` | Source modules and shader compilation |
| DirectX Shader Compiler | `1.10.2611` | The explicitly selected DXIL backend for Slang |

`cmake/TajsGraphicsToolchain.cmake` pins archive SHA-256 values and stages the packages under `.codex/tools/graphics`. `TAJS_GRAPHICS_TOOLCHAIN_DIR` selects another cache; `TAJS_GRAPHICS_DOWNLOADS=OFF` requires the pinned archives to be present. Configuring does not change the machine-wide SDK or PATH. Version upgrades must update both the version and verified archive hash. These versions were selected from the public releases available on December 8, 2026. [Agility releases](https://devblogs.microsoft.com/directx/directx12agility/) · [DXC release](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.10.2611) · [Slang release](https://github.com/shader-slang/slang/releases/tag/v2026.23.1)

Developer executable directories receive `D3D12/D3D12Core.dll` and the matching validation layer. Installation includes the core runtime and its notices, and omits the developer validation DLL. The application exports the matching SDK version and relative path. [Agility integration](https://devblogs.microsoft.com/directx/gettingstarted-dx12agility/)

Developer builds stage `WARP/d3d10warp.dll` next to the `D3D12` subdirectory. WARP 1.0.13 is the newest package that passed the engine's bounded texture test in the SDK 722 comparison. It is licensed for development and testing. A local development installation can add it with the `LocalWARPDevelopment` install component after the ordinary install. For an explicit comparison with Windows WARP, configure with `TAJS_PACKAGED_WARP=OFF`. `TajsEngine --graphics-info --warp` reports the runtime source. [Microsoft WARP package](https://www.nuget.org/packages/Microsoft.Direct3D.WARP/1.0.13) · [WARP comparison](../validation/warp-timeouts.md)

`TajsEngine --graphics-info` reports the selected adapter's shader model, binding tier, wave sizes, native 16-bit operations, enhanced barriers, DXR, and mesh-shader tiers. Use `--warp` to query WARP separately. Startup rejects adapters below SM 6.8 with a direct diagnostic. Software tracing works independently of DXR or mesh-shader support; a newer runtime does not manufacture those hardware capabilities.

The device uses `ID3D12Device16::CheckFeatureSupport1` with the pinned SDK version for D3D12 capability queries. This keeps reported features tied to the headers the engine was compiled against and avoids the older query's deprecation warning in the preview validation layer. [Version-aware feature queries](https://microsoft.github.io/DirectX-Specs/d3d/D3D12CheckFeatureSupportWithSDKVersion.html)

## Running an installed build

Development and Release builds use the Microsoft C and C++ runtime DLLs,
including when compiled with clang-cl. The target Windows x64 machine needs the
[Microsoft Visual C++ v14 Redistributable for x64](https://aka.ms/vc14/vc_redist.x64.exe).
Its version must be at least as recent as the MSVC Build Tools used to build the
executable; use Microsoft's current supported x64 package. See Microsoft's
[runtime prerequisites and supported downloads](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist/).

The Microsoft runtime is a separate installation prerequisite. `cmake --install`
stages the editor, shaders, import bridge, third-party notices and application-local
Agility runtime, plus the signed FSR providers when `TAJS_FSR=ON`.

## Profiles

Run the configure and build presets from a Visual Studio x64 Developer PowerShell. The main presets use clang-cl and LLD with Zen 3 code generation. The `msvc-` presets use MSVC and the baseline Windows x64 instruction set. Both use the Visual Studio C++ headers and runtime and the Windows SDK.

| Profile | CMake configuration | C++ | CRT and assertions | D3D12 diagnostics | Shader debug info |
| --- | --- | --- | --- | --- | --- |
| `debug` | `Debug` | O0 and PDB | Debug CRT, assertions on | Debug layer when Graphics Tools is present | `-g2` |
| `development` | `RelWithDebInfo` | O2 and PDB, clang-cl retains frame pointers | Release CRT, assertions on | `--validate` | `-g2` |
| `release` | `Release` | O2 and PDB | Release CRT, assertions off | `--validate` | `-g0` |

The executable PDB stays in the build directory for all three profiles. Installation stages the executable and runtime assets. GPU pass timings are available in all three profiles. `--validate` explicitly requests the D3D12 debug layer and GPU-based validation and requires optional Windows Graphics Tools.

All three profiles default to Slang O2.

## Overrides

Set CMake cache overrides when configuring, then rebuild using the matching build preset. If you override the build directory with `-B`, pass that directory to `cmake --build` and `ctest --test-dir`.

| Cache variable | Values |
| --- | --- |
| `TAJS_CPU_TARGET` | `x64` for the portable baseline, `avx2` for `/arch:AVX2` (including FMA), or `zen3` with clang-cl. `zen3` enables the full Zen 3 target ISA. |
| `TAJS_CPU_OPTIMIZATION` | `default` for the profile, `2` for O2, or `3` for clang-cl O3. The overrides apply to Development and Release. |
| `TAJS_THINLTO` | `OFF` by default. `ON` enables ThinLTO with clang-cl and LLD. |
| `TAJS_SLANG_OPTIMIZATION` | `default` for the profile, or `0`, `1`, `2`, `3` for Slang `-O0` to `-O3`. |
| `TAJS_SLANG_DEBUG_INFO` | `default` for the profile, or `0`, `1`, `2`, `3` for Slang `-g0` to `-g3`. |
| `TAJS_SLANG_REFLECTION` | `OFF` by default. `ON` emits a build-only `shaders/<entry>.dxil.json` or `shaders/<entry>-extended.dxil.json` per shader. |

```powershell
cmake --preset release -B cmake-build-portable -DTAJS_CPU_TARGET=x64
cmake --build cmake-build-portable
ctest --test-dir cmake-build-portable --output-on-failure
cmake --preset release -B cmake-build-shader-check -DTAJS_SLANG_OPTIMIZATION=3 -DTAJS_SLANG_REFLECTION=ON
cmake --build cmake-build-shader-check --target TajsEngineAssets
```

C++ builds keep fast math and implicit contraction disabled by default. DirectXMath uses explicit FMA intrinsics with AVX2 and Zen 3 enabled. Slang uses `-fp-mode precise` for every level. Optimizer and ISA experiments keep these settings fixed. [Clang floating-point options](https://clang.llvm.org/docs/UsersManual.html#controlling-floating-point-behavior) · [ThinLTO](https://clang.llvm.org/docs/ThinLTO.html) · [Slang compiler options](https://docs.shader-slang.org/en/latest/external/slang/docs/command-line-slangc-reference.html)

## Slang modules and ABI

- Shared renderer code already uses source modules. Frame data, raster-surface evaluation, material sampling and layers, PBR, ray queries, and path scattering are imported by their consumers. Preserve the existing module boundaries and use them for new shared logic. Precompiled modules would also need distinct artifacts and correct tracking for the material-binding variants.
- The any-hit ray query has two callers with constant ordinary-occlusion and shadow-caster policies. A Boolean value generic made this specialization explicit in an experiment. At O1 and O2 it produced identical DXIL for the standard and extended variants of ray visibility, ray AO, hybrid reflections, and path reference. Both variants of `Shade` and `UpdateDiffuseProbes` changed bytes with unchanged sizes. The existing constant arguments already specialize the main ray entries, so the generic remains a candidate when further policy variants are needed.
- Keep the explicit Tier 1 and extended variants for resources with different declarations. Their material table is `t0, space1` with either 96 descriptors or an unbounded shader declaration. The bounded pixel layout reserves four per-pass SRVs and 28 scene SRVs, staying within the 128-SRV Tier 1 limit. A value generic inside a helper does not replace those two global declarations. Both variants use SM 6.8 and preserve the software ray path.
- Use optional build-time reflection to audit the native root signature and CPU-side layouts. The earlier 41-entry SM 6.0 comparison matched byte for byte across O1, O2, and O3; it is historical evidence, not a qualification of the expanded SM 6.8 set. The current 512-byte Frame block retains the original offsets through `surface_controls` at byte 432 and appends the inverse view-projection matrix at byte 448. Runtime root signatures remain explicitly owned by the renderer.
- Each shader has a Slang depfile. Touching `ray-query.slang` made Ninja rebuild its 13 dependent DXIL outputs, including both binding variants where applicable. The reflection sidecars are optional Ninja byproducts and stay out of packaged assets. The Tier 1 binding layout was checked in reflection and DXIL. Runtime coverage used the Radeon and WARP.

## Native compiler measurements

Tested on a Ryzen 7 5800X and Radeon RX 5700 XT using CMake 4.4.2, clang-cl and LLD 22.1.3, and MSVC 19.52.37029. Each Release executable used byte-identical Slang O2 shaders. The Lab culling workload rendered Sponza with hard shadows at 640×360. Each configuration ran one discarded warmup pair and seven measured pairs with variant order rotated and culling order alternated. CPU time is Windows process user plus kernel time. Wall time includes startup, scene loading, rendering, readback, and file output.

| Release executable | CPU ms, culling on, median (range) | CPU ms, culling off, median (range) | Wall ms, culling on / off, medians | EXE bytes |
| --- | ---: | ---: | ---: | ---: |
| clang-cl x64 O2 | 1,188 (1,094–1,250) | 1,156 (1,109–1,203) | 1,484 / 1,472 | 3,459,584 |
| clang-cl x64 O3 | 1,156 (1,109–1,234) | 1,203 (1,156–1,328) | 1,467 / 1,472 | 3,459,584 |
| clang-cl AVX2 O2 | 1,156 (1,063–1,219) | 1,188 (1,109–1,234) | 1,471 / 1,462 | 3,482,624 |
| clang-cl Zen 3 O2 | 1,156 (1,063–1,203) | 1,141 (1,109–1,219) | 1,468 / 1,469 | 3,495,424 |
| clang-cl x64 O2 + ThinLTO | 1,156 (1,109–1,219) | 1,156 (1,109–1,219) | 1,479 / 1,465 | 3,505,664 |
| MSVC x64 O2 | 1,156 (1,063–1,281) | 1,156 (1,078–1,219) | 1,476 / 1,476 | 2,484,224 |

The ranges overlap. Zen 3 O2 had lower CPU medians than clang-cl x64 O2 in both culling modes on this machine. O3, AVX2, and ThinLTO gave no consistent improvement across the pair, so O2 stays the optimized profile default and ThinLTO remains opt-in. These captures measure fresh-process workloads on one machine. Each configuration passed the 24-test suite with Slang O1, and the benchmark images matched byte for byte with the fixed Slang O2 shaders. This included Sponza culling on and off and spot checks on Cornell path and ray-shadow captures.

## Slang measurements

Benchmarked on a Ryzen 7 5800X and Radeon RX 5700 XT (driver `32.0.21045.29003`) with Slang `2026.17-25-gc7954ebd1`, DXIL SM 6.0, and debug information disabled. Each level used the same executable. The existing Lab capture and culling routines took six interleaved samples per case after a warmup. These are median sums of executed GPU pass intervals for the final captured frame, in milliseconds.

| Slang | Cornell path, 320×180 at 16 spp | Cornell ray shadows, 640×360 | Sponza hard shadows, 640×360, culling on / off | Total DXIL bytes |
| --- | ---: | ---: | ---: | ---: |
| O1 | 3.124 | 0.433 | 0.877 / 0.853 | 829,556 |
| O2 | 3.127 | 0.427 | 0.891 / 0.853 | 827,684 |
| O3 | 3.120 | 0.441 | 0.901 / 0.862 | 830,940 |

All image hashes matched across these three levels and across measured repeats. The largest relative RGB RMSE against the previous implicit O1 and floating-point settings was `2.98e-7`, on Cornell Path Reference. O2 had the smallest combined DXIL size by 0.2% versus O1. The timings showed no consistent GPU speedup across the cases. The full MSVC Release CTest suite passed at O1, O2, and O3.

Run the Lab benchmark against each staged executable to reproduce the workloads. Keep the same Sponza files and hardware backend across runs. For the 640×360 Cornell ray measurement, run an additional pass with `--cornell-size 640x360` and use only the raster timings from that report. The [Lab benchmark reference](../validation/lab-benchmarks.md) describes the capture scope and report fields.

```powershell
python tools/benchmarks/lab.py --exe .\cmake-build-clang-release\TajsEngine.exe --cornell-size 320x180 --reference-samples 16 --scale-scene 'E:\path\to\Sponza.gltf' --scale-size 640x360 --trials 6
```

## Local build lifetime

Keep Development as the persistent editor build. Debug and Release remain available on demand; the development CLI manages disposable ASan/coverage trees and retains evidence outside them. See [build lifetime and storage](../validation/development-validation.md#build-lifetime-and-storage) for cleanup previews and qualification commands. Direct CMake and IDE builds are not automatically deleted.
