# Development

Run commands from the repository root in an x64 Visual Studio Developer PowerShell.
Start with the [build requirements](../README.md#build-and-launch).
[tools/tajs.py](../tools/tajs.py) drives CMake, CTest and the quality tools.

## Choose a build

```powershell
python tools/tajs.py doctor
python tools/tajs.py build --preset development
$exe = '.\cmake-build-clang-development\TajsEngine.exe'
& $exe --help
```

`build` configures and builds in the directory from [CMakePresets.json](../CMakePresets.json).
Reuse that tree for incremental work. Development combines optimization, debug information
and assertions. Use Debug for stepping through unoptimized code and Release for performance
measurements. Release excludes tests.

The default clang-cl and LLD presets target Zen 3. For baseline x64 use
`python tools/tajs.py build --preset msvc-development` and run
`.\cmake-build-development\TajsEngine.exe`. Pass the same preset to subsequent test commands.

[Graphics toolchain setup](../cmake/TajsGraphicsToolchain.cmake) pins archives and hashes.
For offline configuration, populate `.codex/tools/graphics` first, then pass
`--cmake-arg=-DTAJS_GRAPHICS_DOWNLOADS=OFF` to `build`. Set `TAJS_GRAPHICS_TOOLCHAIN_DIR`
to reuse a different cache. CMake remembers these options in the preset's build tree.

To install a validated Development build with its shaders and runtime libraries, close
the installed editor and run the install command.

```powershell
cmake --install cmake-build-clang-development --prefix "$env:LOCALAPPDATA\Programs\TajemnikTV\TajsEngine"
```

## Check a change

```powershell
python tools/tajs.py check-format
python tools/tajs.py analyze --files engine/core/log.cpp
```

The default scope covers local first-party changes against HEAD. Run `format` to
rewrite formatting, `--files` to select paths or `--base HEAD^1` to include the last
commit. Header or build configuration changes can expand analysis to all translation
units. Reconfigure the preset if `compile_commands.json` is missing or stale.
Use `--build-dir` for another compilation database. Detailed analysis logs go under
`.codex/temp/analysis`.

## Test

`test` uses an existing build. `validate` builds first and runs a profile.
List the selection before running an expensive suite.

```powershell
python tools/tajs.py test --list --environment cpu
python tools/tajs.py test --suite regression --skip-long
python tools/tajs.py test --suite qualification --subsystem renderer --list
python tools/tajs.py test --suite benchmark --environment offscreen
python tools/tajs.py test --subsystem scene --environment cpu
python tools/tajs.py validate --profile cpu
python tools/tajs.py test --environment hardware
```

Choose a suite by the main question a test answers. **Regression** checks
specific behavior, **qualification** compares a claim against a control or
reference, and **benchmark** measures work or cost. A suite label says nothing
about whether the result is trustworthy. Check what the test actually asserts.

`test` and `validate` include all three suites by default. Add `--skip-long`
to omit the slowest cases in any suite. Use `--list --label long` to see them.
The label reflects observed Development runs and known large workloads.
It sets no time limit. Combine these options with the usual filters. For a
desktop-free run select `--environment cpu` or `--environment offscreen`.

Renderer qualification, native storage captures and interactive editor
workflows use hardware. Run the hardware suite on a machine with a supported
GPU and an interactive desktop. Use `--environment offscreen` for the
hardware checks that can run without a desktop.

Rendering requires a hardware adapter with Direct3D 12, Shader Model 6.8, Resource Binding Tier 3 or higher and enhanced barriers.
CPU tests and native test discovery do not initialize the graphics device.

Use `--filter` with a CTest name regex to narrow a failure. Check the labels and
skip reason when a case needs graphics hardware or an interactive desktop.
A successful CPU run leaves those paths untested. For a viewport change, exercise
the affected editor interaction as well as the renderer.

See `python tools/tajs.py test --help` for selection options and `python tools/tajs.py --help`
for sanitizer, coverage and cleanup commands.

### Check a change across systems

Start with the [user operation](DESIGN.md#working-across-systems). Record
the starting state and the action, the first answer that should differ,
one that should remain valid and how to tell. For a change intended to
preserve behavior, vary a real dependency as a control against stale reuse.

Check the affected operation directly with prescribed inputs, then let its
result drive the next steps through the ordinary host. Include a delayed
or denied input where relevant. Check the first response, recovery, final
state and what was actually used. For persistent edits include Undo or
reopening. Keep results for the individual checks and the combined workflow
distinct. Extend an existing Fixture when it exercises the same risk.

### Inspect a model or image import

In an open project, select one source for import or reimport.
Review covers glTF/GLB, OBJ with MTL, FBX, Blender, PBRT v4 and standalone
textures and environments.

Save the native assets and keep the original separately if you plan to
update them. **Reimport** reads the remembered path. If it is missing,
use **Reimport from File…** to select a replacement and review the changes.
See [source retention and refresh](DESIGN.md#source-retention-and-refresh).

Reimport opens on a required decision or a summary of affected assets.
Use **Show decision** or **Next decision** to find a blocking choice.
**Problems only** filters the list. Select a material or mesh and use
**Show details** for IDs, bindings and references. Repair a file and choose **Retry source** to read it
again. Cancel leaves the proposal unpublished. After acceptance, use Undo.

- Follow dependency links from a node to its mesh, materials and images.
  Search the available targets by name or ID. For a standalone image,
  compare the old and incoming thumbnails and check which assets use it.
  HDR previews clamp the display range. Texture 2D also offers color
  interpretation, compression and mipmap choices.
- Choose an owned asset or reference an existing Material, Material
  Instance or Texture 2D. Referenced assets keep their own definitions and
  provenance. A rename can be matched to a retained member. Check uncertain
  index matches again when the source changes. Removed assets stay available.
- Material fields and slot assignments compare the last accepted source
  with the working and incoming values. Independent changes merge. Resolve
  a conflict with **Keep local** or **Use source**. Reset on a material
  property restores the accepted source value. A missing image cannot clear
  a saved binding. Recovery can retain it pending repair. When Blender
  cannot evaluate a shader graph completely, review protects its bindings
  and retains existing image products until the source is repaired.
- Review changed hierarchies as a unit. **Keep current layout** preserves
  existing entities. **Replace layout from file** assigns new IDs and leaves
  old overrides dormant. Switch freely until you choose **Apply changes**.
  Multi-select creates new groups without individual reviews. **Cancel**
  finishes the current group of up to four files and skips the rest.
  Refresh an existing group separately.
- Check **Save group** before accepting. A pre-existing dirty edit on an
  affected document defers automatic persistence. Save the group together.
  A placement in the destination Scene needs its own save.

#### Command-line review

Use `--inspect-import` with `--import-asset`, `--reimport-asset` or
`--relink-source` to print the proposed changes and available choices
without writing the project. Quote keys containing spaces. Apply the
decisions to the same inputs by repeating `--import-choice KEY VALUE`.
Unresolved conflicts block the write. Normal imports store no spare source
copy. For a deliberate archive, pass `--project-source` on import. Only
`--replay-snapshot` reads an archived revision, which can predate the latest
refresh. Blender replay still requires Blender.

```powershell
& $exe --project $project --import-asset $model --inspect-import
& $exe --project $project --import-asset $texture --inspect-import
& $exe --project $project --import-asset $texture --import-choice image.color linear --import-choice image.mips off
& $exe --project $project --import-asset $texture --import-choice image.compression bc7
& $exe --project $project --set-asset-property $textureId texture.compression automatic
& $exe --project $project --reimport-asset $sceneId --inspect-import
& $exe --project $project --reimport-asset $trackedId --replay-snapshot --inspect-import
& $exe --project $project --relink-source $sceneId $replacement --inspect-import
& $exe --project $project --reimport-asset $sceneId --import-choice "field:material:name:Painted metal:metallic" local
```

Use the compression keys printed by `--inspect-import` for individual model
images. Repeat `--import-choice` to set several in one review. For a saved
texture, `texture.compression` reads the native image and accepts the same
values. Resetting that property reapplies Auto without opening the model.
For [measured normal compression](#compare-normal-compression), set
`texture.compression` to `normal_error` and set `texture.normal_limit`
in degrees. Reset the latter to restore the experimental 5° limit.

Run `python tools/tajs.py test --preset development --filter 'assets.import_reconciliation|editor.import_review|editor.model_import_workflow|ui.gallery'`
for the CLI, desktop and reusable controls. The desktop workflow needs a
graphics device and an interactive desktop.

### Independent import fixtures

Qualify against the source file, an independent evaluator or a handmade numeric
expectation. Start with an uncompressed base mip at known precision, sampled
at the texel center. Compare roles, dependencies, texels, sampled values and
world-space shading normals. Qualify filtering and compression using
[Textures](DESIGN.md#texture-and-material-ownership). Exercise save, reopen and reimport for persistence claims.

| Fixture | Independent expectation |
| --- | --- |
| Shared asymmetric RGBA | Use distinct channel codes and share bytes across sRGB and numeric bindings. At code 128 the raw normalized value is `128/255`, while sRGB RGB gives approximately `0.215861` before factors. Alpha remains linear. Detect role swaps, double transfer and RGB loss at zero alpha. |
| Distinct UV charts and signed tilt | Use a neutral reference and a constant local `(0, 0.6, 0.8)` on known tangent frames. Compute the expected native direction from source geometry, including a mirrored chart, negative instance scale and alternate UV set. A green sign error yields a `73.74°` angular difference in the identity control. Include an asymmetric image under rotation, scale and offset to detect sampling the wrong location. |
| Roughness and coverage | Choose independent G and B, a nonunit factor, a glossiness complement and a PBRT `remaproughness` pair. Check coverage below, at and above the cutoff, plus opaque and blended uses of the same pixels. Check raster, shadow and ray outcomes separately. For PBRT compare shape alpha values before comparing stochastic source coverage with native blending. |
| Reimport and repair | Use an external image, an embedded image shared by two bindings, a local override and a reordered material list. Check stable IDs and saved dependencies with the originals unavailable. Restore them and reimport with a missing, corrupt or incompatible input. Check diagnostics, the retained override and recovery of the previous revision. |

For an offline check, move the originals outside the editor and start with
an empty DDC. Reopen and render the native Scene. Select **Reimport**,
choose a replacement and cancel the review. Verify that the saved locator
and edits are unchanged. Accept the update and repeat the offline check.

Existing probes exercise selected behavior for
[glTF](../tests/native/assets/gltf_import.cpp), [OBJ](../tests/native/assets/obj_import.cpp),
[FBX](../tests/native/assets/fbx_import.cpp), [PBRT](../tests/native/assets/pbrt_import.cpp)
and [Blender](../tests/workflows/blender_shading_probe.py).
The [texture audit](../tools/validation/import_texture_audit.py) helps identify
source and product mismatches. Byte and binding agreement establish those
quantities alone. Imported scenes with unqualified normal direction, filtering,
coverage or scattering remain stress inputs for those quantities.

### Measure editor imports

Run the Windows probe on an interactive desktop. Give each run a fresh
artifact directory. Set `$node` to the [pinned NodePerformanceTest.glb](https://github.com/KhronosGroup/glTF-Sample-Assets/blob/c864b5328b84efb25576b11e54a06da4fdb28430/Models/NodePerformanceTest/glTF-Binary/NodePerformanceTest.glb).
The probe checks its SHA-256 before use. The 123-file workload uses the GLB
at position 82, a broken OBJ and generated textures.

```powershell
$probe = "tools/validation/import_responsiveness.py"
python $probe $exe --artifacts .codex/temp/import-control
python $probe $exe --artifacts .codex/temp/import-catalog --bulk --reference
python $probe $exe --artifacts .codex/temp/import-edit --bulk --batch 32 --edit
python $probe $exe --artifacts .codex/temp/import-cancel --node $node --batch 8 --cancel --frame-limit 15 --interval-ms 60
python $probe $exe --artifacts .codex/temp/import-model --node $node
python $probe $exe --artifacts .codex/temp/import-batch --node $node --batch 123 --frame-limit 15 --interval-ms 60
```

For Node batches, pace presentation and heartbeat sampling to keep
the complete trace within the capture and export limits. Compare runs at
the same frame limit and sample interval. The interval contributes to the
reported heartbeat gap. Zero FPS leaves presentation unlimited.
Use `--edit` to exercise a camera edit, Undo, Redo, presentation and Save
during the import, then verify the saved edit on reopen.
Use a trusted local `TajsEngine.exe`. Compare `report.json`, `heartbeat.csv`
and `wheel.csv` on the same machine and volume. The probe sends wheel
messages to the content grid only while its window is enabled. Dispatch
timing ends at the handler return. The wheel gap includes disabled periods.
The `disabled_ms` estimate uses sampled window state.
Use `--max-gap-ms` for message latency and `--max-elapsed-ms` for throughput.
The elapsed timer covers confirmation through final status. Reopen validation
runs afterward. Parallel spans can overlap. A passing message probe does
not imply that every editor command is available during a write.

### Measure viewport animation

Run the same alternating camera turn with Simulate active and then stopped in the editor. Use a fresh output directory and
an animated Scene with looping playback. The default uses the local Lab grid.

```powershell
python tools/profiling/animation_viewport.py --exe $exe --out .codex/temp/animation
```

Add `--trace` to collect native timings. The first scene report includes launch and script polling time.
Pass `--scene` for another Scene or `--playing-only` for a baseline on builds
that start animation playback automatically. Keep window size, display and renderer
settings fixed. Each phase discards 20 camera steps and measures 60 by default.
`summary.json` reports rendered Scene frames per wall second and intervals
between flushed editor command reports. Those intervals include host scheduling,
UI work and output delivery. See `steps.json` for per-step Scene and presentation
counters. Stopping discards the simulated world. The second phase uses warm
caches, so compare matching phases across builds.

## Project storage

Projects can live outside the checkout. Use a separate directory per project
on a local volume. Back up the entire closed directory, including SQLite
sidecars and `Packs`. Keep any older loose sources until you have saved
and verified their replacements. A copied catalog alone is incomplete.

For a loose schema 4 project, close every editor and player. Recover any
pending loose transaction with the previous engine first. Use Python 3.12+
and allow room for a second project. Without `--switch` the tool writes a
fresh sibling for inspection. Use `--target DIR` for another empty destination
that does not yet exist.

```powershell
$exe = '.\cmake-build-clang-development\TajsEngine.exe'
$project = 'E:\MyProjects\Study\Study.tproject'
python tools/migrate_project.py $exe $project --switch
& $exe --storage verify $project
& $exe --storage verify-meshes $project
& $exe --storage paths $project
& $exe --storage read 'E:\MyProjects\Study\Content\Scenes\Main.tscene'
```

Move tracked files in the Content Browser to keep import groups linked.
Move a whole source folder when a model uses relative texture or buffer paths.
For files already moved outside the editor, close the project and run
`& $exe --storage repair-sources $project $oldPath $newPath` with the exact
file pair or two directory roots. Directory repair preserves relative names.
It checks missing originals with input fingerprints against the proposed files
and their dependencies before committing. A mismatch fails the batch. It
doesn't search by name or merge identical files. Use **Reimport from File…** for changed
inputs or groups without fingerprints.

Use `verify-meshes` to decode each native static mesh asset and check indexed
geometry and bounds, one record at a time. It reports canonical mesh, face
and corner counts separately from indexed-only meshes. For a native mesh
with canonical geometry it also checks correspondence, rebuilds one section
at a time and compares the stored normal and tangent at each index. This
can take extra time and memory. It fails on an empty inventory or an invalid
mesh. The rebuild detects inconsistent products. Checking the source conversion
or the frame generation algorithm still requires independent expectations.

For [Blender normal conversion](DESIGN.md#coordinates-and-normal-direction),
use a Development build, Blender with Cycles, NumPy, Pillow and a hardware
adapter. The [probe](../tools/validation/blender_normals.py) creates a fresh
project and a generated Blender scene. Pass the installed Blender executable.

```powershell
$blender = 'C:\Program Files\Blender Foundation\Blender 5.3\blender.exe'
$run = ".codex/temp/blender-normals-$([guid]::NewGuid().ToString('N'))"
python -B tools/validation/blender_normals.py --exe $exe --blender $blender --output $run
```

Optionally pass `--previous-exe` with an older project-compatible editor
to exercise an importer upgrade. The probe checks material identities and
an authored roughness edit through reimport. Inspect `results.json` for
analytic checks, Cycles directions and angular errors after project import,
reimport and reopening. The source EXR records
the Normal Map outputs before lighting. The GPU captures are raw world-space
normals for raster and software rays. The thresholds cover the sampled
interior points on these planes. They say little about seams, subpixel
filtering or general imported scenes.

For read-only GLB checks, point the scene audit at the original source tree.
The mesh audit requires NumPy and a directory containing the single-file GLBs
by filename. It decodes native meshes through the Development executable,
then compares indexed corners against source accessors. Unsupported inputs,
differences and empty mesh inventories return a failing exit status. Inspect
scene reports separately for source, transform, binding and material differences.
The texture audit uses Pillow to decode stored images, verifies the embedded
source bytes and checks material bindings. It expects automatic color-space
selection and one imported texture per source image. Unused source images
that were skipped during import need review. The animation audit uses NumPy
to check stored clips, skins and morph targets before playback. The component
audit uses only the Python standard library and the Development executable.
It checks default scene visibility, camera optics, punctual lights and material
variant slots. Review omitted source materials and UV sets above the first two
separately. Run the combined audit tests with NumPy and Pillow installed.

```powershell
python tools/validation/import_scene_audit.py $project $sourceRoot --exe $exe
python tools/validation/import_mesh_audit.py $project $glbDirectory --exe $exe
python tools/validation/import_texture_audit.py $project $glbDirectory --exe $exe
python tools/validation/import_animation_audit.py $project $glbDirectory --exe $exe
python tools/validation/import_component_audit.py $project $glbDirectory --exe $exe
python -m unittest discover -s tools/validation -p 'test_import_*audit.py'
```

The converter checks exact descriptor and document digests, copies ordinary
files, decodes assets and verifies object hashes. Switching renames the original
directory to a verified `.loose-*` sibling and installs the candidate. Keep
that backup and its JSON inventory. If interrupted between renames, inspect
the inventory paths, leave any candidate intact and rename the original
backup back to the missing path. Never merge loose and packed directories.

Open **Project Settings → Diagnostics** with all groups visible and the search
field empty. Use **Refresh** after saves or imports. Retained bytes measure
uncompressed objects outside the live catalog. Compression and shared packs
affect how much space compaction can recover.

Close all readers before running `& $exe --storage compact $project`. Allow
space for a second set of live packs and SQLite vacuum. Failed verification
requires investigation or a known-good backup. Never discard SQLite's WAL.

Run `python tools/benchmarks/project_storage.py EXE NODE_GLB FRESH_DIR`
for each Release build on the same volume. It checks the source digest,
imports the model as a project source, lists assets, edits a material and validates.
`python tools/benchmarks/storage.py WORK_DIR NODE_GLB` measures FULL-sync
catalog configurations and pack access independently. Use `--lz4 DLL` for the
compression sweep. For matched object reads first run
`& $exe --storage convert OLD/Nodes.tproject COPY/Nodes.tproject` in a fresh
destination, then pass `--lz4 DLL --stream OLD COPY/Nodes.tproject` to the
sweep. Independent imports can allocate different identities.
`python tools/benchmarks/storage_recovery.py WORK_DIR OLD_EXE NEW_EXE`
compares interrupted saves in disposable projects.

## Check a saved project

Use **Play Scene** in the editor to test drafts. To check that the saved startup
Scene runs without editor services, launch the development host from the build tree.

```powershell
.\cmake-build-clang-development\TajsPlayer.exe --open .\cmake-build-clang-development\tests\rendering\Lab.tproject
```

`TajsPlayer` reads the project and its assets directly. It shares the editor's
Play simulation and controls and accepts `--frames N` for a bounded run. The
standalone window omits the editor's Inspector and draft checkpoints.
Installing the engine does not package a project for distribution.

## Diagnose a problem

With `$exe` set to the Development executable above, isolate the failing layer.

```powershell
& $exe --open .\cmake-build-clang-development\tests\rendering\Lab.tproject --list-entities
& $exe --graphics-info
& $exe --ui-gallery
```

- **GPU memory** — In Editor Settings, search for **Physical backing limit** or
  a subsystem such as **Mesh pages**. Compare heap backing, pending releases
  and denials in Diagnostics before changing a [budget](ARCHITECTURE.md#device-residency).
  Very low ceilings can prevent required allocations, including editor drawing.
  If the editor cannot start, close it and set the affected
  `gpu_memory_backing_limit_mib` or `gpu_memory.<subsystem>.hard_ceiling_mib`
  entry to `0` in `%LOCALAPPDATA%\Programs\TajemnikTV\TajsEngine\settings.ini`.
- **Project data** — List entities before creating a graphics device. Open a specific
  `.tscene` to distinguish a startup selection problem from a Scene loading failure.
- **Device or driver** — Use `--graphics-info` to inspect Shader Model, D3D12 option tiers,
  queue support, and geometry and visibility format capabilities. The report
  retains native enum values. An unavailable query includes its HRESULT.
  The extended probes run only on request and do not enable renderer features.
  Add `--validate` to an editor or capture run for D3D12 diagnostics. Install Windows
  Graphics Tools if the debug layer is unavailable.
  Run validation from the Development build tree, which includes the matching
  debug layer. For quick player checks use `TajsPlayer --open FILE.tproject --validate=api`.
  Plain `--validate` also enables GPU validation. The driver can spend minutes
  compiling instrumented shaders before the first frame.
- **Editor** — Check Output Log (**Ctrl+L**) for subsystem messages. Use the Gallery
  to reproduce widget behavior outside the workspace.
- **Frame** — Check Diagnostics for the effective provider and completed GPU timings.
  On the GPU page, expand passes to see their measured intervals and primary
  pixel shaders. A shader name describes a recorded pass. It cannot establish
  how many rays entered a branch, or account for additional point and line draws.
  Path Transport and Path Reference can select the same integration shader.
  The viewport sample readout identifies the mode of the completed frame.

  Enable ray counters for a separate draw to check work. The counted pass is
  Path integration, ray reflections, ray AO or directional ray visibility,
  in that priority order. To count AO with ray reflections enabled, isolate
  the Occlusion output. For directional visibility use a raster camera and
  a shadow-casting sun. Disable the higher priority readers and the single
  receiver diagnostic. Local lights and view layers issue separate queries
  outside this count. Counters use the general traversal shader even with
  compressed mesh data. A compressed
  group tests two sets of four child bounds. Direction-reordered groups count
  first choices that differ from ascending physical slot order. Any-hit
  blockers count queries that accepted a blocker, including the last candidate.
  Neither counter measures saved time. Use counters-off frames for timing.
  Use Primary visibility to switch between hardware rasterization and
  software rays. The project stores `primary_visibility` as `raster` or
  `software_ray`. Raster triangles always use a visibility buffer. Remove
  the retired `opaque_shading` key from project settings. For comparisons
  against the historical forward control use the original build and settings.

  Run the hardware comparison with
  `& $exe --test '--gtest_filter=RendererVisibilityPipelineGpu.MaterialResolveComparison'`.
  It times fused and split resolves with the
  same 720p Cornell fixture. Include both material and lighting draws in
  the split cost. The split resolve accepts common opaque triangle materials with
  one lighting target and no inline local rays, receiver diagnostics or
  secondary experiment. Check the effective plan for fallback.

  For rotating 1080p comparisons set `$env:TAJS_FUSION_EVIDENCE='1'` and run
  `& $exe --test '--gtest_filter=RendererLightingFrameHardware.FusionComparison'`,
  then `Remove-Item Env:TAJS_FUSION_EVIDENCE`. Each timing is median/p95
  milliseconds and sample count. Compare complete frames and inspect the
  scene-linear errors separately. For offline Navi 10 shader statistics use
  `python tools/profiling/lighting_isa.py --out .codex/temp/lighting-isa`
  with a fresh output directory, RGA and DXC on PATH and Python msgpack
  installed. Add `--publish-editor` to replace the per-user offline analysis
  in `%LOCALAPPDATA%/TajemnikTV/TajsEngine/Profiles/lighting-gfx1010.json`.
  Point `--assets` at the staged assets of the build under test. Restart the
  editor and expand the relevant stage in Diagnostics → GPU.
  The editor checks the Navi 10 adapter and the compute DXIL hash for
  each TajsPT kernel or both vertex and pixel DXIL hashes for graphics pipelines.
  To compare path schedules, change **Wavefront execution** in the active
  Path Transport or Path Reference group. Restart sampling and check the
  path stage for `PathGenerate` and the additional kernels. A `TraceReference`
  variant indicates fused execution. With mesh proposals available, look
  for `PathMeshLight` and the **Path mesh light** interval before continuation.
  This includes emitter sampling, visibility and evaluation. It skips the
  last bounce. Enable detailed GPU timings for the
  per-dispatch breakdown and per-bounce path counts for the completed
  submission. Slots count dispatched threads in 32-thread groups. Active
  counts live paths at entry, independent of hardware wave size. Roulette
  stops exclude depth limits and rejected scattering. Detailed collection
  adds counting and readback work. Disable it for baseline timings and
  turn off ray counters when timing wavefront.
  Only the analyzed lighting, AO, reflection, local mask and path variants
  have estimates. The register ceiling is an upper bound on occupancy.

  For the private Bistro Exterior benchmark set `TAJS_DEMAND_SCENE` to
  the absolute Scene path. Run `RendererGeometryScaleGpu.DISABLED_LabPathCosts`
  and `DISABLED_LabFusedPathCosts` in the same suite separately with
  `--gtest_also_run_disabled_tests`. The two tests check the selected
  schedule, time complete 320×180 samples and replay with counters.
  Use `DISABLED_LabPathFullFrame` and `DISABLED_LabFusedPathFullFrame`
  for 1080p full-frame timing. Compare the same FOV, primary,
  mesh sampling and sample number across runs.

  For a presented RGP Cache trace,
  `python tools/profiling/rgp_cache.py profile.rgp --frame 32` summarizes
  device samples during the longest submission on that frame. See the
  script for capture options and supported trace format.

  For post-draw normals and motion readback on other outputs, set
  `FrameOptions::capture_guides` before drawing.

  Scene elapsed spans the first through last renderer timestamp inside the
  command list. Never add nested intervals. Work fused in a shader has no
  independent timestamp. When **Local shadow rays** executes, include its
  time alongside **Surface lighting** for a comparison with an inline
  run. Keep the primary sun visibility and shadow-map generation separate.
  History uses compatible completed frames for the
  same renderer, view, settings, shader and dimensions. Each stage includes
  only executions. Tails appear at 100 samples.
  Reproduce with the same Scene, camera, size and settings before comparing captures.
- **GPU memory** — Open the Memory page in Diagnostics or collect a capture report.
  See [View and device lifetime](ARCHITECTURE.md#view-and-device-lifetime) for
  coverage and peak semantics.

## Capture and compare

### Compare normal compression

Open a dedicated linear XYZ normal in the Texture Editor. Choose
**Compression → Auto · normal error** in the inspector or select this
policy during model import review. Check **Selected**, both sampled errors
and the mip payload. The experimental **Angle limit (°)** starts at 5 and
accepts 0 through 180. Editing it reuses the scores. Choose ordinary
**Auto** or a specific format to leave the comparison.

The inspector compares products in the background. Keep the texture open
until the status reports completion, then save. A changed texture, closed
view or different project invalidates the result. The CLI waits for the
comparison. The measurement uses every texel center
and a clamped, trilinear sample at LOD *level* + 0.5 and UV
`((x + 0.75) / width, (y + 1) / height)` for each adjacent mip pair.
The limit applies to these CPU samples against uncompressed RGBA8 XYZ.
Check the highlight in motion separately. Reimport or changing the mip
chain measures the new products. If a replacement loses its stored Z,
dedicated use or eligible dimensions, import review explains the switch
back to ordinary Auto. Check that decision before accepting the import.

### Inspect normal filtering

In an Edit viewport with surface lighting, open the output picker and
choose **Final lighting** or **Direct specular**. The three sections are
independent. Reopen the menu to change one selection at a time.
Use the same camera and light, then move across a minified glossy surface
to check highlight width, brightness and flicker.

| Normal filtering | What changes |
| --- | --- |
| Current | Restore the ordinary material lookup. |
| Mean normal | Shade the mean of four normalized subpixel directions. |
| Variance roughness | Also widen the lobe using the spread of those directions. |
| Four shaded samples | Average four lighting responses. Guides still carry one mean normal. |

| Hemisphere correction | What changes |
| --- | --- |
| Geometric fallback | Use the geometric normal when the direction fails either hemisphere test. |
| Limit BC5 XY | Cap the filtered XY radius before reconstructing Z. |
| Tilt rejected normals | Rotate rejected directions toward the geometric normal. |
| Limit and tilt | Limit BC5 first, then tilt any rejected direction. |
| View-independent | Keep outward mapped normals even when facing away from the view. Tangent and inward directions use the geometric normal. |

| Height map | What changes |
| --- | --- |
| Current bump | Use the original texture coordinates. |
| Limited parallax | Offset the lookup with a shorter shift at grazing angles. |
| Metric relief | Use the chart scale in metres and refine the first detected crossing. |
| Metric relief + sun shadow | Also check the height field toward the primary directional light when shadows are enabled. |

For the height comparison use a linear bump texture with red in [0,1].
The magnitude of the bump scale is the maximum recess in metres. With
positive scale, white is flush and black is recessed. Negative scale
reverses them. Inspect a grazing light and an oblique view. Use an
undisplaced receiver so the same relief does not shadow it twice.
Local lights and indirect paths keep their ordinary visibility. Silhouettes,
picking and depth stay on the original mesh.

Raster visibility supports all three sections. Software primary rays support
hemisphere correction with their ordinary resident-base lookup. Select
**Current**, **Geometric fallback** and **Current bump** to restore defaults.

The choices belong to the viewport. They leave project settings and texture
products intact. Use **Direct specular** to isolate analytic highlights,
then **Final lighting** to see how environment lighting and reconstruction
change the result. With **View-independent**, move the camera across the
mapped horizon. Direct reflection can go dark while the surface stays
visible. Indirect approximations may still contribute. Secondary hits
and Path Reference keep the ordinary rule.
See [normal filtering](ARCHITECTURE.md#materials-and-curves) for limits.

### Compare renderers

In an Edit viewport choose **Capture → Compare renderers**. The dialog
freezes the current Scene, including unsaved edits and preview time.
Choose primary visibility and shadows independently for A and B. Lighting,
linear depth and surface IDs are always included. Add base color, normals,
UV0, emission, triangle ID or the current light slot's shadow visibility.
**Capture both** starts a background job. You can keep editing while it runs.

Choose **Capture → Open last comparison** when the job finishes. Switch
between side by side, wipe and difference. The report opens on the largest
numeric difference or the first different ID. For arbitrary pixels in a
local report, choose **Load raw files** and select the files named below
the images. You can select all the Run's PFM and U64 files at once. The
viewer verifies the bytes before displaying samples. Click either image
and use the arrow keys to step between pixels. Depth and surface diagnostics
use both ID files to mark missing hits and different entities. You can
still inspect both images when there are no matching foreground pixels.

Choose **Triangle ID** to check whether both variants hit the same triangle
on the same entity. The report separates different section rows from
different triangles within a row. Row numbers apply to this frozen set.
Other surface diagnostics still compare all matching foreground entities.
Add `--output triangle-identity` for the same check headlessly.

**Capture → Show experiments folder** opens the local bundles beside
`settings.ini`. Keep the whole bundle. It may contain unsaved content and
source archives. Its `experiment.json` describes the frozen inputs under
`inputs/`. The initial Run is in `first/`. Open any Run's `index.html`
for the viewer, `run.json` for actual providers, fallbacks and timings, and
`A-capture.json` or `B-capture.json` for the detailed renderer report.

For a saved Scene or the startup Scene of a project, use the same path
headlessly. This example uses the staged Development fixture.

```powershell
$bundle = Join-Path '.codex/temp' ([guid]::NewGuid().ToString())
$scene = '.\cmake-build-clang-development\tests\rendering\Content\Levels\Cornell.tscene'
& $exe --experiment --open $scene --size 640x360 --capture-dir $bundle `
    --primary-visibility raster --compare-primary-visibility software_ray `
    --technique hard --compare-technique hard --output normals --output uv0
& $exe --replay-experiment $bundle --capture-dir (Join-Path $bundle 'second')
```

Replace `$bundle` in the replay command with an editor bundle to reproduce
its working state. Choose a new destination for every Run. Add `--validate`
to request GPU validation only for targeted debugging. Shader preparation
can take minutes and consume substantial memory. Review `condition_changes` for a changed
executable, shaders, device, driver or validation state. A missing original
Run is reported. Missing or altered frozen inputs stop replay.

With no variant flags, A uses the Scene's settings and B switches primary
visibility. Setting only `--compare-technique` keeps the same primary
visibility. Shadow choices are `hard`, `filtered`, `soft`, `ray` and `off`.
Repeat `--output` once per diagnostic. Use `--debug-light SLOT` with
`--output shadow-visibility`. To change the initial framing use
`--capture-camera ID` or `--capture-camera bounds`.

The [matched capture rules](ARCHITECTURE.md#matched-edit-captures) fix the
sampling, geometry and histories. Wall time includes readbacks and encoding.
GPU time describes the final draw only. For performance claims use the
[benchmark procedure](#publish-a-matched-comparison).

### Capture fixtures

Use the checked-in [rendering fixtures](../tests/fixtures/rendering/)
so local Lab edits cannot change the input. With `$exe` from
[Choose a build](#choose-a-build), run the [fixture checks](../tools/validation/rendering_fixtures.py)
to import and reopen the Cornell, Material and Penumbra sources in fresh projects.

```powershell
$run = ".codex/temp/fixture-check-$([guid]::NewGuid().ToString('N'))"
python -B tools/validation/rendering_fixtures.py --exe $exe --output $run --import-only
```

For GPU capture and replay, omit `--import-only` and use a new output directory.
Inspect `report.json` in that directory for the source hashes and step results.
The [contribution tests](../tests/native/renderer/frame_plan.cpp) check ownership.
The [light visibility tests](../tests/native/renderer/light_visibility.cpp)
exercise receiver and blocker behavior.

To capture the existing native Lab fixture directly, use the staged Scene.

```powershell
$level = '.\cmake-build-clang-development\tests\rendering\Content\Levels\Cornell.tscene'
& $exe --open $level --size 320x180 --capture-dir .codex/temp/docs-capture --capture-report .codex/temp/docs-capture/report.json
```

Use `--output path-reference` for the project's **Path Reference** sampling
settings. `--path-samples COUNT` also selects that output and overrides the target.
Either form accepts `--path-bounces COUNT` to override the bounce limit. Captures
always stop at a finite target and save raw scene-linear radiance. Keep the report
with the image to identify the actual seed, batch size and bounce count.

Use the viewport output picker or capture one diagnostic with `--output` and
`--linear`. The PFM preserves numeric channels before preview colouring.
`linear-depth` measures axial depth in metres. `ray-hit-distance` measures
primary distance from the eye (orthographic uses the near plane). For
`trace-type`, zero means background, 2 visibility buffer
(cyan), 3 software primary (orange). This is the frame provider, including
any specialized raster tail. `material-id` identifies a one-based source
row and can differ between placements sharing a material.

For an imported Scene without a useful camera, `--capture-camera bounds`
frames the mesh bounds for this capture only. Check that the selected
material is visible. Framing the entire Scene can hide small details.

Use `--composable-outputs --technique hard --linear` with a capture directory
and report to inspect the viewport outputs on one scene publication. This
overrides the view's transport and preserves project settings. Unavailable
outputs retain their report and have no artifacts. Surface IDs use a
row-major little-endian unsigned 64-bit file (`.u64`) to preserve entity
identity. Use `--primary-visibility raster` or `--primary-visibility software_ray`
for a view-only override. Capture Path Reference separately with
`--output path-reference`. For example, inspect a standalone Lab scene with
`python tools/validation/output_audit.py --project projects/Lab/Content/Imported/glTF/MultiUVTest/MultiUVTest.tscene --camera 4 --primary-visibility raster --all`.
Standalone scenes use native 854×480 and a 16-sample, four-bounce reference.
The combined Lab stress view uses 320×180 and a one-sample, two-bounce
reference. An unavailable output records its reasons and leaves the audit
incomplete.

For triangle-only scenes, `triangle-identity` returns the one-based row
and the low and high 16-bit halves of the zero-based local triangle index
in RGB. Zero red means background. Compare row and triangle numbers only
with matching publications, detail selection and placement order.
`surface-id` returns the entity ID in red. Triangle-only visibility buffers
retain the local primitive and front-face flag in green and blue. Other
providers report −1 for both unavailable channels on covered pixels.
Use the integer readback API above the exact float ID range.

UV0, vertex normal and tangent inspection use the selected primary path.
PFM stores RGB only. Use native readback for tangent handedness and
other alpha-channel diagnostics.

Use `--output shadow-visibility --debug-light 0` for the first light slot.
Black includes receivers outside its influence. Direct and environment
views isolate opaque receiver responses. Environment views evaluate standalone
environment lighting before indirect replacement. Do not sum those views
with the resolved indirect terms. `final-hdr`, `scene-luminance` and
`invalid-values` inspect composed radiance. Red marks NaN and green marks
infinity. `pre-exposure` is unity for the current unscaled storage.
The viewport diagnostics panel reports probe coverage, oldest retained
probe age and temporal frames since reset when active.

To inspect an indirect term, add `--output lighting --linear` and
`--indirect-view diffuse-weights`, `diffuse-radiance`, `specular-weights`
or `specular-radiance`. Use composable lighting. Choose `specular_indirect` from
`environment`, `screen_space` or `ray_traced`. Choose `diffuse_indirect` from
`environment`, `screen_space` or `probes`. Environment alone
provides a control with no scene tracing. In a weight image,
RGB identifies screen, world (probes or rays) and remaining environment.
Check `indirect_work` in the report for the query limit, probe age, reflection
slots and retention. Actual reflection requests and queries require counters.

To inspect one shadow, use `--shadow-receiver X,Y,LIGHT` with
`--output lighting`, one explicit shadow technique and `--capture-report`.
Pixels start at the top left of the internal render grid. Slot zero is the
first directional light. The other lights follow in scene order from one.
Use one Scene with composable raster lighting on triangles and no GPU
particles. On a camera route the request applies to the last draw only.
Read the `shadow_receiver` light ID, source and ray result separately. A
null caster alone does not establish visibility. The probe describes the
opaque or masked receiver at camera depth. When ordered layers execute,
`composited_entity` reports the picking ID at that pixel after composition.
A pane can cover the receiver and have a different ID. Two surfaces can
also share an entity. Keep instrumented captures out of timings.

For a separate CPU caustic estimate run
`TajsEngine --open Scene.tscene --export-caustics NewFile.pfm`. Use a new
destination and a fully resident Scene with a camera and an active directional
light. Inspect the reported flux and skipped paths. The first active directional light
emits 256 × 256 stratified photons. The estimate follows up to six smooth
mirror or solid glass events and gathers within 8 cm. It treats roughness
up to 0.06 as a delta lobe and unsupported materials as opaque blockers.
The PFM contains only the estimated caustic contribution.

Use `--open FILE.tproject --list-render-settings` to see authored values,
defaults, changes and project-level reasons a setting is inactive. Use
`--list-setting-schema` for valid keys, units and choices. The capture report
records requested and effective options for the actual view and adapter.
`authored_settings` includes retained choices, `inactive_settings` explains
project dependencies, and `requested_settings` includes view overrides.
`view_overrides` lists differences from the projected project request.
It is null when no project settings are attached. Compare `capabilities`
with `denied_resources` to distinguish unsupported features from optional
allocations denied during the recording.
Check `effective_settings`, `providers` and `fallback_reasons` for what ran.
An unavailable view has no effective settings.

**Replaced project settings.** The current schema rejects these retired
values so saving a disabled method no longer destroys its selection.

| Retired setting or convention | Current control |
| --- | --- |
| `shadow_method`, `diffuse_indirect` or `specular_indirect` set to `off` | Set `shadows_enabled`, `diffuse_indirect_enabled` or `specular_indirect_enabled` to false. |
| `reconstruction_method` set to `none` | Set `reconstruction_enabled` to false. Keep `taa` or `fsr`. |
| Compact BVH8 and `ray_traversal_order` | Select Compressed BVH8 for explicit links and direction-based traversal. The compact path specialization failed reference parity. |
| Shadow `near_rays_far_maps` and `shadow_ray_distance_m` | Select a map method or ray tracing. The transition depth and adaptive reflection allocation experiment were removed to isolate estimator costs. |
| Diffuse `coordinated` or `screen_then_probes` | Select `probes` for world coverage or `screen_space` for visible surfaces. |
| Specular `hybrid` or `screen_then_rays` | Select `ray_traced` for world hits or `screen_space` for visible surfaces. Each method owns its lobe independently. |
| Zero LOD error, mesh page budget or mip upload budget | Use `static_mesh_lod_enabled`, `mesh_paging_enabled` or `mip_streaming_enabled`. |
| Zero FSR sharpness or instance rebuild threshold | Use `fsr_sharpening_enabled` or `ray_instance_rebuild_enabled`. |

Choose positive values for retained limits and strengths. Zero shadow and
indirect work limits still mean unlimited work. All previously supported
estimators remain available. No additive reflection mode or strength control
is provided.

For BVH experiments check the bound atlas mesh counts, binary fallbacks and
node bytes under `uploads`. A shared atlas can include other views' meshes.
Offline capture waits for complete ray geometry, so it cannot measure
interactive background build latency.

```powershell
python tools/tajs.py benchmark lab --exe $exe --reference-level $level --out .codex/temp/docs-bench
```

The benchmark checks reference replay and measures raster error against the reference.
Pass `--scale-scene` for the optional culling comparison. Use
`python tools/tajs.py benchmark lab --help` for sampling and trial controls.
For performance comparisons use the same Release binary configuration, adapter,
inputs and warmups, with graphics validation disabled.

### Check surface contracts

Start with the cases relevant to the change. These filters select existing
controls for [surface exercises](DESIGN.md#exercising-surface-contracts).
Use a Development build and the [test prerequisites](#test). Inspect the
selection with `--list`, then omit it to run the selected group.

```powershell
python tools/tajs.py test --list --filter 'PlacementSurvivesPageExpansionAndReordering|ReliefCameraChangesPreserveFixedReaders'
python tools/tajs.py test --list --filter 'SourceProjectionDistinguishesContactAndAmbiguity|SourceProjectionFollowsReaderAndSurfaceChanges'
python tools/tajs.py test --list --filter 'LinearMipDemandUsesEachBindingAndProtectsSharedPins|SharedMipProgressUsesTheFundingView|SharedPromotionSurvivesClosingUploaderAndRepeatedReplacement'
python tools/tajs.py test --list --filter 'CameraPagePressureRecoversExactSourceWhenItFits|MovingCameraConsumesBoundedFeedback'
python tools/tajs.py test --list --filter 'RendererL4VisibilityGpu[.](OpaqueBlocker|MovingBlockerAndLight|TexturedMask|GrazingThinBlocker)'
python tools/tajs.py test --list --filter 'GeometryQualitySweep|OffscreenCutoutShadowsDuringMipPromotion|MixedPageNeedsAnExactBlocker'
```

The [geometry cases](../tests/native/renderer/geometry_comparison.cpp)
separate placement tracking, fixed readers, exact recovery and feedback.
Check whether the run actually shifted a live ray row. The
[receiver probes](../tests/native/renderer/indirect_route.cpp) exercise
the current correction. They do not compare alternative representations.
The [texture cases](../tests/native/renderer/textured_scene.cpp) exercise
shared pins and transfer lifetimes. Extend the relevant sequence for a
layered edit or a different order of view updates.

For [shadow detail](DESIGN.md#checking-shadow-detail), use the
[known blockers and masks](../tests/native/renderer/l4_visibility.cpp).
Check the effective light and provider. Use the [receiver probe](#capture-fixtures)
to explain an endpoint. It cannot certify the whole route. A fixed hard
map can reveal a change in its consumers even if it cannot resolve the
feature under study.

For [expected differences](DESIGN.md#expected-visual-differences), start
with `GeometryQualitySweep`. It varies camera error and texture availability
over unlit relief and seams. Inspect actual cuts and mips. Extend the route
with the intended lighting, motion and history before drawing conclusions
about final appearance. The [off-screen cutout](../tests/native/renderer/material_coverage.cpp)
checks shadows during mip promotion. The [mixed page](../tests/native/renderer/shadow_segment.cpp)
checks evidence for an exact blocker. Neither establishes streamed
secondary shading.

Record the changed input, expected answers, observed work and missing
counters. A final capture can miss an earlier rebuild. Compare matched
poses with [interactive geometry demand](#interactive-geometry-demand)
and [motion regression limits](#motion-regression-limits). Check whether
a diagnostic forced full residency or changed the provider. Keep such
replays separate from the interaction being qualified and from timings.

### Interactive geometry demand

Run the controlled motion and pressure checks with
`python tools/tajs.py test --filter 'MovingCamera(ConsumesBoundedFeedback|RejectsOldRequests|TransfersDemandBetweenSurfaces)|SharedDemand|FeedbackRetriesAtRest|RequestCapacityIncludesLastPlacement'`.
The separate Lab route takes a local native Scene. From the repository root
with CarConcept imported into Lab, run

```powershell
$env:TAJS_DEMAND_SCENE = "$PWD\projects\Lab\Content\Imported\glTF\CarConcept\CarConcept.tscene"
& .\cmake-build-clang-development\TajsEngine.exe --test --gtest_also_run_disabled_tests --gtest_filter=RendererGeometryComparisonGpu.DISABLED_LabDemandRoute
```

This route frames the bounds, warms the view and queues 96 moving frames
at 1280×720 with a 256 KiB payload budget. Each pose advances 1/30 m
and turns 0.01 radians, simulating 2 m/s and 0.6 rad/s at 60 Hz. Submission
runs unpaced. The test requires visible geometry, unmet detail, GPU demand
and zero CPU votes during the walk. Votes repeat across selections. Upload
counts and staging bytes measure actual transfers. Exact recovery is off.
A separate replay compares four moving cuts with six frames at rest at the
same budget and with unpaged source geometry. Depth is view-axis distance
at matching entity and primitive hits in the primary visibility buffer.
Draw time includes queue backpressure. Recording and selection are CPU
subsets. The culling interval includes page requests and other culling work.
Pinned-only time sums scene GPU intervals with unmet requests and no
resident detail. Memory peaks cover the device lifetime including warmup.
Compare the same Scene revision, build and adapter.

Use the same environment variable and command with these GoogleTest filters
for separate experiments. Run timings without validation or concurrent GPU work.

| Filter | Workload |
| --- | --- |
| `RendererGeometryScaleGpu.DISABLED_LabDetailRoute` | Five alternating pairs of 1,000 queued draws per provider at 1920×1080. Compare exact and pressured camera cuts. Report unmet detail alongside draw and GPU tails. |
| `RendererGeometryScaleGpu.DISABLED_LabPassCosts` | Set `TAJS_DEMAND_SCENE` to an absolute native Scene path. Compare screen AO, ray AO at two radii and four-bounce, one-sample software-primary Path Transport and Path Reference at 320×180. Uses a bounds camera at 60° and 20° vertical FOV with reset history. Reports 12 measured frames per mode after three warmups, then checks a separate counter replay against linear output. |
| `RendererGeometryScaleGpu.DISABLED_LabPathFullFrame` | Use BistroExterior via `TAJS_DEMAND_SCENE`. Measure three full frames at 1920×1080 with four bounces. Software primary compares uniform TLAS loads off/on/on/off and checks the accumulated linear pixels after each run. Check one scene submission, total pixel samples and the active kernel family for software and raster primary. |
| `RendererGeometryScaleGpu.DISABLED_LabPathCosts` | Use BistroExterior via `TAJS_DEMAND_SCENE` and the same two views. Compare Path Transport with software and raster primary visibility at one, two and four bounces, plus four-bounce Path Reference. Check linear output and work against the counter replay. The software4-next row times the second sample separately. The software7 and software7-mesh rows exercise repeated roulette decisions with and without mesh proposals. Compare each row to its matching schedule counterpart. Raster primary changes jitter. Depth one still includes material and direct lighting work. |
| `RendererGeometryScaleGpu.DISABLED_LabRayAO` | Use the BistroExterior Scene via `TAJS_DEMAND_SCENE` and the same 20° camera. Measures the isolated 0.25 m AO pass with strength 1. Compares fixed direction subsets, TLAS builders and indexed storage. Compares static cycles and a CPU spatial filter against the 12-ray mask. Disabling blended and masked alpha can change visibility and is a workload control only. |
| `RendererGeometryScaleGpu.DISABLED_LabIndexedMaterials` | Run on AlphaBlendModeTest, CompareAlphaCoverage and CarConcept with their native materials. Compare raster memory before enabling rays, entity IDs, linear images, separate ray counters and GPU pass timings for expanded and indexed streams. |
| `RendererGeometryScaleGpu.DISABLED_LabIndexedReplacement` | Compare expanded and indexed ray payloads, check mapped and ray shadow images, then replace a mesh while holding the prior submission. Uses neutral materials and up to 1.5 million unique triangles. Set `$env:TAJS_GEOMETRY_FULL = "1"` in a fresh shell to request all eligible meshes with a device headroom check. |
| `RendererGeometryHierarchyCpu.DISABLED_LabHierarchy` | Compare candidate cuts with source samples and modeled storage on the CPU. This does not measure GPU traversal cost. |

For the material comparison, point `TAJS_DEMAND_SCENE` at each imported
Scene in turn, for example
`$env:TAJS_DEMAND_SCENE = "$PWD\projects\Lab\Content\Imported\glTF\AlphaBlendModeTest\AlphaBlendModeTest.tscene"`.
The fixed 320×180 view uses a directional light if the Scene has none.
Each pair reverses execution order. Each timed pass collects 40 frames
after five warmups. The software primary and shadow passes include hit
processing. CompareAlphaCoverage tests masking and path transport. Check
the reflection query count before interpreting a reflection timing.
The separate descriptor probe records the change in local adapter usage
while holding eight sets of frame heaps. It is sensitive to driver reuse.

### Path scaling

Use `python tools/tajs.py benchmark motion --route cornell --path-sweep 128 --size 160x90 --frames 24 --warmups 6 --instrumentation timing`.
Repeat with `--instrumentation rays` separately to collect nearest and any-hit
query counts. Throughput divides actual pixel samples or queries by the
sum of scene GPU intervals. The reference stays native. Lower resolution
outputs use pixel-centred bilinear interpolation in linear RGB for comparison.
The reported sample rate is per draw. The endpoint accumulates all draws,
including warmup, with the same camera and seed.

### Motion regression limits

For a single motion route, pass `--limits limits.json`. Use the following
shape with thresholds calibrated on the same adapter, build type, route,
internal resolution and instrumentation. These example numbers are not
project defaults.

```json
{"repacks":0,"p95_ms":16.67,"worst_ms":33.34,"peak_bytes":7000000000,"peak_committed_bytes":7000000000}
```

Timing and atlas limits exclude warmup. Memory peaks include startup.
A limit violation leaves the measured route, limits, executable revision,
poses and effective setting changes in `motion.json` and returns failure.
Use a checkout with Git metadata for revision-stamped benchmarks. Route
captures include the full ray mesh table only at the endpoint. Mesh and
texture payloads describe the last publication and exclude heap padding,
temporary replacements and unrelated GPU allocations.

### Geometry experiments

Use the native test filter with `PreviousDepthCompleteFrameCost`,
`OcclusionQueryCostAndCoverage` or `FoliageImpostorQualification`.
Compare whole GPU frames with and without query instrumentation.
Passing samples include overdraw. For foliage, check coverage disagreement
and linear color error at every angle before interpreting speedups.
The card fixture is a synthetic control and does not change imported assets.

### Profiling shader workloads

Run `python tools/tajs.py benchmark render --profile-shaders` for controlled
comparisons of direct components, texturing, layering, split material
evaluation and primary visibility. Read `shader-trials.csv` alongside the
linear checks and Cornell path counters in `render.json`. Signed differences
include shader specialization, memory traffic and scheduling changes. They
cannot be summed or interpreted as timings of individual instructions.

### Reading submission costs

The viewport HUD and **Diagnostics → GPU** use completed scene frames.
FPS is the reciprocal of the smoothed interval between recording starts
for successful frames of the same view. The interval includes pacing and
backpressure. Scene GPU measures only the timestamped renderer interval.
UI redraws, generated presentations and overlay refreshes contribute no
new samples. A settled view retains its last reading until rendering resumes.

Expand **Viewport frame interval** on Overview or Presentation for one
pair of recording starts. Compare fresh and reused presents, scene recording,
composition, Present and editor waits. This interval can differ from smoothed
HUD timing. Process-wide waits can overlap worker execution. The remainder
excludes the union of measured CPU intervals. GPU time runs concurrently
and Present return does not measure display time. Check for partial records
before attributing a stall. In exported capture analysis, `queue_evidence`
links verified scene intervals to matching GPU submission envelopes and
UI work when available. Calibration age includes CPU work before submission.

With **GPU stage queries** enabled, select a completed frame on
**Diagnostics → Timeline**. Zoom and move earlier or later to compare
recording, the CPU submission bracket, Present and GPU passes against
the same recording start. Fit restores the whole interval. The overlay
requires matching queue calibration. Submit includes instrumentation
after calibration. A negative delay means GPU execution may have started
before submission returned. Gaps between viewport lists may contain
other work. Process-wide waits do not establish that the GPU was idle.

The view filter follows the scene viewport by default. Choose a specific
view to pin it, **All views** to inspect other documents, or **Follow scene
viewport** to resume tracking. A session records the selected view and host
filters at capture start. Raw records still include other views. Process-wide
CPU scopes and editor updates remain separate from viewport recording time.

Enable **GPU stage queries** and **Detailed GPU timings** in project
diagnostics to inspect nested work. Expand stages for draws, shadow
cascades, local light faces and updated regions, pyramid mip levels,
denoiser iterations and other recorded operations. Batched page regions
share one interval. Children are included in their parent. Setup, barriers
and unmeasured commands can leave a remainder. A frame accepts 512 child
intervals and reports truncation. Extra queries perturb timing, so disable
detail for normal performance runs. Camera routes and diagnostic benchmark
samples expose `gpu_details` with zero-based parent indices within each frame.

Expand a GPU timing group in Diagnostics to see its stage intervals and
geometry submissions. The parent covers disjoint intervals within the
selected frame. History aggregates those intervals per frame before
computing percentiles. Scene time includes gaps between measured stages.
Do not add the command-list envelope or scene total to the stage times.

On **Diagnostics → Hardware**, choose **Use frame as B** to keep a
completed viewport frame, then **Pin B as A** and select a second frame.
Use **Use frame as B** again to compare stage timings and shader details.
Hardware captures replace B directly. Pinned samples survive history
eviction for the lifetime of the editor. Deltas require the same provider,
project generation, view, GPU and resolution. Check camera, scene and
settings changes before interpreting single-frame differences.

For AMD hardware captures, put RadeonDeveloperPanelCLI on PATH and close
other Radeon Developer Panel sessions. Start one editor under the launcher
so the profiler connects during D3D12 initialization. Use a new output
directory each time and leave the launcher running until the editor exits.

```powershell
python tools/profiling/viewport_capture.py --out .codex/temp/viewport-1 -- $exe --editor --open .\cmake-build-clang-development\tests\rendering\Lab.tproject
```

With GPU stage queries enabled and the viewport rendering continuously,
choose **Profile viewport** on the Hardware page. Each request saves a raw
`.rgp` trace and a cache summary. The reader supports the uncompressed
RDF v3 Cache group from RDP 3.5.1. Counts cover device samples in the
submission containing the viewport and may include other work. A detached
Diagnostics repaint can be deferred by up to 400 ms while targeting the
next Present. Captures without a unique viewport timestamp match are
rejected. Inspect
`rdp.log` if capture fails. Capture can change GPU clocks and timing, so
measure ordinary performance in a separate session.

Single-pass GPUPerfAPI capture is opt-in. Use a build configured with
`TAJS_GPA_SDK_ROOT`. The RX 5000 driver timeout risk also applies in the
editor. Only after separately qualifying the installed driver, set
`TAJS_VIEWPORT_GPA_DRIVER_QUALIFIED` to its dotted package version and
`TAJS_VIEWPORT_GPA_DLL` to the absolute path of the trusted DX12 GPA
library before editor launch. This version is a user attestation. Leave
both unset during normal use and external RGP captures. Choose a discrete
counter and profile an active scene viewport. The sample covers the next
level recording, excluding editor composition and presentation. A settled
viewport needs a redraw. Streaming-only counters and counters requiring
replay are unavailable in this mode. Compute active-lane percentage can
also reflect a partially filled wave. Local bandwidth is estimated from
bytes and viewport GPU time. Neither GPU busy time nor the compiler's
register limit measures achieved CU occupancy.

Bindings count geometry buffer sets. Indirect calls can emit zero or more
draws. `primitive_base_calls` counts the subset that supply a triangle
offset through the command signature. Check this and total calls when CPU
recording changes with cluster culling. Candidate capacity is an upper
bound. Enable **GPU draw counts**
in diagnostics settings for asynchronous counts of compacted commands
and rejected bounds by culling dispatch. These counts describe the
producer, including ranges skipped by a consumer or drawn directly.
Compare ordinary timings with this option disabled. The native benchmark
uses a separate instrumented replay. Camera route reports include
`geometry_submissions` for each sample.

### RDNA1 direct-lighting qualification

Run these commands separately with the GPU otherwise idle. Use a fresh
output directory for Lab. Its snapshot, HDR images and raw captures need
several GB of free space.

```powershell
python tools/tajs.py benchmark render --qualify-direct
python tools/tajs.py benchmark lab_direct --out .codex/temp/lab-direct
python tools/tajs.py benchmark lab_direct --benchmark-sun --out .codex/temp/lab-sun
```

The presented workload uses a native 1920×1080 visibility buffer, textured
indoor panel, emissive geometry, directional light and three spotlights with
hard shadow maps. Indirect lighting, sky, AO, transmission, media, reconstruction
and generated frames are disabled. The gate checks effective settings and
map generation, then measures steady frames with normal shadow cache reuse.
It runs three fresh processes with 36 discarded warmup frames and 120 timed
frames each. Read `qualification` in `render.json`.

| Steady p95 | Budget |
| --- | ---: |
| Camera culling and primary visibility | 4 ms |
| Shadow culling, maps and separate visibility passes | 4 ms |
| Material evaluation and direct shading together | 6 ms |
| Remaining allowance including preview and copy | 2.67 ms |
| Complete GPU interval and serialized CPU frame, each | 16.67 ms |

The split control allocates 3 ms each to material evaluation and direct
lighting. Inline shadow sampling is charged to lighting. The split and
fused endpoints must agree within 0.2% scene-linear RGB relative RMSE.
This limit tests two executions of the same workload. It sets no quality
target for simplified geometry, streamed textures or shadow detail.
The remaining allowance is enforced through the complete frame limit.
No percentile is derived by adding other percentiles. The memory check
compares both peak tracked allocations and sampled DXGI local usage with
the device budget. They overlap and must never be added together.

Lab runs a separate offscreen survey of every Scene using a temporary copy
of the project database and asset packs. The default `--geometry-policy source`
uses full source detail. Use `--geometry-policy gpu` to request TajsGeometry
at 0.5 pixels with a 32 MiB page budget. Both enable cluster and frustum
culling. In `lab.json`, `gpu_detail_scenes` lists eligible scenes with paged or
dense placements in every measured frame. This measures routing. A placement
may still be off camera or resolve to full detail. Check `geometry_sections` for
the remaining placements and inspect the report for repeat
differences, black images, fallback decisions, memory and timing outliers.
Unlit or empty views provide no evidence for illuminated receiver performance.
The optional `--benchmark-sun` comparison replaces the extracted analytic
lights with one shadow-casting directional light (5 lux, direction
−0.36, 0.48, −0.8). Keep this control separate from authored illumination.
The survey does not impose a universal scene time limit.

### Publish a matched comparison

Use the [method contracts](ARCHITECTURE.md#supported-rendering-combinations)
to identify the intended estimator and the [regression fixtures](#capture-and-compare)
to check correctness. Keep the fixture definitions and benchmark runner
identical across builds. If a new fixture is needed, apply it to the control
as well. Record local differences and the executable and shader identities
for both runs. A commit alone cannot identify a modified build.

Run the control before changing the implementation. Keep the entire output
directory, including its PFMs. The following PowerShell commands retain the
control report path for the candidate run on the same host.

```powershell
$control = Join-Path '.codex/temp' ([guid]::NewGuid().ToString())
python tools/tajs.py benchmark render --qualify-direct --out $control
if ($LASTEXITCODE) { throw 'Inspect the control report before comparing' }
$baseline = (Get-Item "$control/render-*/render.json").FullName
# Build the candidate with the same preset and unchanged fixture inputs.
python tools/tajs.py benchmark render --qualify-direct --compare $baseline
```

The comparator requires a passing baseline and matching identities. If the
control misses a budget, retain the failure. Run both builds independently,
verify the host, build configuration, per-case identity, repeat counts and
image checks, then label the comparison as a manual review. A changed fixture
hash requires a separate series even when the final images match.

Publish a compact table on the owning issue. Include the revision or binary
hash, device and driver, internal and output sizes, effective methods, sampling
protocol, median and tail GPU times, run spread, linear error and budget
verdict. Report regressions and cold stalls. Distinguish elapsed GPU frames
from stage costs and editor presentation. Associate each proposed cause with
a controlled change or counter. Record untested cases and remaining uncertainty
alongside the [validation results](#test). A passing control or a selectable
setting cannot qualify another workload.

### Renderer benchmark suite

Run from the repository root on a quiet machine. The CLI builds the selected
test-enabled preset once and launches the embedded native tests. Development
uses RelWithDebInfo. Release remains test-free.

```powershell
python tools/tajs.py benchmark render --list
python tools/tajs.py benchmark render --profile-shaders --size 1280x720
python tools/tajs.py benchmark render --fixture directional --fixture geometry --fixture coverage
python tools/tajs.py benchmark render --fixture directional --fixture directional-software
python tools/tajs.py benchmark render --fixture directional-depth --fixture geometry-depth --fixture directional-cpu
python tools/tajs.py benchmark render --out .codex/temp/baseline
python tools/tajs.py benchmark render --fixture streaming --compare $previousRenderJson
python tools/tajs.py benchmark render --geometry-policy source --size 1920x1080 --fixture geometry --fixture streaming
python tools/tajs.py benchmark render --geometry-policy gpu --size 1920x1080 --fixture geometry --fixture streaming
python tools/tajs.py benchmark render --geometry-policy gpu --pair-source --size 1920x1080 --fixture geo-grid-motion --runs 5 --warmup 36 --frames 204
```

For matched geometry trials, select the same raster fixtures with
`--geometry-policy source` and `--geometry-policy gpu`. Both use visibility-buffer
shading and GPU frustum culling. Source keeps authored triangles. GPU requests
cluster selection with 0.5 px error and a 32 MiB page budget. The streaming
trial uses the same 128×128 panel and wider traversal on both sides, with
0.002 px error and 256 KiB on the GPU side to force page replacement. The
ordinary streaming fixture retains its 48×48 panel and 16 KiB budget.
Use `--compare` only for repeats of the same policy.

For geometry ID fixtures, `--geometry-culling` accepts `frustum`, `ordered`
(first submission range followed by Hi-Z recovery) or `history` (previous
depth prediction with ordered replay of survivors). History needs a cold
frame to build its pyramid. Use `--geometry-instances 8192` with `geo-grid`,
`geo-overlap` and `geo-occluded` to exercise multiple indirect blocks.
Equal-size overlap leaves the conservative border open. The wider front
box in `geo-occluded` covers the rear layers and their border. In
`geo-partial`, the wall covers the left stack and leaves the right stack
exposed. Both stacks share the same instanced mesh. Compare
the diagnostic IA primitive counts alongside ordinary GPU timings.
The culling dispatch tests the full table even when a draw uses a subset.

Use `--geometry-culling off` with geometry ID fixtures and their `-z` depth
controls for full detail without GPU frustum, cluster or occlusion culling.
This control rejects GPU detail selection, paging and static mesh LOD.

Use `--fixture geo-occlusion-route --geometry-instances 8192` to orbit a
static stack from both sides. Poses 2 and 8 expose the rear layers, then
3 and 9 hold the view. Compare the per-pose GPU distributions and diagnostic
images across methods. Camera motion must keep the same scene revision.

With no selection the suite runs every [fixture](../tests/support/benchmark_scenes.h).
The clear case opens a window and presents a cleared back buffer. Scene cases
run offscreen by default. Add `--present` to copy the renderer preview to the
swap chain and call Present without VSync. Use `--size 1920x1080` for larger
16:9 raster workloads. Internal and output dimensions must match. Reference
cases retain their own film proportions and fit a complete eight-bounce,
one-sample update in each submission.

| Comparison | Controlled change |
| --- | --- |
| Empty, unlit, PBR | No geometry, one unlit triangle, one standard triangle with no incident light |
| Directional, geometry, coverage | 1 or 4,096 triangles at half coverage, then one at one-eighth coverage |
| Directional-depth, geometry-depth | Use ordered-prefix Hi-Z. Require camera culling, depth and triangle IDs, pyramid generation and occlusion culling |
| Geometry-split-depth | Same 4,096 triangles and attributes with a distinct vertex per index |
| Geometry-degenerate-depth | Append 4,096 zero-area primitives without adding vertices or pixels. Measures early rejection and assembly, excluding filled-triangle setup |
| Directional-cpu | Submit the same triangle without GPU frustum culling |
| Directional or point with -software | Compare raster and software primary with the same analytic light and receiver |
| Many-spread-raster, many-overlap-raster | Raster controls for the same 32 lights without receiver lists |
| Directional, textured, layered | Add a checker, then a second masked material |
| Point, spot, point-cluster | Cone restriction and receiver list construction |
| Many-spread, many-overlap | Same 32 lights, ranges and powers. Vary lateral spacing to exercise tile overflow |
| Shadow-off, shadow-static, shadow-moving | Same caster with visibility off, reusable maps, then moving geometry |
| Cornell, material, penumbra, energy | PBRT rooms and swatches, area-light shadow and diffuse white furnace |
| Studio and courtyard | Authored interior and exterior from the generated rendering project |
| Indoor, outdoor, dynamic, streaming | Stationary controls, moving geometry and lights, then camera-driven mesh paging |

Each repeat uses a fresh process. Setup covers device, surface, fixture and
renderer initialization. Cold means first publication and draw with fresh
engine caches. Warm repeats that pose immediately. OS and driver caches stay
intact. The default then discards 36 warmup submissions and measures 120
stationary or changing frames, repeated three times. Routes loop every 12
poses with no wall-clock animation. Short runs are flagged in the report.
Start with `summary.csv` for one row per fixture and phase. Keep the output
directory including the native samples and scene-linear PFMs.

- `render.json` reports median, nearest-rank p95 and p99, sample standard
  deviation, per-run medians and their spread. Check counts for sparse stages.
  CPU frame time covers preparation, command acquisition, recording, submission,
  optional Present and the final wait. Preparation includes any blocking uploads.
  Present measures the API call. Display latency and asynchronous throughput
  require separate studies.
- GPU `frame` measures elapsed time from the first upload or render list to
  the end of the last direct list, including any gaps. `covered` is the union
  of those list intervals. Both use the queue's existing timestamps and
  require full fence coverage. `direct_list` covers the final list with any
  preview copy. `scene` covers only renderer stages. These nested intervals
  exclude scanout and must never be added. Generated output is disabled and
  rejected.
- Memory uses the engine's live allocation ledger and lifetime high-water marks,
  including short-lived allocations. DXGI process usage is sampled separately.
  The ledger excludes swap-chain buffers, descriptor heaps and driver allocations.
- A separate instrumented replay collects input-assembly primitives across
  passes, surface entity IDs and coverage, explicit light candidates per
  8×8 tile, overflow tiles and supported ray queries. Overflow invokes the full
  light tree. Missing counters have no measurement. The replay contributes no
  timing samples to the ordinary run.
- Each scene validates native image invariants and requires exact scene-linear
  endpoint replay. Selecting matching geometry and point-light controls also
  checks radiance across subdivisions, primary visibility methods and receiver lists.
  For software rays, retain the full error and test the interior separately
  when silhouette ties differ. Coverage is checked independently.
  `--compare` checks matching inputs, hardware, driver, build
  configuration, route, providers and resolutions. It reports timing deltas
  and linear error, including all 12 poses on changing routes. Review the
  differences against run variability and the intended change. Keep executable
  and shader hashes with the report. Bump the suite schema when changing sample
  semantics or the comparison contract.

### Compare compressed layouts

In **Project Settings → Rendering → Advanced**, set **Mesh BVH partitioning**
and **Mesh BVH layout** independently. The stored layout key is
`ray_traversal`. Compressed BVH8 uses 96-byte groups with explicit links.

With **Build BVH nodes on GPU** enabled, the CPU still builds its query
tree and provides BVH8 topology. The GPU produces nodes for eligible meshes.
Turn it off to compare CPU packing with the same GPU walk. Check the
**Mesh BVHs** and **GPU node build** diagnostics for the actual layout and
fallback counts. The instance hierarchy uses a separate builder.

The optional Godot Ball control needs a local TajsGodot source tree with the
pinned source mesh and packer. Set `$godot` to that
tree and run the following commands.

```powershell
python tests/fixtures/ray_layout/prepare.py $godot .codex/temp/ray-layout
$env:TAJS_CWBVH_FIXTURE = (Resolve-Path .codex/temp/ray-layout/ball.raw).Path
python tools/tajs.py test --batch --type native --environment hardware --filter '^RendererRayLayoutHardware\.'
```

The test uses one normalized mesh and a shared triangle stream. Check the
reported source digests and binary-oracle agreement for every ray set before
using timings. This isolates layout and topology effects. The separate
full-scene comparison includes material evaluation and frame costs.

The native layout trials retain the original compressed tree and leaf
membership. Native96 restores binary slot order for the historical
nearest-child control. Direction uses the engine's spatial slots. Fixed
order drops the nearest-child search. XOR reverses
axis bits according to ray direction. Batch visits intersected leaves before descending
into inner nodes. Both combines direction and batching.

Tile maps groups to 8×8 neighborhoods of the replay stream. Bin sorts
blocks of 256 directions into octants in shared memory.
Steal starts each group on its own queue and probes the other queues in
turn. These are compute replays. Pixel shaders have hardware scheduling.

The native queue arm runs the combined walk with 128 persistent groups.
Waves claim adjacent ray indices with one atomic operation. Its interval
includes queue reset and the UAV barrier. The comparison needs wave
intrinsics. Check primary, diffuse and bounded shadow results separately.
Any-hit checks compare occlusion. Closest-hit checks compare source
triangle, distance and barycentrics. A faster isolated query is only a
candidate until frame and geometry update measurements support it.

### Lighting frame comparisons

Run the incremental cost sweep with
`& $exe --test '--gtest_filter=RendererBenchmarkHardware.LightScaling'`.
Each `LIGHT` line carries a JSON record for one 1280×720 visibility-buffer
case. It includes a linear RGBA fingerprint, GPU times in milliseconds
(upper median and nearest-rank p95 over 36 frames after 12 warmup frames),
stage execution counts and the initial map cost before warmup. A zero
execution count distinguishes cached or absent passes from measured work.
Repeat in fresh processes to assess variability.

Compare dense against one-hit to isolate irrelevant local lights, and
spread against spread-lists to include the cost of constructing receiver
lists. The camera pair changes perspective coverage with fixed emitters.
The range pair changes light-to-surface distance at fixed framing and
fixed 8 m influence radius. Directional lights have no finite distance.
Compare hard, filtered and contact-hardening rows for map sampling cost.
Contact hardening applies to the primary directional map. Local maps use
the filtered sampler for both non-hard methods. Only the first
directional row has a separate visibility pass. Additional map lookups and
any inline ray fallback are included in lighting. The blocker mask has
its own timestamp when admitted.


The [lighting route](../tests/native/renderer/lighting_frame.cpp) pairs an
interior with an exterior that streams mesh detail. Each uses 12 fixed
poses at 1280×720 output. The first lap collects image differences and
warms the view. Set `TAJS_LIGHTING_FRAME_EVIDENCE` to `1` for nine timed laps.
To isolate one variant, set `TAJS_LIGHTING_FRAME_MODE` to a name from `trials`,
such as `combined`, `pressure` or `no-rays`. Leave it unset for all variants.

```powershell
$env:TAJS_LIGHTING_FRAME_EVIDENCE = '1'
& $exe --test '--gtest_filter=RendererLightingFrameHardware.*'
Remove-Item Env:TAJS_LIGHTING_FRAME_EVIDENCE
```

Whole-frame GPU timestamps exclude presentation. The separate instrumented
replay counts reflection queries. Compare motion against the high-budget
combined lighting control. Use the independent 128×72 path captures for static radiance.

### Moving cameras

Run the terrain trail in Hillside and a camera move toward the Cornell room
with one renderer per route. Each process draws 12 stationary warmup frames
and then 120 moving frames at 640×360 by default.

```powershell
python tools/tajs.py benchmark motion --preset development
python tools/tajs.py benchmark motion --preset development --technique filtered --setting diffuse_indirect screen_space
```

For imported Lab geometry, select `--route hidden-alley` or `--route moon`.
These offscreen routes use private database and pack copies, so allow free
space for the packs. Each 256-frame cycle turns, translates and cuts back.
Use 115 frames for the initial Hidden Alley sweep or 24 for the short Moon
turn. These exercise the configured renderer. The separate native
`RendererGeometryComparisonGpu.ResidentHierarchyMatchesCpuCuts` fixture
compares GPU hierarchy selection with a CPU-selected indexed control, and
`RendererGeometryComparisonGpu.ResidentHierarchyCutTiming` measures the paired
GPU selection and compaction cost.

```powershell
python tools/tajs.py benchmark motion --route hidden-alley --size 1920x1080 --frames 115 --warmups 20 --technique soft
```

Verdant Trail follows a 120-frame camera loop. Compare identical loops with
streaming off and on. Check local memory, mapped tiles, deferred mips and
the endpoint image alongside frame times. The final image need not have
converged when the transfer budget limits a promotion.

```powershell
python tools/tajs.py benchmark motion --route verdant-trail --size 1920x1080 --frames 120 --warmups 16 --technique hard --interactive-publication --setting mip_streaming_enabled true --setting material_mip_upload_kib 4096
```

Use `--route lab-chess --frames 60 --warmups 12` for the close-range
chessboard sweep with terrain in the same scene.
For interactive path transport use `--interactive-publication` and
`--setting lighting_transport path`. Each pose measures one viewport
update with one or more complete samples per pixel.

To isolate static mesh republication in Hidden Alley, run the two commands
sequentially on the same adapter. The second keeps the authored paging
controls but overrides them for path integration. Use the first report as
`--compare` input for the second. The supplied limits guard this route on the RX 5700 XT against a return of
multi-second stalls and atlas replacements. They are provisional regression
thresholds, separate from the direct-lighting frame budget. The deliberately
small path grid isolates
changes in publication cost. Do not compare it to native display throughput.

```powershell
$motion = @("benchmark","motion","--preset","development","--route","hidden-alley","--interactive-publication","--instrumentation","timing","--size","640x360","--warmups","12","--frames","256","--setting","lighting_transport","path","--setting","gpu_geometry","false","--setting","static_mesh_lod_error_pixels","0.5","--setting","mesh_paging_enabled","true","--setting","path_width","160","--setting","path_height","90","--setting","path_max_bounces","2","--setting","path_seed","42","--setting","path_samples_per_frame","1")
python tools/tajs.py @motion
python tools/tajs.py @motion --setting path_fixed_lod true --setting path_mesh_error_m 0.001 --limits tests/fixtures/rendering/hidden-alley-path-limits.json --compare "path/to/first/motion.json"
```

Add `--interactive-publication` to exercise viewport resource admission and
background geometry cooking. The default uses deterministic capture publication.
Compare `publication_ms` separately from draw times. The `geometry_cooking`
summary includes warmup transitions, zero-based draw indices and unfinished
sources at the endpoint. A fast initial publication can defer cost to a later
draw. Both modes wait for each offscreen frame and exclude editor presentation.

Native `benchmark render --geometry-policy gpu --pair-source` alternates
source and GPU repetitions before separate diagnostic replays. The report
includes per-run timings and misses, zero-based recovery indices and hashes
per captured pose. Resolve source identity before interpreting differences
in page-local triangle indices.

For paired imported-scene tests, use `--geometry-pairs 5 --instrumentation timing`
with `--route hidden-alley`, `--route moon` or `--route intel-sponza`.
Intel Sponza follows a 240-frame loop with a fixed sun. Use `--benchmark-sun`
on other routes to replace authored lights with the same sun. Each pair alternates which method
starts first. This controls `gpu_geometry`, enables cluster and frustum culling,
and checks the effective method throughout each run. Each process starts a fresh
renderer on the same private snapshot. Negative paired deltas mean lower cost
with GPU geometry. Inspect per-run spikes, endpoint error and warmup completion
before interpreting the median. Use `--geometry-control source` to compare
against unsimplified indexed meshes with paging and cluster draws off.
The default paired control retains conventional paging. Use ordinary single
runs for `--compare`.

To confirm the work, keep `--geometry-pairs`, the control, camera and render
settings unchanged. Replay one pair with `--instrumentation geometry` and
another with `--instrumentation rays` when a supported reader is active.
These diagnostic pairs omit timing deltas. Inspect `exposure.geometry_counters`
for depth samples and primitives, including recovered depth. Check
`throughput.ray_counter_stage` before using query counts. A ray run requires
one executed counter owner across measured frames and arms. For a fixed sun,
require `visibility` with positive `ray_any_hit_queries`. Projecting a receiver
can add nearest queries and retries. `ray_blockers` counts accepted blockers
per attempt. Count fields are null on missing or overflowed readback.

For a disagreement at one pose, shorten the route to that draw, keep the
same warmups, then replace `--instrumentation rays` with
`--shadow-receiver X,Y,LIGHT`. For example, with 64 warmups,
`--frames 75 --shadow-receiver 994,2,0` inspects sun slot zero at
capture index 138. Compare with the ordinary endpoint at that pose.
Check the receiver, projection, ray origin, caster and fallback in
`shadow_receiver`. Probing can change material resolution and local
shadow scheduling. These diagnostic pairs exclude timing deltas.

Each arm's `exposure` in `motion.json` reports measured frames with routed
pages, exact recovery, streaming, pins and pending uploads. Check
`geometry_demand`, `mip_policy`, `full_chain_readers` and the finest mip
ranges together. `comparison.first_differences` gives the first differing
pose per field, including changes between matching endpoints. Pose indices
include warmups. The comparisons exclude them. A `configuration` result
names the extra differences or missing observations. Even
`matched_reported_controls` requires separate evidence of the actual cut,
sampled texture levels, output and work before attributing cost to a single
algorithm.

Check `exposure.provider_fallbacks`, `fallback_reasons` and `denied_resources`
even when both arms match. The cooking count includes the draw that
publishes the final result. `first_differences.stages` distinguishes cached,
inactive and executed stages. Check nominal `mesh_lod` and `page_levels`
against `geometry_updates`, `geometry_submissions` and `shadow_work`.
Only separate instrumented runs supply `geometry_intervals` for pipeline
statistics. `material_footprint_requests` counts camera
requests before merging. Compare `material_mips` for residency and pressure,
and `material_transfers` for upload, copy, reuse and stale work since the
preceding draw. With no warmup the first transfer delta is unknown.

Use `coarser_mip_frames` for draws with at least one product behind the
view's request. Each of the finest mip ranges aggregates across products.
For individual slots inspect the Scene's `texture_payloads` at the endpoint.
`first_mip` is a resource offset. A newly allocated coarse suffix can start
at zero. Its `stream` record names the requested, admitted and bound base
in product mip indices. A pinned product has a null `stream` and a
`pin_reason`. Check the frame's `material_mips.pin_counts` against its
total pinned products. Under `view_policy`, consult `mip_policy` and
`full_chain_reader`. Under projected detail, the GPU panel breaks down
individual restrictions. For example, `linear_base_color` identifies a
color binding outside the current sRGB streamable set and `coverage`
includes any coverage alias. A `complete_tail` already contains every
level. Use a known texel pattern or a sampling diagnostic to determine
which levels a pixel read.

Inspect `mip_gaps` in each motion summary for consecutive measured draws
behind the camera's request. The inclusive pose indices count warmups.
`previous_products` can reveal an existing backlog on the first measured
draw. It is null at the start of the capture or across a configuration,
mip policy or stream count change. Compare `entry_motion` with the route
before interpreting an unfinished interval at the endpoint.
`pressure_or_denial_frames` counts affected draws with memory pressure,
GPU admission or budget denials, or over-budget payload. A `zero_gap_pose`
means the products met that draw's demand. The camera may have moved or
demand fallen. Hold the pose and inputs fixed to measure promotion delay.
A null interval list indicates missing evidence. An empty list means no
reported shortfall, which is also possible when all products were pinned.

For hitches during page changes, inspect `material_charts`. It separates
warmups, measured poses with a geometry publication and other measured
poses. `build_ms` times CPU partitioning of indexed meshes into UV islands
on cache misses. The group also reports referenced vertices, reuse by
placement and draw times. The worst chart build and worst draw can occur on
different poses. Check both against `capture.json` before assigning a cost.

For single or paired imported Lab runs, point `--pack-cache PATH` at a separate
copy of Lab Packs on the output volume. Each snapshot uses a private
database and links only the immutable cached packs. The benchmark checks
pack names against their content hashes and rehashes the set at completion.
Keep the cache unchanged for the duration of a run.

Use `--instrumentation timing` for stage timings without detailed queries
or draw and ray counters. Replay the same route with `--instrumentation geometry`
for pipeline statistics. The `geometry_intervals` distributions count only
executed depth and shadow draws. Cached projections have no sample. Submitted
primitives include clipped work, and clipper output does not measure pixel
coverage. Keep these diagnostic timings separate from ordinary measurements.
The default `project` mode inherits the fixture's diagnostics settings.

Use `--setting KEY VALUE` repeatedly to change private fixture copies.
Use `--technique` for shadows (default `hard`). Add `--compare PATH_TO_MOTION_JSON`
to compare final linear RGB against a previous run with identical assets, poses
and size. Keep its PFM files in place. This measures endpoint differences only.

`motion.json` reports median, nearest-rank p95 and p99 separately for GPU time
from the first to last stage timestamp, CPU command recording and the synchronous
draw including preparation and GPU wait. At 16.67, 33.33, 50 and 100 ms,
`spikes_ms` counts frames strictly over the limit and the longest streak.
`excess_ms` sums only the time beyond that limit on those frames. Recovery
indices start at zero on the first measured frame. Pass summaries include
executed draws only. These offscreen measurements exclude presentation and image readback.
Check provider fallbacks, render size and memory alongside timings. Each
`capture.json` retains every pose and sample, including the discarded warmups.
Replay a `route.json` with `--camera-route` on a lighting capture with an explicit
technique and report. Each row is `[x_m, y_m, z_m, yaw_rad, pitch_rad]`.
For a stationary sequence use only null entries, for example `[null, null]`.
This form also accepts `--all-scenes`. Each Scene retains its selected
camera or uses mesh bounds for framing when no camera exists.
