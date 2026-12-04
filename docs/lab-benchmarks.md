# Lab benchmarks

Run the native capture benchmark from the repository root with Python 3.11 or later. It uses the Release editor and its staged Cornell scene by default. Each run writes a separate directory under `.codex/temp/benchmarks/` with `lab.json`, capture logs, PNG previews, and linear PFM images.

```powershell
python tools/benchmarks/lab.py
python tools/benchmarks/lab.py --backend warp --validate --cornell-size 64x36 --reference-samples 4
python tools/benchmarks/lab.py --scale-scene 'E:\path\to\Sponza.gltf' --scale-size 640x360 --trials 5 --warmups 1
```

Use `--exe` to select the installed `TajsEngine.exe` or a different staged build. Keep the corresponding `assets` folder next to the executable. For a scale run, keep the scene and its referenced mesh and texture files fixed. The report fingerprints the scene entry file, executable, and staged shader bytecode.

## Cornell accuracy

The benchmark renders two independent processes at the same reference sample count and compares their raw PFM hashes. It also renders raster lighting with ray-traced shadows and compares that PFM against the path reference. All three runs use the same authored camera, resolution, and scene lighting. The report includes linear RGB mean absolute error, root mean squared error, maximum absolute error, and RMSE relative to the reference's RGB root mean square. Finite-sample noise and differences between raster and path-traced lighting contribute to the error. Use the replay result to check determinism and increase `--reference-samples` when comparing subtle changes.

## Scale and culling

The scale scene runs with hard shadows and otherwise identical settings in paired GPU-culling and direct-draw captures. The order alternates between pairs. Warmups exercise whole processes and are excluded from the summary. Every measured capture still starts a fresh engine process and includes any shadow or history initialization in the stage intervals where that work occurs. GPU timings cover the final captured frame. Process wall time also includes startup, upload, readback, and file output. This measures offscreen captures and does not measure presentation or steady interactive frame pacing.

The report includes per-stage GPU times, local-memory telemetry after upload when available, and median and range across measured trials. The paired GPU time ratio divides direct-draw total by GPU-culling total. It is emitted only when every measured image is byte-identical and the culling timings confirm both modes. Use hardware reports for hardware comparisons. WARP and D3D12 validation runs are useful for correctness checks and should be compared under their own settings.
