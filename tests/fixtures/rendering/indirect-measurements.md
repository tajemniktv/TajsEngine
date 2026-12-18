# Indirect lighting and frame targets

Historical measurements. The combined estimators used here have since been retired.

Measured on 14 December 2026 on a Radeon RX 5700 XT, driver 32.0.21045.29003.
Both builds used the Windows clang-cl Release preset with validation off.
The baseline was `e46f1bc`. The candidate is the change introducing this
report. Executable SHA-256 prefixes were `a1845d105ad3c196` and `e6af73fb670a7730`.
The corresponding shader manifests hashed to `29a7c0520cfc6754` and
`d1cd7215ff22ba40` using SHA-256 over compact JSON with sorted shader filenames
and each DXIL file's SHA-256 as its value.

## Matched routes

Each cell shows baseline → candidate. GPU times are milliseconds from the
first through the last stage timestamp. Memory is the final device ledger
allocation total in MiB, including resources outside frame targets.
The image error is the final pose's scene-linear RGB RMSE against the baseline.

| Workload | Route | GPU p50 | GPU p95 | GPU p99 | Δ p50 | MiB | RMSE |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Combined lighting | Hillside | 93.263 → 92.986 | 140.102 → 140.915 | 151.185 → 155.046 | -0.30% | 90.219 → 89.969 | 0.000000 |
| Combined lighting | Cornell | 24.567 → 24.326 | 27.185 → 26.788 | 29.169 → 28.121 | -0.98% | 75.062 → 74.812 | 0.001043 |
| Indirect off | Hillside | 4.662 → 4.653 | 4.949 → 5.143 | 5.243 → 5.499 | -0.21% | 74.906 → 67.031 | 0.000000 |
| Indirect off | Cornell | 4.088 → 4.044 | 4.486 → 4.200 | 4.540 → 4.274 | -1.09% | 66.562 → 58.688 | 0.000000 |

With indirect providers off, each route released 7.875 MiB of allocations
and preserved the linear endpoint. Both combined runs saved 0.250 MiB. The
Cornell combined image changed slightly. The candidate applies the shared
material transmittance to diffuse probe hits under the hemispherical sky.
This comparison includes that correction and cannot isolate its cost.

### Combined lighting stage medians in milliseconds

| Route | Probes | Surface lighting | Reflections | Composition |
| --- | ---: | ---: | ---: | ---: |
| Hillside | 43.402 → 44.603 | 86.982 → 87.422 | 0.056 → 0.057 | 0.639 → 0.645 |
| Cornell | 2.630 → 2.464 | 15.474 → 15.777 | 8.336 → 7.901 | 0.563 → 0.593 |

Stage medians include executions only. Intermittent probe updates and
different sample distributions prevent adding the medians to obtain frame
time. These are single paired runs at 640×360. They do not measure motion
error between endpoints, full resolution throughput or presentation latency.

### Host medians in milliseconds

| Workload | Route | CPU recording | Synchronous draw wait |
| --- | --- | ---: | ---: |
| Combined lighting | Hillside | 0.544 → 0.456 | 94.088 → 93.773 |
| Combined lighting | Cornell | 0.192 → 0.163 | 24.962 → 24.691 |
| Indirect off | Hillside | 0.669 → 0.470 | 5.510 → 5.254 |
| Indirect off | Cornell | 0.098 → 0.097 | 4.325 → 4.275 |

Recording excludes preparation. The draw interval includes preparation,
submission and GPU completion. Both exclude endpoint image readback.

### First run and repeat

After an unexpected Windows restart during subsequent validation, two more
candidate runs on the same GPU model and driver produced identical endpoint
hashes. The adapter LUID changed across the restart, so both repeats are
excluded from the matched comparison. Hillside's approximate elapsed time
from writing the route to writing the capture report fell from 71.18 s
to 13.64 s. Its GPU medians were 93.276 and 94.240 ms respectively. The
first-run delay lies outside the steady-state GPU measurement. These
observations do not isolate its cause. Cornell took 3.42 s and 3.43 s.

The repeat variation on Hillside exceeds the small median change in the
paired run. These measurements establish lower committed memory on these
routes. They do not establish a general speedup.

## 1080p validation on the candidate

The [lighting frame fixture](../../native/renderer/lighting_frame.cpp) used
the Development build on the same adapter. Its combined workload used a
visibility buffer, near rays with filtered maps, screen diffuse with probes, screen reflections with ray fallback and
temporal AA. Each route recorded 12 frames after 12 warmups. The 95th
percentile is the slowest sample in such a short run.

| Route | GPU p50 (ms) | GPU p95 (ms) |
| --- | ---: | ---: |
| Interior | 218.238 | 522.932 |
| Exterior | 156.937 | 390.502 |

Windows restarted unexpectedly after the first exterior run recorded a
158.655 ms combined median. The table uses the completed exterior rerun.
The system events do not establish what caused the restart.
These timings show the remaining cost at 1920×1080. The workloads and builds
differ from the paired comparison above. There is no matched 1080p baseline
in this report.

## Path Reference isolation

The [reference fixtures](../../../tools/validation/rendering_fixtures.py)
rendered 256 samples per pixel and eight bounces twice. The replay changed
the project's environment-only selection to screen diffuse with probes and screen
reflections with ray fallback. Requested methods changed in all three reports. Effective methods
remained null. No interactive indirect, composition, AO or shadow pass ran.
The Shadows and Indirect lighting ledger categories each peaked at zero bytes
in these scenes. The Penumbra fixture also passed its analytic radiance check.

| Fixture | Capture and replay PFM SHA-256 prefix |
| --- | --- |
| Cornell | `29bf414610ab673b` |
| Material | `d6411441bf63f313` |
| Penumbra | `a563cfb02c241802` |

Exact replay checks isolation. A shared error in the material evaluator could
affect both images equally.

## Reproduction

Use the [motion benchmark](../../../tools/benchmarks/motion.py) with
12 stationary warmups and 120 moving poses. Use private project copies.
Keep the same packs, sources and camera poses on both builds. Recreating
Hillside independently can assign different asset identities. The benchmark
checks the asset and pose hashes with `--compare`. Both runs use raster
primary visibility, native resolution and no temporal reconstruction.

- **Combined lighting** used `--technique hybrid` and `diffuse_indirect=coordinated`.
  Baseline settings were `reflections_enabled=true`,
  `reflection_method=screen_space_with_ray_fallback`,
  `coordinated_specular=true` and `reflection_strength=1`. The candidate
  used `specular_indirect=hybrid`. Both resolve the same screen and world
  providers, with no shared query cap. Hillside's authored AO is ineligible.
- **Indirect off** uses hard shadows, `diffuse_indirect=off` and
  `ao_enabled=false`. The baseline disabled scene reflections. The
  candidate selects `specular_indirect=environment`. Neither executes
  probes, AO, reflection tracing or composition.

Only the retired fields and their replacement differ between each pair's
saved settings. The baseline uses the existing replacement method to hold
the lighting workload constant. Comparing against additive reflections
would change both the transport and receiver attachment requirements.

### SHA-256 prefixes

| Workload | Route | Assets | Poses | Baseline PFM | Candidate PFM |
| --- | --- | --- | --- | --- | --- |
| Combined lighting | Hillside | 08e2543d3bb96e80 | 2d3893fbf3f70943 | e4cd9d1d85ff8bf6 | e4cd9d1d85ff8bf6 |
| Combined lighting | Cornell | 6601b30bbad253e3 | 1fdf65b66963701a | e8ca68c87595d052 | 9e04a3bfd09d1381 |
| Indirect off | Hillside | ddb768c23b82a052 | 2d3893fbf3f70943 | 4f71d3ff37629521 | 4f71d3ff37629521 |
| Indirect off | Cornell | 6601b30bbad253e3 | 1fdf65b66963701a | 1e24abe54ab0000d | 1e24abe54ab0000d |
