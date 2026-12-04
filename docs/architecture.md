# Source layout

| Directory | Owns |
| --- | --- |
| `engine/core/` | Engine-wide C++ utilities and types |
| `engine/platform/` | Windowing, input, and native OS interfaces |
| `engine/graphics/` | GPU resources, submission, and presentation |
| `engine/renderer/` | Scene rendering, frame passes, and rendering techniques |
| `editor/` | The editing session, scene tools, and integrated native workspace |
| `tests/` | Tests and their fixtures |
| `docs/` | Architecture and other project documentation |

The editor owns the editable scene document, selection, undo history, camera controls, and per-user render settings. The same renderer builds and draws scenes for both the live viewport and offscreen captures. Graphics owns GPU allocation, binding, submission, synchronization, and presentation.

## Graphics

| Directory | Owns |
| --- | --- |
| `d3d12/` | Native Direct3D 12 device and backend implementation |
| `resources/` | Buffer and texture definitions and lifetimes |
| `descriptors/` | Resource views and binding |
| `memory/` | GPU allocation, residency, and budgets |
| `commands/` | Command recording and submission |
| `synchronization/` | Resource transitions, fences, and queue coordination |
| `presentation/` | Swap chains and delivery of frames to a window |
| `shaders/` | Shader bytecode loading and shared graphics shader code |
| `diagnostics/` | GPU debug markers, timings, and backend diagnostics |

The graphics device coordinates the native direct command queue, fence, and optional swap chain. A frame retires after presentation before allocator reuse or swap-chain resize. Resources use committed heaps. Scene vertex and index data move from staging into default-heap buffers in one copy submission. Descriptor heaps check slot bounds and shader visibility. The renderer chooses formats, pass resource lifetimes, and bindings.

## Renderer

| Directory | Owns |
| --- | --- |
| `frame/` | Frame inputs, pass ordering, and published outputs |
| `geometry/` | Meshes, instances, and geometry preparation |
| `visibility/` | Culling and visibility passes |
| `materials/` | Material inputs and surface evaluation |
| `emitters/` | Lights and emissive geometry |
| `transport/` | Light transport and ray integration |
| `shadows/` | Shadow maps and other light-visibility techniques |
| `indirect/` | Indirect-lighting techniques and their persistent data |
| `reconstruction/` | Temporal accumulation, denoising, and image reconstruction |
| `postprocess/` | Tone mapping and display-space effects |

Keep a technique's shaders with the renderer subsystem that owns the technique.

## The editor frame

| Pass | Inputs | Output |
| --- | --- | --- |
| Shadow depth | Static geometry and light camera | 2048 × 2048 directional shadow map |
| Camera surfaces | Static geometry and viewer camera | Camera depth and world-space normals with roughness |
| Light visibility | Camera depth, scene, and a shadow map or triangle BVH | Screen-space direct visibility |
| Ambient occlusion | Camera depth, surface normals, and projection | Screen-space ambient visibility |
| Final lighting | Direct and ambient visibility masks, camera depth, geometry, and opaque material values | Scene-linear RGBA16F lighting |
| Screen reflections | Camera depth, surface normals and roughness, and scene-linear lighting | Reflected radiance and hit confidence |
| Display | Chosen pass output | RGBA8 viewport and PNG preview |

The renderer records these passes in order. Hard, filtered, and contact-hardening shadows read a shared depth map. Software ray-traced shadows traverse a scene-level GPU triangle BVH and can skip the shadow map pass. The editor builds the BVH when ray shadows are selected and refreshes it with geometry edits in that mode. Screen reflections march against camera depth, refine visible hits, and sample scene-linear color. Their confidence falls off with roughness, distance, and screen edges. The editor can inspect this pass independently of final compositing.

The editor previews these same outputs in its native D3D12 viewport. Picking and XZ dragging use the same camera projection as the renderer. Final lighting uses GGX direct lighting and a sky/ground ambient approximation. The display pass tone maps linear lighting and encodes it as sRGB. Intermediate masks keep their direct grayscale values. The selection outline draws over the final preview. PNG export reads back the render preview without the outline.

The graphics layer publishes GPU timestamp intervals after the frame fence completes. The final viewport shows the total of the render and display pass intervals. Selecting an intermediate output shows that pass's interval. Capture runs use a fixed view with GPU completion and readback on each saved frame.

## Scene files

The bundled scenes in `editor/scenes/` use meters and a Y-up coordinate system. Each file has one camera, one directional light, and any number of boxes or columns up to the renderer's vertex limit. The camera line gives its position and look target. The light vector points toward the light. Boxes use center and full dimensions. Columns use base center, radius, and height. Geometry lines give linear RGB components between 0 and 1, followed by an optional quoted name and optional `surface ROUGHNESS METALLIC` values. Both surface values are in the range 0 to 1 and default to 0.62 and 0.

```text
# Camera position and look target
camera 4 3 -6   0 0.5 0
light -0.6 0.9 -0.4
box 0 -0.1 0    10 0.2 10   0.5 0.5 0.5
column 0 0 0    0.35 1.5    0.7 0.4 0.2    "Test column" surface 0.35 0.8
```

| Area | Standalone inputs needed for the next port |
| --- | --- |
| GPU scene and culling | Stable instance and material IDs, GPU scene residency, and a D3D12 indirect submission format |
| Cascaded and cached shadows | Depth-array cascades, stable split selection, and later dirty caster bounds plus fence-aware page residency |
| Temporal reconstruction | Motion vectors, previous transforms, object identity, and history invalidation |
| General ray transport and probes | Per-mesh BLAS and instance TLAS storage, refits, surface evaluation at ray hits, and shared emitter buffers |
