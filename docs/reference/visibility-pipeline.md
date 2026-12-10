# Camera visibility and conservative depth culling

The renderer exposes three independent camera controls: direct raster surfaces,
GPU frustum compaction, and visibility-buffer surface decoding. Current-frame
Hi-Z occlusion can augment either raster surface path. `visibility_buffer` and
`gpu_occlusion_culling` are project render settings; both default to disabled so
existing projects keep their established camera path until deliberately changed.

The independent path reference continues to trace its own camera rays. Software
primary visibility takes precedence over the raster visibility settings. Neither
camera culling mode removes geometry from shadows or the whole-world ray scene.
Transparent and refractive view layers retain their existing ordered composition.

## Frame products

| Stage | Work | Products |
| --- | --- | --- |
| Culling | Optional stable GPU frustum compaction | Indexed indirect camera draws |
| Depth prepass | Current raster coverage, sidedness, alpha cutouts, and depth | Camera depth; primitive identity when VisBuffer is enabled |
| Depth pyramid | Optional maximum-depth reduction | Conservative current-frame Hi-Z |
| Occlusion culling | Optional AABB tests and stable compaction | Fewer indexed indirect camera instances |
| Surface | Raster material evaluation or fullscreen visibility decoding | Normal/roughness, geometric normal, motion, durable entity ID, optional primary material products |
| Lighting | Direct raster shading, software-primary shading, or fullscreen visibility lighting resolve | Scene-linear HDR lighting |

These are separately scheduled and timed stages. Enabling occlusion deliberately
adds a coverage draw and a pyramid build; it can avoid subsequent surface and
lighting geometry/material work. It does not guarantee a net speedup. Compare
equal output quality and the total frame time, including the prepass and pyramid,
on representative scenes before selecting a project default. Visibility decoding
replaces camera surface material rasterization. VisBuffer lighting also resolves
the winning triangle directly, so its lighting stage records no indexed triangle
draws. The direct raster control retains its established depth-equal material replay.

## Primitive identity and geometry

The visibility image is `R32G32_UINT`. Word zero is the original instance row plus
one, with zero reserved for background. Word one stores the original mesh
primitive index in its lower 31 bits and raster front-face orientation in bit 31.
GPU instance compaction retains the source row, so it never changes primitive or
entity identity. The image does not truncate primitive indices to a 16-bit bin.

`PackedVisibilityGeometry` retains each immutable mesh's native indexed vertex
stream and original index ordering once per shared generation. Its 24-byte mesh
header stores vertex-byte offset, index-byte offset, triangle count, and vertex
stride, plus the previous-position stream's byte offset and stride. Static
meshes alias their current positions; deformed meshes append an exact float3
stream. The native vertex currently contains position, normal, UV0, tangent, UV1,
and vertex color. Checked CPU publication validates triangle indices and byte
address limits. Static assertions pin the shader's field offsets.

Geometry is uploaded lazily only when a visibility-buffer frame needs it. The
upload is recorded into the active command list, backed by a dedicated staging
allocation retained until the queue fence. GPU-local generations are shared by
views and reused while they contain all required immutable mesh sources. A
geometry generation has no dependency on a software ray BVH.

The existing 80-byte `SurfaceInstance` history record remains 80 bytes. Its final
word at byte 76 now stores the geometry header's byte offset. Previous transform,
durable 64-bit entity ID, and correspondence validity keep their existing layout.

The validity word uses bit 0 for corresponding view history and bit 1 to select
the previous deformation stream. A posed mesh carries a weak reference to the
exact previous pose. Only that predecessor may use its previous-position data;
an unchanged paused pose uses its current positions, and skipped or unrelated
poses invalidate motion. This rule is per view, including the previous instance
transform. A continuous pose change does not reset temporal reconstruction.

Raster uses input slot 2 for `POSITION1`: static draws alias the 72-byte native
vertex buffer, and deformed draws bind a 12-byte position stream. The extra GPU
buffer is retired by the command queue fence with the rest of the mesh. Software
primary uses the same barycentric correspondence stored in `RayGeometryTriangle`.
That record stores three exact previous positions at bytes 148 through 183,
followed by three packed authored tangents, for 196 bytes in total. The previous
positions add 36 bytes per triangle for consistent camera motion without another
root/SRV resource; the tangents preserve anisotropic material orientation. A later
separate deformation-only atlas can reduce static-scene storage without changing
semantics.

The fixed scene table reserves:

| Register | Resource |
| --- | --- |
| `t133` | Immutable packed visibility geometry |
| `t134` | Original instance/material stream |
| `t135` | Primitive visibility image |
| `t138` | Surface-instance history and geometry offsets |
| `t144` | Shared material texture binding and UV transform records |
| `t145` | Shared primary vertex modulation |
| `t146` | Advanced material parameters |

## Material and temporal correctness

The identity prepass evaluates the same sidedness and base-level alpha coverage
as direct rasterization. Raster-assisted path frames use the same deterministic
stochastic coverage sample as their direct raster counterpart. Ordinary blended
view layers do not silently become opaque depth occluders.

An authored reflected camera retains a proper view rotation and restores its film
orientation with a signed vertical projection scale. The identity image still
stores raw raster front-facing orientation. Both raster material evaluation and
visibility reconstruction compensate that orientation for camera reflection while
preserving the authored tangent handedness. Shadow-map vertex paths opt out of
the camera compensation because they use independent light projections. See the
[camera contract](renderer-port.md#camera-projection-and-authored-handedness) for
software/path rays, sky reconstruction and history behavior.

The fullscreen resolve fetches the visible triangle's original vertices and
solves homogeneous interpolation equations at the current pixel. This supports
perspective and orthographic projections, including triangles crossing the near
plane, without dividing each source vertex by its clip W.

UV and world-position gradients are evaluated against the same triangle at both
lanes of the raster quad. They never use neighboring visibility records: the
neighbor can be background, a different triangle, or another material. The
quotient-difference expression and edge-relative UV/world interpolation preserve
small gradients with large common attribute offsets. Explicit texture gradients
use the shared material sampler, UV-set selection, affine texture transforms,
normal-map tangent reconstruction, and color-space rules.

Motion uses the same local surface point transformed by the previous instance
and camera matrices. Entity correspondence, removal/reinsertion behavior, and
resize history invalidation remain owned by the existing surface-history system.

### Visibility lighting resolve

`ShadeVisibility` uses the same triangle reconstruction module as the surface
resolve, then evaluates the complete material and calls the shared surface
lighting implementation in one fullscreen pass. It consumes the directional
visibility, ambient occlusion, local light/shadow and probe products already
selected by the frame plan. This combines triangle decoding, material evaluation
and lighting without a second geometry rasterization or wide material guide
allocation. Material sampling retains explicit same-triangle gradients rather
than reading back the quantized normal/roughness guide.

The normal/motion/ID pass remains separate: light visibility and ambient
occlusion consume those products before lighting. This is not a merger of every
surface, visibility and lighting stage, nor a claim of lower frame time without
measurement. The additional decode trades native triangle replay for per-pixel
vertex fetch and interpolation work. The ordinary raster, shared-primary path
transport, ordered view layers and software-primary routes keep their existing
implementations.

Points and lines do not enter the triangle identity atlas. After the fullscreen
triangle lighting resolve, their native depth-equal draws overwrite exactly the
pixels where their earlier surface pass won depth. Hidden point/line samples
remain rejected. Their shading and coverage do not reinterpret line or point IDs
as triangle indices.

Shared primary surfaces use an eighth `R16G16B16A16_FLOAT` target for vertex
modulation. This retains vertex color separately from the compact albedo guide,
including zero material factors, and avoids inferring color from a clamped packed
guide. Raster, visibility-buffer, and software-primary producers write it; shared
material reconstruction consumes it. The target is allocated only when shared
primary products are needed. The material table and this target bring the fixed
scene table to 31 SRVs; the bounded material path reserves 93 texture slots to
remain within the existing Tier 1 stage budget.

## Conservative Hi-Z policy

The pyramid stores maximum standard-Z depth. Background is one. The source is
the current frame's exact depth/coverage prepass, with no historical-camera
assumption. Each mip uses a maximum reduction. Power-of-two padding is filled
with far depth; odd viewport edges therefore cannot fabricate occluders.

Each world-space AABB projects all eight corners. Nonfinite values, eye-plane or
near-plane intersections, and otherwise uncertain projections remain visible.
The projected rectangle includes a two-pixel guard band. The chosen mip bounds
the footprint to at most two cells per axis, and the test reads all covering
cells. An instance is rejected only when its nearest possible depth is farther
than their maximum depth plus the numerical guard. There is no subpixel-size
rejection and no center-only coarse-depth sample.

Current-frame depth makes moved occluders, newly visible objects, camera cuts,
and viewport changes correct without a temporal recovery phase. A future
previous-frame variant would require an explicit conservative recovery pass and
its own equivalence fixtures; it is not implied by this implementation.

## Validation

`renderer.visibility_pipeline` compares the new paths against direct raster
coverage and shading. Its fixtures cover durable identities with matching low
words, real hidden-instance removal, alpha holes, transformed UV1 normal maps,
large UV offsets, perspective gradients, camera/object motion, orthographic
projection, odd viewport resize, a near-plane-crossing sheet, and empty scenes.
Lighting comparisons include textured coat, anisotropy, sheen and iridescence,
an unshadowed local-light control, hard/filtered local maps, ray shadows,
screen/ray ambient occlusion, mirrored transforms and back-face views.
`renderer.primitive_topology` also verifies exact mixed triangle/line/point depth,
material and emission behavior through the visibility lighting path.
`renderer.camera_projection` additionally checks reflected and ordinary cameras
across finite/infinite perspective and orthographic projection, including direct
raster, VisBuffer, software primary, their path-lighting variants and independent
Path Reference. It checks coverage, durable IDs, authored tangent normals, sky
directions and temporal/path resets. Its hardware/API-debug run passed on
2026-12-08; the [renderer verification entry](renderer-port.md#verification-entry-points)
records the command, evidence and format-aware fixture expectations.

`Renderer::lighting_draws()` reports CPU-recorded fullscreen resolves and native
indexed commands by topology. Its counters increment next to the actual command
recording calls; indirect commands count even when GPU culling later yields zero
instances. Tests require native triangle commands in the direct control, zero in
VisBuffer lighting, one fullscreen lighting resolve, and retained native line/point
commands in the mixed fixture. These counters establish removed command recording,
not a GPU timing improvement or a count of executed visible primitives.

The 2026-12-08 hardware run passed with the D3D12 API debug layer enabled. Run
the current gate through the embedded test host.

```powershell
.\cmake-build-clang-development\TajsEngine.exe --test --gtest_filter="RendererVisibilityPipelineGpu.*" --test-hardware --test-validation=api
```

The recorded lighting commands were:

| Fixture | Direct indexed triangle commands | VisBuffer indexed triangle commands | VisBuffer fullscreen lighting resolves |
| --- | --- | --- | --- |
| Perspective sheet and rear box, each of the four local-light/shadow controls | 2 | 0 | 1 |
| Orthographic, mirrored and back-face views, each | 2 | 0 | 1 |
| Near-plane-crossing sheet | 1 | 0 | 1 |

Every comparison preserves exact surface IDs and limits every display RGBA
channel to three code values of the direct raster result. HDR values must be
finite; their maximum absolute difference is logged separately rather than
treated as bitwise equality. The final run reported maximum HDR differences
from `0.000127245` to `0.0501719` across those fixtures. Terrain additionally
checks an analytic unlit material value through raster, VisBuffer and both path
primary modes. `gpu-visibility-final.log` and `gpu-visibility-final.json` under
`.codex/temp/expansion-phase2-20261208` retain the command and
per-fixture output. Use `--diagnostics <directory>` to save paired display,
normal and radiance captures when an image comparison fails.

The local-light fixture deliberately avoids a nearest-shadow-texel tie. At its
original light height of `1.30 m`, independent double-precision projection places
one rear-box receiver near shadow row `356.999845`; raster and analytic
interpolation rounding selected different
nearest texels and different filtered-kernel anchors. Only that pixel differed:
the hard-shadow HDR delta `0.319297` matched the complete point-light contribution,
while the unshadowed and ray-shadow controls passed the strict image threshold.
Moving the fixture light up by `0.01 m` places that receiver at row `357.687`,
away from the discontinuity. All four controls then pass. This corrects the
test's numerical degeneracy without changing production interpolation, shadow
precision or the three-code-value image threshold.

`Renderer::capture_culling_counts()` is an explicit diagnostic operation. It
reads all per-batch indirect instance counts in one submission to demonstrate
that an equivalence test actually rejects hidden work. Normal frame recording
never calls it or waits for per-object visibility.

The portable frame-plan test also checks producer/consumer ordering, independent
frustum and occlusion selection, the software-primary override, all output and
ray-availability combinations, and the independent path reference. Native shader
compilation and the D3D12 fixture are separate gates; passing the portable test
does not establish GPU correctness or performance.

The earlier TajsGodot visibility implementation informed the identity/coverage,
same-triangle gradient, and raster-control requirements. Synapse's depth-pyramid
and GPU-culling structure informed the subsystem audit. The standalone engine
implementation uses its own resource ownership, native vertex layout, scene
publication, conservative rejection policy, and material/surface contracts.

## Capability selection and descriptor lifetime

`engine/graphics/d3d12/device.cpp` queries capabilities through the pinned
Agility runtime's version-aware `CheckFeatureSupport1`. Shaders target SM 6.8.
The runtime selects direct descriptor-heap indexing when the adapter reports
resource binding Tier 3 or later and SM 6.6 or later. A supported wave-operations
variant accelerates the stable culling mask reduction; the shared-memory variant
remains available. Wave operations do not assume a 32-lane or 64-lane device.

Tier 4 GPU descriptor publication additionally requires enhanced barriers.
This is the resource-binding tier; the separately reported tiled-resources tier
does not enable descriptor copies.
Changed descriptors originate in a CPU shadow heap. Unchanged published ranges
can propagate from another GPU heap, followed by descriptor-heap barriers before
draw or compute consumption. These are implemented paths, not just capabilities
printed in the log. Hardware barycentrics, VRS, tiled resources, sampler feedback,
native 16-bit arithmetic and typed-resource 64-bit atomics are queried; that does
not establish a dedicated renderer implementation or benefit for each one.

A descriptor source can remain in use after its own original submission has
completed: a later queued submission may still need to copy from it. Each frame
slot therefore retains its exact copy source until that receiving slot retires.
If the CPU needs to update a heap with outstanding readers, it publishes into a
spare snapshot. A bounded pool reuses snapshots once no frame or reader retains
them. This avoids a queue flush and preserves the CPU shadow, unused descriptor
holes, and independently queued frame versions. `begin_frame` requires a retired
slot and is called once before that submission's first use of the heap.

`graphics.descriptor_publication` exercises the selected WARP path.
`graphics.descriptor_tier4` requires actual Tier 4 GPU copies on hardware or
returns skip code 77 if unavailable. Besides synchronous value checks, the test
holds the GPU with an explicit fence, queues two readers of an already-completed
source slot, and reuses that slot for changed descriptors. All queued outputs
must retain their own values, and publication must finish without waiting for
the held GPU while submission slots remain free.

## Scope of the Synapse comparison

The source comparison used the local Synapse reference's
`Engine/Render/RendererFactory.cpp`, its `Pipelines/Hiz/DepthPyramidHizPipeline`,
`Pipelines/Culling/MainCameraGeometryCullingPipeline`, and the registered
shading/shadow pipelines. It established the following concrete comparison,
not complete feature or performance parity:

| Area | Native TajsEngine scope | Further Synapse-style work |
| --- | --- | --- |
| Camera culling | Stable instance frustum and conservative current-frame Hi-Z compaction | Mesh/chunk hierarchies, GPU Morton construction and optional meshlet execution |
| Visibility | Triangle/instance identity, shared surface decode and fused material/lighting resolve without triangle replay | Representative bandwidth, occupancy and total-frame comparisons; further guide-pass fusion only where dependencies permit |
| Local lights | Light-tree rejection and on-demand point/spot map arrays | Forward+ cluster lists and GPU shadow atlas allocation |
| Directional shadows | Camera-fitted cached cascades | Separate static/dynamic GPU shadow compaction and atlas policies |
| Transparent surfaces | Ordered alpha and refractive view layers | Weighted blended OIT as a separate approximation |
| Reconstruction | TAA, signed FSR upscaling and presentation frame generation | Representative visual and performance comparisons, independent of a provider smoke test |

The reference also registers SSAO, bloom, environment and editor overlay passes.
Shared feature names do not prove matching algorithms or visual output. Native
implementation and validation stay within the owning subsystems described in
[architecture.md](../architecture.md); mesh-shader-only paths cannot be assumed to
run on an adapter that reports no mesh shader support.
