# Lab benchmarks

Run the native capture benchmark from the repository root with Python 3.11 or later. It uses the Release executable and the Cornell level in `projects/Lab` by default. Each run writes a separate directory under `.codex/temp/benchmarks/` with `lab.json` and the capture reports, logs, PNG previews, and linear PFM images from each invocation.

```powershell
python tools/benchmarks/lab.py
python tools/benchmarks/lab.py --backend warp --validate --cornell-size 64x36 --reference-samples 4
python tools/benchmarks/lab.py --scale-scene 'E:\path\to\Sponza.gltf' --scale-size 640x360 --trials 5 --warmups 1
```

Use `--exe` to select the installed `TajsEngine.exe` or a different build. Keep its runtime `assets` folder next to the executable. Set `--reference-level` to benchmark a level from another project. Keep the benchmark inputs and their referenced assets fixed. The report fingerprints the input level file, executable, and staged shader bytecode.

## Cornell accuracy

The benchmark renders two independent processes at the same reference sample and bounce limits and compares their raw PFM hashes. It also requests ray-traced shadows for a raster lighting capture and compares that PFM against the path reference. Its report records the effective shadow provider and any fallback. All three runs use the same authored camera, resolution, and scene lighting. The report includes linear RGB mean absolute error, root mean squared error, maximum absolute error, and RMSE relative to the reference's RGB root mean square. Finite-sample noise and differences between raster and path-traced lighting contribute to the error. Use the replay result to check determinism, increase `--reference-samples` when comparing subtle changes, and set `--reference-bounces` when the workload requires a specific depth.

## Scale and culling

The scale scene runs with hard shadows and otherwise identical settings in paired GPU-culling and direct-draw captures. The order alternates between pairs. Warmups exercise whole processes and are excluded from the summary. Every measured capture still starts a fresh engine process and includes any shadow or history initialization in the stage intervals where that work occurs. GPU timings cover the final captured frame. Process wall time also includes startup, upload, readback, and file output. This measures offscreen captures and does not measure presentation or steady interactive frame pacing.

The report includes per-stage GPU times, local-memory telemetry after upload when available, and median and range across measured trials. The paired GPU time ratio divides direct-draw total by GPU-culling total. It requires byte-identical measured images, matching culling execution flags, and complete timings for the executed passes. Use hardware reports for hardware comparisons. WARP and D3D12 validation runs are useful for correctness checks and should be compared under their own settings.

## Capture reports

```powershell
.\cmake-build-clang-release\TajsEngine.exe --open .\projects\Lab\Content\Levels\Cornell.tlevel --technique ray --output lighting --linear --capture-dir .codex\temp\cornell --capture-report .codex\temp\cornell\capture.json
```

The capture report uses `schema_version: 1`. Each scene records residency and upload stats. Each capture records the output, requested and effective providers (including primary visibility), fallback reasons, exposure, camera pose/optics, path sample and bounce counts, samples per frame, display denoising, and artifact paths. `linear_product` distinguishes composited scene radiance from raw accumulated path radiance; display denoising never changes the raw PFM. `path_sequence` names the deterministic pixel/sample hash sequence. Captures finish the bounded probe update queue and requested temporal settling before readback, and always respect the finite path sample limit even when interactive continuous accumulation is enabled. Stage entries describe the final captured frame and distinguish work that executed, cached work, and work the view did not require. A stage's `milliseconds` is null when it has no measured duration. `--timings` also prints human-readable timing lines.

The aggregate `lab.json` uses schema version 2. It links each native report and preserves its providers, pass status, and artifact paths. Totals and summary timings are null when an executed pass could not be measured.

For the pinned portable Cornell, material and penumbra inputs, see the [lighting reference fixtures](../tests/fixtures/lighting-reference/README.md). Their native import and capture checks are separate from the Lab timing benchmark.
