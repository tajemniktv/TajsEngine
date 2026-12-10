# TajsEngine Architecture

Start here for system ownership and the boundaries that changes must preserve.
TajsEngine is a Windows x64, D3D12-focused engine with one shared engine library:
the editor, CLI and capture hosts are consumers, not alternative implementations
of project authoring or rendering.

## System documentation

Use the major system names from the [Area field on Project #8](https://github.com/users/tajemniktv/projects/8/views/1)
as a starting point for folders. Each migrated system has an overview linking to
its subsystem specs. Keep each contract in one place, link existing references
until they move, and distinguish implemented behavior from intended design and
open decisions.

- [World](world/README.md): the first system folder. Start here for ECS, Level
  and Composition ownership, and the difference between authoring and Play.
- Existing references stay in place while other areas are organized:
  [editor and UI](editor-ui.md), [asset authoring](asset-authoring.md),
  [renderer](renderer-port.md), and [build and validation](development-validation.md).

## Source layout

| Directory | Owns |
| --- | --- |
| `engine/core/` | Shared value types, input events, image pixels, and C++ utilities |
| `engine/ecs/` | Portable TajsECS entity lifetimes, typed component pools, queries, change cursors, and deferred commands |
| `engine/assets/` | Typed asset registry, native storage, importers, authored materials, and derived-data caching |
| `engine/entity_graph/` | ECS scene worlds, persistent identity, authored components, hierarchy, transform evaluation, and graph codec |
| `engine/scene/` | Level settings, graph authoring operations, semantic validation, and render-world extraction |
| `engine/project/` | Native project transactions, revision checks, document identity, and headless project authoring |
| `engine/platform/` | Windowing, input, native image codecs, and filesystem journal and locking |
| `engine/graphics/` | GPU resources, submission, and presentation |
| `engine/renderer/` | Scene rendering, frame passes, and rendering techniques |
| `engine/ui/` | Retained widgets, layout, input, and semantics, with separate Windows Automation and D3D12 composition adapters |
| `engine/ui/controls/` | Reusable fields, menus, dialog hosting, scrollbars, tab sizing, and splitter gestures |
| `application/` | Windows entry point, CLI mode selection, initialization policy, and engine-aware commands |
| `editor/` | Document views, window hosting, editor tools, and the integrated native workspace |
| `tools/capture/` | Offscreen capture host and versioned capture reports |
| `tests/native/` | Subsystem-owned GoogleTest cases linked into test-enabled application builds |
| `tests/support/`, `tests/fixtures/`, `tests/shaders/` | Test lifetimes, deterministic inputs, reusable scenes, and test-only compute shaders |
| `tests/python/`, `tests/workflows/` | Python tooling checks and external application and desktop workflows |
| `docs/` | Architecture and other project documentation |

TajsEngine targets Windows x64. The native editor and the offscreen capture mode use the same engine library (`Tajs::Engine`). The dependency-free `Tajs::ECS` target retains platform-independent C++23 interfaces inside the Windows application build. CMake enforces source include boundaries between Core, ECS, the Entity Graph, Assets, Project, Scene, Platform, Graphics, Renderer, and TajsUI. Graphics receives native texture formats and packed mip data. Assets handle texture preparation and caching, and renderer publication maps the prepared texture format to D3D12. TajsUI controls and text layout depend on the UI core and DirectWrite. The compositor and glyph atlas are the UI adapters that use Graphics. Ninja reads Slang depfiles so changes to an imported module rebuild its dependent shader entries and descriptor variants.

## Application and development tools

`TajsEngine.exe` starts the editor by default or with `--editor`. The application layer dispatches
CPU project and asset queries/edits, graphics information, offscreen captures,
diagnostics session commands, glTF probes, the ECS benchmark, and native tests.
The editor consumes project and render services through the same engine APIs as
the file-based commands. Project validation checks the native descriptor,
startup Level, decoded Levels, and asset dependency closure without starting a
device. Capture and presentation construct their graphics services explicitly.
Live Tracy profiling starts only in host modes that provide it. Test and
discovery invocations leave the optional Tracy client idle.

`TajsDiagnostics` and the former validation-probe and benchmark executables have
application modes. `TajsProcessDump.exe` can collect from another process, even
when the application has stopped responding. `TajsGpuCounters.exe` owns the
isolated vendor profiler runtime and its replay jobs. Python remains responsible
for CMake, CI, corpus and benchmark scheduling, external process control, Blender,
and analysis. See [development validation](development-validation.md).

Levels and Compositions share ECS-backed entity storage. The [World overview](world/README.md) leads to the [authored graph and link contract](world/levels-and-compositions.md) and [TajsECS](tajs-ecs.md) storage details.

`TransformSystem` owns a revision-keyed immutable transform snapshot. Local transform, parent, or structural changes invalidate it; name or light-property edits reuse it. Evaluation preserves affine shear and reflection, resolves parents before children, and rejects cycles and invalid transforms. A changed hierarchy currently reevaluates as a whole. Reparenting and parent deletion validate proposed world placements before committing component writes. A world copy receives a fresh ECS identity, so undo snapshots, previews, and independent simulations cannot accidentally reuse each other's handles.

The editor and file-based CLI use `ProjectAuthoringSession` for drafts, validation, transaction history, and saving. Document keys contain a kind and a persistent ID. Each transaction records the Level, assets, or project settings it changes. Each document tracks its own saved baseline. Targeted saves include required dependencies and use the same revision-checked write as Save All. `NativeProject` owns mixed Level, descriptor, and asset publication. Under the project lock, it checks staged Levels and Compositions and affected saved dependents against the assets that will be published. `NativeAssetStore` indexes assets and prepares manifests. Platform code owns the file transaction journal and recovery.

`EditorProject` owns the current authoring session, editor project generation, and catalog of Levels. `DocumentViews` owns open view identities and host assignment. `EditorWindows` owns the native hosts and retains retired windows through the last presentation submission. Main and floating hosts use the same input and presentation implementation. Docking moves the same view between hosts. The command queue preserves input across modal transitions and rejects commands from previous projects. The Content Browser owns its listing, filters, and selection separately from Workspace layout.

`LevelViewport` owns Level render publication and frame scheduling. `AssetImport` coordinates asynchronous source reads. `ProjectAuthoringSession` accepts authored changes through semantic validation and reports the documents and render inputs that changed. Views whose render inputs changed call `extract_render_world` to query mesh and light component pools and resolve their assets into a `RenderWorldSnapshot`. Worlds without Composition links avoid an unnecessary resolution copy. Publication follows explicit document order, independent of component-pool relocation. Snapshots retain the asset handles and evaluated values needed by rendering after the source world changes. A failed publication keeps the last preview and a later invalidation can retry. File-based authoring uses the session without constructing a window or renderer. See the [editor UI contracts](editor-ui.md) for commands and view lifetimes.

`Tajs::Capture` drives the offscreen renderer with saved Level data or a supported top-level model source, including glTF, GLB, OBJ, FBX, PBRT and evaluated Blender scenes. It frames source models with a temporary camera and returns the artifacts and final frame diagnostics to its caller. The CLI writes the capture report and the Lab benchmark reads it. Importers retain format-specific diagnostics; see [source import contracts](asset-import-formats.md).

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

The native direct queue has three slots, each with a command list, allocator, and completion fence value. Each scene slot owns its frame constants, timestamp readback, and a snapshot of shader-visible scene descriptors. Interactive hosts can try to begin a frame without blocking on a busy slot. Scene uploads are ordered on the same queue and reuse bounded staging arenas. Resize retires scene products and view history through their last direct-queue fence. Each host owns an explicit swap chain with its own extent and last presentation fence. A surface can resize once that fence retires. The device owns allocation, validation, and the direct queue. Pixel capture synchronizes for readback.

For a composed window frame, the host begins a direct command list and calls `Renderer::record` only when the scene or view needs a new image. `Renderer::preview_texture` exposes the display-encoded RGBA8 UNORM preview in `PIXEL_SHADER_RESOURCE | COPY_SOURCE` state. The host can sample it in the same list after recording the scene or in a later list on the same queue, using an ordinary UNORM view. The texture belongs to the renderer. Re-query its handle after resize and expect an empty result until a new scene preview is recorded. The renderer keeps already submitted references alive across resize. The host separately binds the swap-chain RTV, draws UI over the window, ends the back buffer in `PRESENT`, and submits for presentation. Composition-only frames can reuse the last preview without advancing scene history. The renderer can also redraw selection and gizmo overlays from the same completed scene products, after display conversion. The capture host still uses synchronous draw and readback.

Resource storage uses committed heaps, and whole meshes and textures are the load units. `RenderResources` shares immutable vertex and index buffers, packed GPU mesh BLAS atlases, uploaded material textures, and environment textures on one device. A software ray view retains the atlas it binds and owns its refittable TLAS, material data, and instance placements. Each view also owns its descriptor bindings, targets, and render history. Per-instance streams carry affine transforms, material parameters, and texture bindings. Texture views preserve sRGB color and linear data roles. Shadow depth, camera depth and software shadow queries share the explicit level-zero alpha coverage rule. At a fixed instance count, edits copy only changed instance ranges. Camera draws can use compute frustum culling, stable instance compaction, and D3D12 indexed indirect commands. Shadow maps consume the original caster stream. Coverage data has an independent upload so alpha edits can reuse acceleration storage. Descriptor heaps check slot bounds and shader visibility. The renderer chooses formats, pass resource lifetimes, and bindings.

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

Keep a technique’s shaders with its C++ owner. Shader modules use the renderer directory as the import root and export the types and functions their consumers need. `Renderer` coordinates the frame, `FramePipelines` owns the pipeline states, and `FrameTargets` publishes the viewport textures. `RenderScene` publishes instance and material data, with `RayScene` owning software ray buffers and bindings. `ShadowSystem` owns map caches. `DiffuseProbes` maintains camera-near world-cell neighborhoods, and `ViewHistory` owns accumulation for the renderer’s current viewport. The frame uses stable descriptors for each history target, so queued views can read the appropriate ping-pong texture. [Native renderer port and controls](renderer-port.md)

## The editor frame

| Pass | Inputs | Output |
| --- | --- | --- |
| Shadow depth | Static geometry, viewer camera, and lights | Four stable 1024 × 1024 cascades for the first visible directional light, a coarse 2048 × 2048 diagnostic, and a shared per-light depth array |
| Camera surfaces | Raster geometry or software primary rays and viewer camera | Depth, normals/roughness, geometric normal, durable ID, motion; shared material/UV guides when required |
| Visibility resolve and depth pyramid | Triangle IDs, native mesh/material data and camera depth | Reconstructed barycentrics/shared camera surfaces and conservative hierarchical depth for instance occlusion |
| Light visibility | Camera depth, scene, and a shadow map or triangle BVH | Screen-space direct visibility |
| Ambient occlusion | Camera depth, surface normals, and projection | Screen-space ambient visibility |
| Final lighting | Direct and ambient visibility masks, camera depth, geometry, and opaque material values | Scene-linear RGBA32F lighting |
| Screen reflections | Camera depth, surface normals and roughness, and scene-linear lighting | Reflected radiance and hit confidence |
| Composition and view layers | Opaque lighting, reflections, sorted transparent/refractive sections | Composited scene-linear radiance and reactive coverage |
| Path transport | Ray scene, selected primary provider, sample budget | Raw accumulated scene-linear reference radiance |
| Reconstruction | Radiance, depth, motion, reactive coverage and surface guidance | TAA, FSR temporal reconstruction at the display extent, or display-only path denoising |
| Display | Chosen pass output | RGBA8 viewport and PNG preview |
| Generated presentation | Eligible viewport color/depth/motion and separate window UI | SDK proxy swapchain presentation; offscreen captures remain rendered frames |

The frame plan resolves the requested output and provider against the published scene. It declares each selected pass’s inputs and outputs, accounts for cached products, and reports the effective provider and any fallback. A ray scene can be published and empty. A missing or stale ray scene can fall back to raster shadows, screen-space effects, or environment diffuse lighting. A requested reference or probe preview with missing inputs displays an unavailable status.

Hard, filtered, and contact-hardening shadows use texel-stable cascades with overlapping split transitions for the first visible directional light in Level order. The Shadow Map and Visibility views show that light. Changed camera slices or casters invalidate the affected cache. Shadow-free outputs skip cascade preparation and allocation. The other shadow-casting directional lights each use one bounds-fitted 512 × 512 layer in the depth array shared with point and spot lights. Narrow spots use one layer and point lights and near-hemispherical spots use six. The atlas assigns layers in Level order. The layer budget is one eighth of the adapter's reported video-memory budget expressed in 1 MiB layers, between 32 and 2048 layers, with 128 layers when the budget is unavailable. Directional lights that cannot reserve a layer retain direct lighting without raster shadows and the renderer logs the count. Hard mode uses a single atlas tap. Filtered and contact-hardening modes use 3 × 3 atlas filtering for these lights.

Software ray-traced lighting and path transport traverse a scene-level GPU triangle BVH and evaluate each shadow-casting directional light independently of the raster atlas. Transform edits refit the TLAS, and changing mesh membership can repack the BLAS atlas. A stackless light tree rejects out-of-range point and spot subtrees. Directional lights have unbounded reach and small tables retain a linear control path.

Diffuse probes retain two 8³ camera neighborhoods with toroidal world-cell stamps and a bounded update queue. Overlapping cells survive camera movement; unwritten cells and the neighborhood boundary blend to environment diffuse. Geometry changes carry conservative old/new dirty bounds. Light, material, environment, or unbounded directional-shadow influence invalidates both neighborhoods. Probe updates reset temporal lighting independently of raw path history. Captures wait for pending cells and temporal settling before exporting.

Primary visibility and lighting transport are separate choices: direct raster, triangle visibility buffer, or software primary, combined with composable effects or path lighting. Shared surface products supply stable material rows, UVs, front-face state, normals, motion, and identity without forcing the primary providers to share their internal geometry layout. Independent Path Reference traces its own primary rays for triangle scenes. Native zero-area points and lines explicitly select and report raster-primary fallback. Both path modes accept bounded sample batches and default to a finite sample limit, including existing projects without an explicit continuous setting. The authored `continuous_reference` setting enables ongoing interactive accumulation; captures always enforce their finite limit. A separate guided filter can denoise display radiance without changing raw accumulation or PFM exports. Screen reflections march against camera depth, refine visible hits, and sample scene-linear color. The hybrid option fills low-confidence samples from world-space queries.

The camera surface pass writes 64-bit scene entity IDs and backward motion for opaque and masked geometry. Motion stores the previous UV minus the current UV, previous device depth, and validity. UV motion includes the viewport’s actual sample jitter. Its transform data comes from the last submitted surface frame. Temporal antialiasing uses that motion for camera and rigid-object movement and rejects prior samples with a different entity ID or incompatible depth. Compatible transform edits restart the settling period and retain eligible history. Changes to topology, materials, lighting, viewport size, camera clip planes, or active temporal inputs can reset history. The path reference restarts accumulation on scene radiance changes. Display exposure is applied after accumulation.

The editor displays those outputs in a TajsUI image widget on the window hosting the Level view. `LevelViewport` requests scene recording for changed data or extents, a missing preview, available unfinished path sampling, pending active probes, or remaining TAA phases. It retains actual pending demand when a presentation first services the UI or a submission fence is busy. A settled view stops requesting scene frames; opening the Output popup reuses the existing image and extent, and selection can refresh only its display overlays. The host records the UI into the back buffer and presents independently. Picking and gizmo dragging use the scene image rectangle and the renderer's camera projection. Scene targets and swap-chain buffers have independent dimensions.

Final lighting uses GGX direct lighting and a sky/ground ambient approximation. The display pass tone maps linear lighting and encodes it as sRGB. Intermediate masks keep their direct grayscale values. Selection and gizmo overlays decorate the display image after tone mapping. Application chrome is composited later in display space. PNG export omits the editor UI and overlays.

The graphics layer publishes GPU timestamp intervals after the frame fence completes. The final viewport shows the total of the render and display pass intervals. Selecting an intermediate output shows that pass's interval. Capture runs use a fixed view with GPU completion and readback on each saved frame.

## Project files

Editor and capture hosts open the startup Level by ID from a `.tproject` descriptor. `.tlevel` files serialize asset IDs, named slot assignments, and component data. `.tasset` files store reusable authored assets with project-owned immutable bulk for large payloads. The Content Browser imports supported glTF/GLB, OBJ/MTL, FBX, Blender and PBRT sources as native assets and a Composition. PLY is accepted as a PBRT mesh dependency. Animation clips, skins and morphs are native payloads; the Blender bridge currently exports an evaluated static frame. The capture tool can also read supported formats directly for source inspection. See [asset and level authoring](asset-authoring.md) for the ownership, persistence, and reimport contracts and [source formats](asset-import-formats.md) for conversion limits.

Level entities can reference a parent by stable ID. The editor exposes local position, rotation, and scale. The underlying affine basis preserves shear and reflection through local edits, reparenting, and saving. Components and child entities inherit the entity transform. Mesh geometry and pivots belong to the mesh asset. Camera optics and light parameters belong to their components, with aim along the entity's local +Z axis. Use a child entity for a separately placed component. Reparent and promote-on-delete operations preserve world placement.

Levels and imported glTF geometry use meters and a Y-up coordinate system. Camera component clip distances use meters. The editor converts explicit length suffixes to meters before publication. Camera speed is in meters per second and node scale is dimensionless. The reference project at `projects/Lab` uses the same project layout and authoring commands as other projects.

Directional lights publish normal-incidence illuminance in lux. Point and spot light intensity is in candela, and normal-incidence illuminance within range is intensity divided by squared distance in meters. RGB emitter hue is normalized to unit Rec.709 luminance before applying the physical magnitude. The renderer stores radiance-bearing outputs in FP32 linear RGB with luminance in cd/m². Exposure compensation is applied at display time.

Levels and reusable Compositions serialize authored graphs with stable entity IDs in `graph.entities` and an allocator value in `graph.next_entity_id`. Graph schema 3 adds Composition source links and overrides and still reads schema 2. A Level's `settings` object holds its active camera, atmosphere sun, and environment selections. The existing `active_sun` field selects the procedural sky source. Every visible directional light contributes its own direct illumination regardless of the atmosphere selection. Render defaults belong to Project Settings. Shading parameters are authored in Material and Material Instance assets. [Tracked example Level](../tests/fixtures/rendering/Content/Levels/Cornell.tlevel)

### Content and memory lifetimes

The DDC disk budget governs regenerable texture products. Authoritative project bulk lives with the project. The registry loads native CPU payloads on demand and keeps them for the lifetime of their asset handles, including undo snapshots. Renderer allocations follow the published world and graphics submission lifetime.

Future residency policy can budget CPU asset payloads, GPU geometry, textures and acceleration structures, and transient rendering or staging memory independently. Each budget has a different owner and release point.

| Area | Standalone inputs needed for the next port |
| --- | --- |
| GPU scene and culling | Cluster/meshlet LOD, grouped arenas and workload-driven improvements beyond existing instance Hi-Z compaction |
| Shadow scaling | Measured caster culling and later fence-aware fine-page residency against the cascade control |
| Temporal reconstruction | Broader disocclusion/transparent-motion quality measurements and provider-specific performance qualification beyond the integrated FSR path |
| General ray transport and probes | Stronger leak controls, secondary-hit texture footprints, and separately budgeted radiance histories |
