# Source layout

| Directory | Owns |
| --- | --- |
| `engine/core/` | Engine-wide C++ utilities and types |
| `engine/platform/` | Windowing, input, and native OS interfaces |
| `engine/graphics/` | GPU resources, submission, and presentation |
| `engine/renderer/` | Scene rendering, frame passes, and rendering techniques |
| `editor/` | The viewer executable and interactive inspection tools |
| `tests/` | Tests and their fixtures |
| `docs/` | Architecture and other project documentation |

The viewer drives the engine. The renderer decides what to render and publishes named pass outputs for the viewer to inspect. Graphics owns how to allocate, bind, submit, synchronize, and present GPU work.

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
| `shaders/` | Shader compilation, loading, and shared graphics shader code |
| `diagnostics/` | GPU debug markers, timings, and backend diagnostics |

Keep D3D12-specific implementations under `d3d12/` and shared concepts in their owning directories as they emerge.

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

## The viewer frame

| Pass | Inputs | Output |
| --- | --- | --- |
| Shadow depth | Static geometry and light camera | 2048 × 2048 directional shadow map |
| Light visibility | Shadow map, scene, and viewer camera | Screen-space visibility mask and camera depth |
| Final lighting | Visibility mask, camera depth, geometry, and colors | Diffuse lighting and sky color |

The renderer records these passes in order. The viewer can preview the shadow map, visibility mask, or final color. Both shadow techniques read the same depth map. The shader entries in `engine/renderer/shadows/shadow.hlsl` implement the hard and filtered visibility passes. The renderer compiles the entries declared in `engine/renderer/frame/renderer.h`.

The current graphics layer submits one frame at a time. Capture runs are for inspecting output at a fixed view, with GPU completion and readback on each saved frame.

## Scene files

The bundled scenes in `editor/scenes/` use meters and a Y-up coordinate system. Each file has one camera, one directional light, and one or more boxes or columns. The camera line gives its position and look target. The light vector points toward the light. Boxes use center and full dimensions. Columns use base center, radius, and height. The last three numbers on a geometry line are linear RGB components between 0 and 1.

```text
# Camera position and look target
camera 4 3 -6   0 0.5 0
light -0.6 0.9 -0.4
box 0 -0.1 0    10 0.2 10   0.5 0.5 0.5
column 0 0 0    0.35 1.5    0.7 0.4 0.2
```

## TajsGodot porting references

TajsRenderer's C++ implementation lives under `servers/rendering/renderer_rd/tajs/` and its shader sources under `servers/rendering/renderer_rd/shaders/tajs/`. Use them as references and build each port against TajsEngine's own interfaces.

Start with a complete pass and the intermediate images needed to inspect it. For example, `tajs_frame_plan.h` can inform frame planning, and `tajs_raster_shadow.glsl` and its includes can inform a shadow-map pass. Translate Godot scene and viewport inputs into TajsEngine frame inputs, and adapt rendering-device calls and shader bindings to the new graphics layer.
