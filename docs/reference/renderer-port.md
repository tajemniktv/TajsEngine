# TajsRenderer behavior port

The standalone renderer adopts the primary-visibility, lighting, view-layer, and
reconstruction contracts of TajsRenderer in `E:\dev\Godot\TajsGodot`. Its owners are
ordinary TajsEngine C++ objects and Slang modules. TajsECS remains the scene owner;
the renderer receives immutable `RenderWorldSnapshot` values with retained asset
references and durable entity IDs. Godot scene storage, `RID` handles, RenderingDevice
objects, material generators, and global renderer services are not required.

This document describes the implemented standalone behavior and the remaining
source capabilities. It complements [architecture](../architecture.md),
[materials](../guides/materials.md), [asset authoring](../guides/asset-authoring.md), and
[toolchain](../guides/toolchain.md).
The [verification record](https://github.com/tajemniktv/TajsEngine/blob/1d48e4293be1254ebb5dba398778fa289091f20f/docs/renderer-authoring-validation.md) lists earlier exercised
workflows, actual reference imports, and native rendering checks. The
[visibility pipeline](visibility-pipeline.md), [sky and terrain](../guides/terrain-and-sky.md),
[source import contracts](asset-import-formats.md), and
[frame-generation presentation](frame-generation.md) describe the subsequent ports.
[Project render settings](project-render-settings.md) defines the current controls,
reset behavior and project-file migration.

## Primary visibility and lighting

Primary visibility determines the first camera interaction. Lighting determines
what happens at that interaction. The settings select these independently:

| Output | Primary visibility | Lighting transport | Executed behavior |
| --- | --- | --- | --- |
| Final lighting | Raster | Composable | Raster surfaces with composable lighting, shadow, AO, probe, and reflection providers |
| Final lighting | Visibility buffer | Composable | Triangle visibility resolves shared surfaces for composable lighting |
| Final lighting | Software rays | Composable | Software triangle queries produce shared surfaces; composable lighting consumes them |
| Final lighting | Raster or Visibility buffer | Path | The selected primary surfaces supply the first interaction; the path integrator follows subsequent interactions |
| Final lighting | Software rays | Path | The path integrator traces the camera interaction and subsequent interactions |
| Path Reference | Any saved choice | Any saved choice | View override requests independent camera rays and raw path integration |

The Project Settings keys are `primary_visibility` and `lighting_transport`, defaulting
to `raster` and `composable`. Diagnostic outputs remain diagnostic products; turning on Path lighting
does not replace a requested material, depth, motion, or visibility view with beauty.

**Path Reference traces its own camera rays for triangle scenes.** It does not read the
composited raster image, screen reflections, probe lighting or ordered layers, and it
bypasses display denoising, TAA, FSR and frame generation. The per-view Reference toggle
preserves Project Settings and returns to the previous ordinary output when toggled off.
This keeps an independently evaluated comparison available while composable
providers evolve. Full-ray Final lighting and Path Reference use the same physical
integrator. Each renderer owns one path accumulation history for its view.
Use **File → Open another viewport** to compare independent views of the same Level.

Native points and lines have no authored physical ray thickness. Scenes containing
these primitives explicitly report raster-primary fallback for full-ray requests;
they do not establish an independent full-ray comparison. See
[primitive topology](primitive-topology.md) for the rendering and coverage contract.

Raster-assisted path lighting retains raster visibility and its coverage sampling.
Its projection advances through a deterministic jitter sequence. When several path
samples are submitted in one frame, they share that frame's raster interaction and
sample subsequent transport independently. Consequently, changing the batch size
can change raster camera sampling. This mode is useful for comparing the cost and
appearance of primary visibility methods, but it is not an identical sample
sequence to the full-ray reference.

Software primary visibility uses the existing software BLAS/TLAS triangle queries.
It does not require hardware ray-tracing instructions. The camera depth,
geometric/shading normals, roughness, motion, durable surface identity, material
reference, texture coordinates, and coat normal have explicit shared-product
contracts. Extra primary targets are allocated only when a consumer requires them.
Material evaluation remains in the shared material modules.

`FramePlan` records requested and effective providers, required passes, inputs,
outputs, and concrete fallback reasons. An unavailable software primary can select
and report raster primary. An unavailable physical path scene reports an unavailable
path output. It does not display raster lighting under a successful path label.
The editor warning includes primary-provider fallbacks; capture reports expose the
primary choice alongside lighting providers.

## Camera projection and authored handedness

Evaluating an authored camera produces a proper view rotation from its right and
forward axes. The evaluated `Camera::reflected_y` records whether the authored up
axis has the opposite sign to that rotation's up axis. A reflected camera negates
the projection's vertical scale, preserving the authored film orientation for
perspective and orthographic views. The native document retains the original
transform; this derived flag is not an additional serialized camera setting.
`create_default_level(Camera)` restores the reflected up axis when reconstructing
that transform, and capture metadata includes `camera.reflected_y`.

All camera providers consume the same view/projection contract: direct raster,
visibility-buffer and software primary, their path-lighting variants, and
independent Path Reference. Reflection changes projected triangle winding.
`instance_surface` compensates the camera-facing orientation used by coverage and
material normals, after computing the authored tangent handedness. It does not
also reverse the rasterizer's front-face convention. Directional and local
shadow-map vertex paths explicitly opt out because their light projections do
not inherit the camera reflection. Native points and lines retain their authored
normal convention and bypass triangle-facing rejection; their shared-primary
physical face comes from the normal/view dot product.

Sky preview uses the same primary-ray helper as the ray paths. It unprojects
depth zero and an intermediate depth through the centered inverse projection,
avoiding the zero homogeneous W at an infinite perspective far plane. Orthographic
pixels use parallel directions, and camera translation is excluded from direction
reconstruction so a large world origin cannot erase those differences. The
centered projection retains the current camera jitter and reflected film mapping.

A film-reflection change invalidates TAA and FSR reconstruction history and changes
the unjittered matrix that keys path accumulation. A stable reflected camera can
retain those histories normally. Frame-generation inputs export the authored up
direction, including the reflection, alongside the unchanged right and forward
directions. Editor gizmo scale and selection framing use absolute projection
scales; projection itself retains the sign required by rendering and picking.

## Frame and resource ownership

`Renderer` coordinates publication and pass execution. `RenderScene` owns per-view
GPU scene bindings; `RenderResources` shares immutable geometry and textures between
views on the same device. `FrameTargets`, `ShadowSystem`, `DiffuseProbes`, and
`ViewHistory` own their respective targets and caches.

The frame plan orders shadow preparation, primary surfaces, visibility/AO/probes,
composable lighting or physical paths, optional path denoising, HDR composition,
ordered layers, temporal reconstruction, and display preview. It omits products
that the requested output does not use. Pass labels and capture keys come from the
single `stages` table in `frame_options.h`.

The fixed scene descriptor table covers shader registers `t116` through `t146`.
The bounded material variant reserves 93 texture SRVs (including the fallback),
leaving room for four per-pass SRVs and 31 scene SRVs within the Tier 1
pixel-stage limit. Extended tables and direct heap indexing use queried device
capabilities. Project Settings can force `descriptor_binding=bounded`, selecting the
bounded shaders and descriptor table even on a capable adapter. The selected route
allows 92 unique scene material texture views after reserving the fallback slot;
exceeding it reports a capacity error. Changing the policy rebuilds affected view
renderers and their histories. Tier 4 GPU descriptor publication retains immutable source heaps
until every queued copy consumer has retired. Frame slots snapshot descriptors
before recording consumers. Surface-history, cascade, and
probe metadata refer to the current queue slot, whose previous submission has
completed. Resize and replacement retire submitted resources through the direct
queue's fences.

New full-resolution products are lazy:

- Software primary and raster-assisted paths request the extra shared material
  targets.
- TAA, reflections, or ordered layers request composed HDR radiance. An opaque view
  without those consumers uses its existing lighting target directly.
- Ordered layers additionally request an immutable opaque-radiance source.
  Full-coverage refractive sections request a depth copy. Alpha-blended refractive
  sections request a reusable section-depth scratch target. Each is one 32-bit
  depth texture and is allocated only when its consumer exists; neither widens
  the shader descriptor table.
- Display path denoising requests its own two filtering targets and retains the
  raw path history.
- Directional cascades allocate and prepare only when the frame requires raster
  shadow products. A cached shadow pass remains *required*, so a camera change can
  invalidate its projections before deciding whether depth rendering is necessary.

These resources are retained for reuse until their owner resizes or is destroyed.
Lazy creation is not a general memory-admission or idle-trimming system.

## Coverage, ordered layers, and refraction

Material coverage and physical transmission are separate inputs. `alpha_blend`
enables fractional coverage; opacity is the base texture alpha multiplied by the
authored opacity. A nonzero alpha cutoff still applies independently. Camera,
shadow, ray, and CPU-picking coverage use explicit level-zero sampling with the
authored texture coordinate and addressing rules. CPU picking rejects uncovered
texels deterministically; fractional ray coverage uses seeded stochastic acceptance.

Blended sections and lit materials with active transmission and a physical IOR
enter the composable view-layer pass. Unlit materials and provably constant fully
metallic materials ignore retained physical-transmission settings. The IOR-zero
compatibility reflector remains in the opaque path. Layer classification participates in batch rebuilding, so a
material-only edit can move a section between opaque and ordered draws without
requiring a mesh edit.

Ordered sections are sorted far to near by their bounds centers in the current
camera view, with document row as the tie-breaker. The pass uses premultiplied
alpha-over composition and does not write opaque depth. Full-coverage refractive
sections test and write a separate depth copy initialized from opaque depth. This
retains the nearest surface of each refractive section regardless of triangle
submission order, so a closed mesh's far face cannot overwrite its entrance
refraction.

An alpha-blended refractive section first copies the current full-coverage depth
into a reusable scratch target, then runs a depth-only coverage pass for that
section. Its color pass tests equal depth and blends the nearest covered surface
without writing depth. A unique nearest boundary contributes once; duplicate or
coincident triangles at exactly the same depth can still contribute more than once.
Both passes use the same zero-opacity, cutoff, texture
sampling, and sidedness rules. The scratch depth never becomes global occlusion,
so partial coverage cannot hide later layers. This costs one depth copy and one
additional geometry draw per such section. If no full-coverage refractive section
exists, the scratch starts from opaque camera depth directly.

Ordinary non-refractive alpha sections retain their existing no-depth-write
accumulation, including both faces of a two-sided mesh. Two-sided refractive
sheets also remain supported without face culling. Zero coverage discards. The
nearest drawn covered layer publishes its durable surface ID. GPU surface
identity and editor CPU picking have separate implementations; updating the
identity target alone would not make editor picking coverage-aware.

Screen refraction samples the immutable opaque scene color. It estimates slab exit
projection, attenuation, roughness blur, and dispersion. An offscreen central
sample or one occluded by foreground opaque geometry falls back to the original
pixel in that opaque image. The four additional roughness taps clamp their image
coordinates but do not separately reject foreground depth, so foreground color
can bleed into rough transmission near silhouettes. The corresponding environment
transmission term is replaced when scene color is used, avoiding a second copy of
that radiance. Interface reflection and emission remain separate contributions.
The matched-index case has no interface Fresnel reflection.

The layer pass also publishes reactive coverage. Temporal reconstruction rejects
current reactive pixels and reactive history taps, and excludes them from ordinary
neighborhood clamping. This prevents the previous opaque or transparent result
from lingering when coverage moves.

The ordering has explicit limits: it is per section, not per triangle; intersecting
transparent surfaces can require a different order at different pixels. Refraction
represents one nearest boundary per section; disconnected refractive shells that
must contribute independently need separate sections. It sees the opaque source,
not a recursively refracted stack of already blended layers.
There is no authorable layer-priority field or order-independent transparency in
this pass. Physical path transport traces these materials directly and does not
overlay the view-layer result afterward.

## Path accumulation and denoising

The **Path transport** category in Project Settings contains the common accumulation
budget and ordinary Path Lighting's display filtering:

| Key | Default | Meaning |
| --- | --- | --- |
| `path_sample_limit` | 32 | Finite samples-per-pixel target from 1 through 1,048,576 |
| `path_max_bounces` | 3 | Maximum scattering events from 1 through 64 |
| `path_samples_per_frame` | 1 | Average samples per pixel per rendered frame from 0.01 through 32 |
| `path_denoise` | `false` | Filter ordinary Path Lighting's displayed result; Reference stays raw |
| `path_continuous` | `false` | Keep interactive path views accumulating beyond the finite target, up to 1,048,576 SPP |

The existing finite defaults remain unchanged. Legacy project values migrate to
these keys when the old defaults and selected profile are flattened. Opening the
project does not rewrite its files. Enable **Continuous accumulation** when an interactive
view should continue refining. Offscreen CLI capture disables continuous mode, accepts a
finite target override and raises rates below 1 SPP/frame to avoid idle batches. See
[Project render settings](project-render-settings.md) for rate and workload limits.

The final finite batch is shortened to reach the exact target. Fractional rates use
whole-sample batches with fractional carry across frames. Sample count and ping-pong
frame parity are tracked separately. A three-sample frame advances the sample mean
by three and the history target by one. An idle frame advances neither. The unjittered camera, clip
interval, bounce setting, scene radiance, and raster/full-ray estimator identity
govern history validity. Display exposure and the denoise switch do not alter raw
accumulated radiance. Increasing the finite limit can continue a valid history;
reducing it stops further sampling without truncating samples already accumulated.

The display denoiser performs three spatial à-trous iterations with increasing
steps. It uses depth, normal, durable entity identity, material row, compact albedo,
and local luminance variation to reduce cross-surface filtering. The albedo guide
shares the existing primary-reference word with the physical face bit. Denoising
requires physical first-hit guides even when a full-ray path view otherwise needs
no separate primary-surface pass.

Filtered radiance never feeds the running path mean. `capture_linear` for physical
Lighting or Path Reference returns raw accumulated radiance. Ordinary Path Lighting's
preview and display capture may show the denoised version; Reference bypasses the
filter even when the saved project choice enables it. This is a spatial display filter;
it has no learned model, temporal denoising history, or external denoiser dependency.
Its quality should be judged separately from the raw estimator.

## Light visibility and indirect lighting

### Analytic light tree

The CPU constructs a preorder hierarchy of conservative local-light range bounds.
Nodes contain a subtree escape index, so the shader can skip disjoint ranges without
a traversal stack. Leaves retain the original light-table row, preserving shadow
metadata and stable indexing. Directional and exceptional unbounded lights remain
uncullable. The shader uses a complete linear scan for tables of eight lights or
fewer, or when spatial publication is unavailable.

The tree reduces candidate visits while retaining every light and each point or
spot light's exact range and cone tests. Composable lighting, shared ray surface
lighting, and Path Reference use the same iterator. Every visible directional
light contributes its own illuminance and can cast shadows. A Level's atmosphere
sun selection only controls its procedural sky.

### Directional cascades

Four 1024-square cascades for the first visible directional light cover camera-depth intervals. Their XY fits
are snapped to shadow texels, include a guard band, and overlap for transition
blending. The light-space depth interval includes scene caster bounds, including
casters outside the camera slice. Camera-dependent matrices and caster changes
invalidate the appropriate cached depth. Hard, filtered, and contact-hardening
sampling share the cascade implementation.

The **Shadow map** diagnostic displays the first visible directional light's
scene-bounds depth. **Visibility** displays the same light's screen-space
visibility. Additional directional lights can each reserve one bounds-fitted
512-square slice from the shared raster shadow atlas. For budget and overflow
behavior, see [the rendering architecture](implementation-notes.md#the-editor-frame).

Each directional light's **Shadows** setting independently gates its own
visibility in raster and ray lighting. Ray-traced shadows and Path Reference
can test every shadow-casting directional light without consulting the atlas.
Shadow-map scheduling for the first visible directional remains independent of
its shading flag.
Point and spot maps use a projected receiver-plane depth correction for each
comparison tap, with the actual triangle normal, to avoid false self-shadowing on
sloped surfaces. Smooth and normal-mapped shading retains its material normals.

### Bounded camera-near probes

Each renderer retains two neighborhoods of `8 × 8 × 8` world cells. One is active
for the current camera; the second can preserve a previously visited neighborhood.
Toroidal slot reuse retains overlapping world cells, and a distant view can use
the other cache. Coordinate stamps distinguish unwritten or overwritten cells
from valid radiance.

`probe_updates_per_frame` defaults to 64 and accepts 1 through 512. The update draw
visits only that batch's cells and their six directional lobes. World-coordinate
sampling seeds make incremental updates and a fresh full batch evaluate the same
directions. Returning to retained cells does not fabricate work or overwrite them
merely because their atlas slot differs from another neighborhood.

Missing valid coverage falls back to environment diffuse. Valid occluded cells
remain occluded; darkness is not treated as an unwritten cache entry. Coverage
fades near the active neighborhood boundary. Invalid grid parameters select an
explicit environment fallback for composable lighting; the isolated Probe diffuse
output reports unavailable rather than claiming to show a valid cache.

Geometry publication can invalidate cells influenced by old and new surface
bounds. Trace radius and finite local-shadow influence expand that region.
Material, light, environment, uncertain, or unbounded directional-shadow changes
use conservative full invalidation. Both retained neighborhoods receive relevant
invalidations. The probe cache estimates diffuse radiance with limited directional
and spatial resolution; it is not a converged multi-bounce transport solution.

`Renderer::probes_pending()` exposes unfinished active work. Each actual probe batch
restarts composable temporal lighting history, preserving raw path history. After
the last batch, the normal eight-phase TAA sequence finishes. The offscreen capture host waits
for probe and applicable TAA completion. `capture_linear(Output::ProbeDiffuse)`
reads the actual HDR diagnostic only when the current frame produced it.

**Save Snapshot PNG** saves the viewport after drawing its next frame.
**Export Converged PNG** uses an independent render view with the chosen viewport's
scene, camera, extent and render options. It shares the offscreen CLI's finite
sample and temporal completion policy, including for continuously accumulating
viewports. Both actions omit editor overlays.

## Editor scheduling

`LevelViewport` requests a scene frame for changed scene/view data, a missing
preview, unfinished path sampling, unfinished active probes, or pending TAA phases.
An unavailable provider does not create an endless refinement loop. Continuous
paths keep requesting frames until disabled or the view changes.

UI presentation and scene recording remain separate. A settled view reuses its
preview while an Output popup opens, searches, paints, or closes. Selection changes
can redraw overlays from completed scene products without adding path samples.
UI-priority presentation does not discard pending scene refinement; detached views
retain that demand until their fence and presentation slot permit recording.

Both physical Lighting and Path Reference display samples per pixel. Sampling,
denoising, and continuous accumulation stay accessible in Project Settings while
either mode is selected; Reference bypasses the saved denoise choice. Each project
owns concrete typed values with per-field reset to shipped defaults and project
transaction history. Schema-one defaults and the selected profile migrate to one
effective snapshot; schema-two saves every value without profile inheritance.

## Remaining source capabilities and boundaries

The current pass follows the project's priority of complete authoring, trustworthy
renderer controls, independent physical reference, and clean scene-linear beauty
on the RX 5700 XT target. The following source families remain explicit future work:

| Family | Current boundary |
| --- | --- |
| GPU geometry | Triangle visibility-buffer resolve, depth pyramid, conservative instance occlusion culling, frustum compaction and indexed indirect draws are implemented. Triangle lighting now reconstructs and shades the winning visibility sample in a fullscreen pass, with point/line depth-equal fallback. Meshlet/cluster LOD, grouped arenas and virtualized geometry remain future work. |
| Virtualized geometry and fine directional shadow pages | Parked until a measured baseline justifies their memory and scheduling complexity; cascades provide the current directional map path |
| Terrain and deformation | Editable native heightfields, glTF/FBX skinning and morphs, previous-pose motion and ray publication are implemented. Terrain streaming/clipmaps, particles and GPU placement streams remain future work. |
| Native upscaling and frame generation | Signed FSR providers are integrated with independent render/display extents, HDR input, depth/motion/history, and a proxy swapchain with separate UI composition. Actual provider availability is reported; SDK version is not an adapter capability. |
| Separate ray diffuse/specular accumulation budgets and screen-space indirect diffuse | No independent provider histories or SSIL pass have been added; current choices include existing AO/reflection providers, probes, and physical paths |
| Atmosphere and participating media | The procedural sky includes ozone, approximate higher-order scattering and a sky cloud layer. Aerial perspective and height fog cover the camera segment in raster and software path. Path transport supports explicit homogeneous inside/outside and camera media alongside material-bound scattering. The current model is documented in [Terrain and sky](../guides/terrain-and-sky.md). |
| Streaming feedback, asynchronous acceleration residency and generalized memory admission | Whole meshes/textures, explicit view ownership, existing resource sharing, and fence retirement remain the load/lifetime model |
| Additional source material mapping and light masks | Source features such as triplanar adapters and generated shader-material behavior require explicit native schema and rendering support |

The reference source itself also contains limits: unsupported multiview and several
baking/collider paths, a bounded fine-shadow cache, and no working FSR3 frame
generation. Its presence in the source tree is not proof of a finished feature or
a reason to promise that behavior in the standalone engine.

## Verification entry points

The relevant tests specify these contracts:

| Test | Checks |
| --- | --- |
| `renderer.frame_plan` | Product dependencies, requested/effective providers, minimal passes, primary/transport choices and the raw Reference override |
| `renderer.camera_projection` | Finite/infinite perspective, orthographic and reflected film mapping across seven primary routes; sidedness, tangent normals, sky rays and TAA/path history |
| `renderer.primary_modes` | Shared material/identity output, inactive optical settings on unlit materials, software motion, raster-assisted accumulation, estimator switches, and missing-ray fallback |
| `renderer.view_layers` | Alpha order and two-face accumulation, cutoff and zero coverage, classification, opaque occlusion, reactive history, matched-index and IOR-1.52 closed-slab refraction, absorption, triangle-order independence, and partial coverage |
| `renderer.path_reconstruction` | Exact finite batch accounting, ping-pong parity, raw history preservation, and display filtering |
| `renderer.light_tree`, `renderer.directional_cascades` | CPU light-bound traversal and cascade geometry/stability |
| `renderer.light_visibility` | More than eight GPU light rows, warm-versus-fresh camera/caster shadow rendering, local receiver self-shadowing, and independent sun/local shadow controls across primary modes |
| `renderer.probe_updates`, `renderer.probe_lighting` | Bounded scheduling, retained cells, invalidation, fallback, and incremental/fresh HDR equivalence |
| `settings.typed_scopes` | Concrete project values, reset behavior, typed method persistence, renderer mapping, finite defaults and strict legacy migration |
| `renderer.visibility_pipeline` | Visibility resolve, depth pyramid, conservative culling, identity and provider controls |
| `graphics.descriptor_publication`, `graphics.descriptor_tier4` | Descriptor publication, queued snapshot lifetime and Tier 4 GPU-copy execution |
| `renderer.material_extensions`, `renderer.bump_mapping` | Source material behavior, physical height derivatives and shared raster/visibility/ray normals |
| `renderer.fsr_upscaling`, `graphics.frame_generation` | Real SDK dispatch, reconstruction history and proxy presentation lifecycle |
| `tests/workflows/renderer_authoring.py` | Actual editor sampling progression, controls and save/reopen, overlay-only selection, settled Output popups, and probe/TAA completion |

Use the repository's development preset and staged shader assets. GPU test programs
default to WARP and accept `--hardware` and `--validate` after their asset-directory
argument. `--validate` enables both the D3D12 debug layer and GPU-based shader
validation; it continues to treat reported warnings and errors as failures.

The `primary_modes`, `view_layers`, `path_reconstruction`, `light_visibility`,
`probe_lighting`, and `resource_lifetimes` executables also accept `--debug-layer`.
This explicitly requires the API debug layer and checks the same warning/error
queue while leaving GPU-based shader instrumentation disabled. If both flags are
present, `--validate` wins regardless of argument order. With neither flag, the
existing build-preset diagnostic behavior applies. The distinction is represented
by `graphics::ValidationMode::{Default, Api, Gpu}`; the existing Boolean `Device`
constructor still maps `false` to `Default` and `true` to `Gpu`. Select explicit
validation before device creation. API-only validation is useful for WARP runs
where instrumented software shader execution would exceed the test budget, but
does not establish GPU-based validation coverage.

The Python authoring test takes the built editor executable and an optional new
`--artifacts` directory for its isolated project and semantic traces. See
[toolchain](../guides/toolchain.md) for the pinned shader target and native validation
workflow.

The focused camera gate passed on hardware with the D3D12 API debug layer on
2026-12-08. Run the current gate through the embedded test host.

```powershell
.\cmake-build-clang-development\TajsEngine.exe --test --gtest_filter="RendererCameraProjectionGpu.*" --test-hardware --test-validation=api
```

`gpu-camera-correctness.log` and its JSON command/result record under
`.codex/temp/expansion-phase2-20261208` retain that result. The fixture checks
single-sided front/back rejection, double-sided coverage, exact durable IDs,
unchanged authored tangent-space normals and finite radiance. An independent
analytic pixel mapping checks the colored panels. Sky checks compare upper/lower
hemispheres and every orthographic pixel at a large world origin. Separate CPU
PBRT fixtures compare center/right/up source rays for ordinary LookAt and the
authored reflected glass-of-water and teapot cameras, including managed native
save/reopen, offline reimport and Level roundtrip.

Two corrections belong to the camera fixture's numerical oracle. Its environment
and normal texels use lossless float PFM, because RGBE decoding reconstructs each
mantissa bin's midpoint rather than its original source value. For visible
shared-primary material colors, the expected interval accounts for retained FP16
vertex modulation: a float interpolation of constant one can lie just below one
and truncate to `1 - 2^-11`. The lower color bound is therefore the authored color
times that exact predecessor, with only eight float epsilons of arithmetic slack.
Other radiance checks retain their original `0.0002` bound. These fixture changes
do not modify production interpolation, render-target formats or material quality.

A test's existence is not a recorded result. Keep native build/shader success,
WARP behavior, hardware/debug validation, visual review, and performance measurements
separate when reporting an exact revision. This document makes no performance
claim or claim of complete source-feature parity.
