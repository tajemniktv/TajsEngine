# Architecture

Read [Design](DESIGN.md) for intended behavior, terminology and decisions that
span systems. This page describes how the engine implements those ideas, its
current limitations and local design rationale. A stated target can still be
unimplemented or awaiting qualification.

Taj's Engine has one authoring model and several ways to use it. A Scene opened
in the editor and the same Scene rendered from the command line go through the
same scene evaluation and rendering code. A host decides what to open, when to
advance time and where to send the result.

## System boundaries

```text
                      Application
              /            |            \
     Editor workspace   TajsPlayer    Commands and capture
              \            |            /
                    Engine services
```

[CMake checks source dependencies](../cmake/CheckEngineBoundary.cmake).
The diagram shows callers above the services they use.

- [Application](../application/) selects the process mode, parses options and
  composes services. New commands translate user input into engine operations.
- [Editor](../editor/) owns the workspace, document views, tool interactions,
  prompts and focus. It translates a gesture into an authoring operation.
- [Engine](../engine/) owns the operations themselves. A project edit, simulation
  tick or render request must work without editor state.

[Core](../engine/core/) supplies common value types and utilities.
[Platform](../engine/platform/) handles native windows, input and OS services.
[Graphics](../engine/graphics/) owns device and submission mechanics.
The editor and renderer use those boundaries when interacting with Windows
and Direct3D 12.

### Shared engine contracts

Core supplies values and mechanisms that have the same meaning for multiple
owners. Domain decisions stay with the owner. For example, a worker can
report cancellation, but only the World that requested a navigation result
can decide whether that result still applies.

[Engine tasks](../engine/core/tasks.h) share one enkiTS scheduler. A dispatcher
accepts work from any owner and isolates callers from inline execution when a
scheduler pipe fills. The pool uses half the logical CPU count,
clamped to 3–16 workers. On a 5800X the eight-worker budget permits six
background workers and seven workers shared by background and interactive
jobs. Simulation can use all eight. Outstanding root limits are 384, 512
and 4,096 respectively. Work already executing cannot be preempted.
Simulation gets the first available worker. After an interactive dispatch,
if no background root is running or dispatched, the next shared slot can
serve a waiting background root ahead of the interactive backlog. Further
background work leaves a slot for interactive arrivals. Continuous simulation
load or blocked workers can still delay background work.

Nested ranges inherit the submitting worker's priority and share its class
budget. When no helper is available the worker runs the range itself.
External owners participate and join claimed invocations. Queued helpers
that arrive after completion cannot access borrowed data.

Use owned inputs and poll futures on the owner. `core::async` invokes the
callable as an lvalue and accepts only values or void. Returned data must
remain valid after the callable is destroyed, including any views or pointers.
The executing callable is destroyed before readiness on success and failure.
This guarantee does not extend to separate packaged tasks or scheduler
bookkeeping. Dropping the future neither cancels nor joins the task.
Explicitly drain operations borrowing owner state before destruction.
A worker can join nested ranges through `parallel_invoke`, which participates
in execution. Avoid blocking a worker on another root future. Producers own
cancellation tokens, byte limits and the decision to retry a rejected request.
The window, presentation, fixed-tick and continuous telemetry owners retain
their dedicated threads. Pipeline preparation serializes driver work per
compiler queue on the shared workers.

The [foundation work](https://github.com/tajemniktv/TajsEngine/issues/272)
applies these rules across existing services. The table describes the target
contract wherever a service currently makes the decision locally.

| Boundary | Producer owns | Consumer must check |
| --- | --- | --- |
| Assets → World | Stable asset identity, dependency revisions and complete immutable products. Derived data can be regenerated. | The requested revision still matches. Retain the previous usable product during replacement or report unavailability. |
| World → views and queries | Ordered evaluation, identity within a World, current and previous influence of changes. | A skipped change, reused slot or lost history cannot leave stale coverage. Refresh fully when the affected region is unknown. |
| Owner → background work | Input lifetime, work limits, cancellation and the point at which a result becomes visible. | Accept completions on the owning thread only for the current request and live owner. Completion order cannot choose simulation order. |
| Renderer → graphics | Quality policy, required coverage and acceptable reductions. | Graphics accounts for physical backing, peak replacement cost and outstanding submissions. A logical eviction cannot release memory still in use. |

Keep authored identity, world revision, simulation tick, render sample and
GPU fence distinct. A Play copy can advance while the same authored asset is
open for editing. A view can skip revisions or redraw without a tick. A GPU
submission can outlive its view. Diagnostics should correlate these events
without treating any one counter as the clock for all of them.

[Background requests](../engine/core/background_request.h) carry cancellation
through the owner's final check, even after worker completion. Navigation
rejects a second request until the first drains. Workers never need an
owner callback to finish. Queue bytes measure
the fixed request record, excluding referenced assets, detached Scene data
and worker scratch. Wait, execution and age at collection are separate
intervals. None of these intervals advances simulation time.

World placement uses metre-based float transforms. Local authoring precision
can disappear when composing an absolute hierarchy, before camera subtraction
or GPU upload. At 100 km an absolute float has 7.8125 mm spacing. The
[precision fixture](../tests/native/scene/world_precision.cpp) compares
root anchoring and double composition with absolute and relative handoffs.
Both experiments leave native storage unchanged. A wider intermediate alone
cannot preserve a sub-spacing offset through an absolute float handoff.

Any change of origin must transform ray endpoints, collision queries and
geometry into the same frame. Keep each view's previous pose paired with
its previous camera and origin. Reset history when that mapping is lost.
A view must never move another view's World to make its own numbers smaller.

### Capability parity

The [TajsGodot comparison](https://github.com/tajemniktv/TajsEngine/issues/273)
uses observable behavior as the unit of parity. Distinguish the dedicated
Tajs renderer, optional pilots, inherited Forward+ paths and archived
experiments. An algorithm present in a checkout may have no active consumer.
Identify the producer, effective provider, scene, hardware and fallback
before comparing results. Native projects keep their own data model.

For example, the native local shadow cache updates dirty rectangles in
resident slices. The fork's directional pilot reused light-space pages as
the camera moved. One validates local invalidation, the other tests directional
coverage under scrolling. Similarly, a matching eight-child traversal width
does not establish the same hierarchy, storage cost or query performance.

### Editor automation

The [linked chair workflow](../tests/workflows/model_import_workflow.py)
needs import, placement, property editing, undo, save prompts and inspection
of the saved Scene. Its Python driver owns the temporary project and process.
The [UI script reader](../editor/ui_script.cpp) accepts a file explicitly
selected with `--ui-script`. The editor dispatches the actions on its UI
thread through the same controls used interactively. Windows UI Automation
exposes the control tree to external clients and assistive technology.
Providers and queued widget actions retain the target's semantic ID, role
and ancestor path. The window thread checks the current binding before
dispatch. The Asset Inspector includes the view and asset in its panel ID
so a queued action cannot follow a reused control into a different asset.

Run trusted workflows only. File operations have the editor user's permissions
and no separate sandbox. Opening a project does not register an extension.
Control IDs, script operations and their consumers evolve together in this
repository. A new editor action can be implemented in source and rebuilt
with its tests. The chair workflow needs neither third-party code loading
nor a stable binary plugin interface.

## From project to editable world

### What is saved

The SQLite catalog (`.tproject`) holds a descriptor with content roots, settings and an
optional startup Scene. A null startup opens the project overview. A dangling
reference also opens the overview with a recovery warning. Neither case picks a
replacement or changes the descriptor. Headless rendering requires a resolvable
startup or an explicit Scene.

A Scene is an ordinary catalog record with a persistent UUID, kind
`AssetKind::Scene` and a `SceneAsset` payload. Its
[SceneDocument](../engine/entity_graph/scene_document.h) contains the authored
ECS graph, the next entity ID, active camera and environment selectors,
foliage and navigation settings. The native store uses the same revision,
source provenance and dependency checks as other assets. A `.tscene` may live
anywhere under a mounted content root. Its folder and root count have no
bearing on whether it can be opened, linked or chosen for startup.

Project descriptors and entity graphs both use schema 4. The loader
rejects unsupported versions without rewriting the files.

[Assets](../engine/assets/) owns typed content identities, dependencies, codecs
and payload lifetimes. Import records the source identity, recipe and merge baseline.
Reimport uses that identity to reconcile changes with authored edits. Each new import
creates a folder named after its source under the chosen Content destination.
The generated Scene sits directly in that folder, with assets grouped by kind
in subfolders such as Meshes, Materials and Textures. Renames and moves preserve
asset IDs.

[Engine Content](../engine/assets/engine_content.cpp) ships in the executable.
Its read-only catalog resolves reserved IDs through the same lookup as project
assets, including in dependency checks and captures. Only project records enter
the native store and disk dependency closure. Keep each published ID bound to its
original revision. Changes to a built-in that alter existing scenes require a new
ID and retention of the old definition in every host that loads those scenes.
A project cannot shadow a reserved ID. Unknown revisions fail resolution.
Previously saved project meshes and materials keep their original, editable IDs.
An explicit duplicate receives a new project ID and retains its dependencies.

### Project storage

[NativeProject](../engine/project/native_project.cpp) publishes through the
[catalog](../engine/assets/catalog.cpp). The descriptor, metadata, revisions,
dependency edges, import provenance, virtual paths and object references share
one generation. A path ending in `.tasset` or `.tscene` identifies a logical
record. Moving a folder updates paths and leaves payloads, entity IDs and
AssetIds intact. Empty folders have their own rows. Ordinary files under a
mount remain filesystem entries. Their renames are outside SQLite crash recovery.

An open takes a short read transaction for the descriptor and metadata index.
The authoring session, undo history and PIE can retain old object hashes through
a shared reader lease. Deferred loads resolve by hash even after a later save.
A writer serializes publication, refreshes the index when the generation has
advanced, checks the edited revisions and tests the proposed dependency graph.
It flushes new packs and publishes their immutable names before committing the
index. An existing catalog uses WAL with FULL synchronization. A new catalog is
built privately and renamed only after commit. A crash can leave unreferenced
packs. Recovery never reconstructs published state by scanning folders.

Publication updates changed records, virtual path keys and affected reverse
dependencies in place. Entry order can change on deletion. Use persistent IDs
for lookup and apply display ordering in the consuming view.

The index maps SHA-256 object IDs to inline bytes or ordered extents in
`Packs/<sha256>.pack`. Each extent is raw or independently LZ4-compressed and
has a decoded checksum. Objects up to 1 KiB are inline. Range reads dispatch
through the engine task pool, touch only overlapping 64 KiB blocks and retain
the reader until completion. The mapping cache holds up to eight 64 MiB packs
plus in-flight reads. Sequential reads prefetch one block outside task
workers. Full reads verify the object digest. Section reads check the blocks
they touch. New meshes index section offsets and split compressed geometry
into independently decoded chunks. Older meshes need a rewrite for selective
section reads. Terrain heights, volumes and environment samples stream into
typed arrays. Full asset requests still allocate the decoded result. Objects
remain limited to less than 4 GiB each.

Authored objects, including mesh geometry and terrain edits, need the catalog
and packs together. The imported Scene or standalone image records
`source.inputs` with relative names, sizes and hashes for relocation checks.
These entries do not retain objects. Native geometry and encoded images
are stored independently. A previously retained or explicitly archived
`source.snapshot` keeps its own objects, even after a normal refresh.
Content Browser moves update the upstream path on each group member in
the same catalog transaction as any virtual path changes. A failed commit
moves the loose item back. Renaming the original preserves the accepted
snapshot filename in `source.snapshot_primary` when it differs. Moving a
dependency separately is blocked if the recorded relative path would break.
For moves outside the editor see [storage commands](DEVELOPMENT.md).
The editor reads upstream files for reimport regardless of historical
`source.options.source_mode` values.
Content deduplication, verification and compaction cover these objects along
with other project data. Rebuilding derived data needs no loose source tree.
Offline compaction requires exclusive access, repacks live references, commits
the new index, then retires unreferenced packs.
External versioning or sparse hydration can use immutable object identities
and a consistent catalog snapshot. Neither Lore nor Git participates in a save.

### Import memory and source lifetimes

The model readers and standalone texture importer use read-only Windows file
mappings. Source observation hashes mapped ranges in blocks. The source
handle prevents edits during each read. Before accepting a refresh, check
the reviewed file identities and dependencies again. Save the group and its
input manifest in the same project transaction.

Only explicit archive replay materializes retained inputs in a private directory
for the duration of decoding. Relative dependencies resolve inside that tree.
Blender still runs its bridge and requires the executable. Opening saved
native assets does not run the importer.

Large encoded images use independent delete-on-close files in the system
temporary directory. Read `ImageAsset::bytes()` for either storage form.
The last shared owner releases the file, so an imported draft can outlive
both its source and Blender's staging directory. FBX and OBJ release decoded
images after each material. Large parser arrays, glTF attribute scratch
and tangent frames can also use file-backed storage.

Staged geometry streams share mapped blocks until the last stream releases
its reference. At model import handoff, `Asset.Import.StagedGeometryBackingBytes`
counts each retained mapping once, even if a small slice is all that remains.
This measures mapped file extents. Peak scratch and physical working set
require separate measurements.

Plan for free space on the temporary drive as well as the project drive.
Mapped pages contribute to the working set. Geometry, animation, individual
decodes and the Blender process can still require substantial memory.
Per-resource limits, including native object sizes, still apply.

OBJ batches triangles by material and preserves polygon smoothing across
batches. It reports skipped zero-area faces and triangles that collapse at
native precision. Entirely collapsed models fail. Nonplanar polygons require
authored corner normals. Warped quads use the diagonal that minimizes the
angle between the two triangles.

The [OBJ importer](../engine/assets/obj.cpp) builds a
[canonical mesh](../engine/assets/canonical_mesh.h) per imported part.
Point identity spans material sections within that part. Ordered face loops
retain source corner indices, raw UVs, effective UVs, normals, smoothing
groups and the distinction between missing and authored attributes.
Each rendered triangle records its face and three corners in native winding.
Section order links those triangles to the mesh's material slot bindings.
Source indices identify elements within the imported revision only.

The [glTF/GLB importer](../engine/assets/gltf.cpp) uses indexed sections of
the same [native mesh](DESIGN.md#canonical-geometry). Each decoded primitive
defines its own point indices. Strips, fans and loops expand to ordered
triangles or segments. Positions and attributes use native space while
corners retain source order. The definition records the winding permutation
and which normals, tangents and colors were supplied, along with UV sets,
joint influences and morph deltas. Blender shares this decoder at its
evaluated interchange boundary.
Earlier modeling topology and connectivity across those primitives remain unknown.

FBX retains control-point identity across material sections, polygon boundaries,
source face numbers and the triangulator’s corner choices in native winding.
Its indexed attributes contain converted UVs, colors, repaired normals and
deformation inputs before tangent splitting. Faces with no surviving triangles
are omitted. The definition cannot recover an exporter’s earlier modeling history.

PBRT retains indexed shapes before flat-normal expansion and tangent generation.
Bilinear patches keep four boundary corners and the chosen diagonal. PLY input
starts at the decoded triangle mesh. Analytic shapes and curve batches start at
their tessellated surfaces, with strand frames retained for curves. These meshes
do not preserve editable analytic parameters or spline control points.

The [section builder](../engine/assets/canonical_mesh.cpp) derives render
vertices, including flat normals and tangent chart splits where needed.
`canonical_triangle` maps an exact section triangle to the native mesh's
face and corners in draw order. Editing tools derive edge incidence on
demand. The catalog stores canonical geometry and derived streams separately.
A full mesh load checks source attributes and correspondence and retains
both in CPU memory. Explicit `verify-meshes` also rebuilds generated frames.
A section range read needs only derived streams. OBJ, FBX and PBRT importer
version 2 and glTF version 3 require the definition. Reimport older assets to
recover it.

### Blender interchange

The [Blender bridge](../tools/import/blender_bridge.py) evaluates geometry
at the saved frame. It can also sample parent-relative object transforms
over the active scene range, including constraints, into one native clip.
Frame zero in the clip corresponds to the first scene frame. The bridge
uses the source frame rate including its fractional base. It samples 2–4,096
frames and at most 65,536 poses across objects with animation data,
constraints, rigid bodies or special parenting. Ordinary static children
inherit parent motion through the hierarchy. Larger ranges and unsupported
transforms fall back to the snapshot with diagnostics. Skin deformation,
shape keys, generated instances and animated shader values stay static.

The bridge writes a versioned scene index, external images and geometry
chunks of at most 64 MiB. The native reader validates attribute ranges
and adapts the descriptors to the shared model decoder. Blender's glTF
exporter is bypassed. The index is limited to 256 MiB. Blender still
evaluates the scene and extracts whole mesh arrays before batching faces.

Supported material inputs map directly to native channels. The bridge
uses projected coordinates for supported world-space box textures and
can bake shader inputs on a representative mesh or a reference UV plane.
A shared bake cannot reproduce every instance, ray or procedural change.

For Principled normals, a direct tangent image needs a matching image and
Normal Map chart, data encoding, unit strength and a frame-preserving
mapping. Other linked normals use a 1024² tangent bake on a suitable
single-material reference mesh. The bridge reports the bake or identifies
the omitted map when a reference is unavailable. The [stream reader](../engine/assets/blend_stream.cpp)
converts the normal image to native RGBA8 once per staged image. It uses
the same [V reflection](../engine/assets/texture_product.cpp) as OBJ and
FBX. Existing native textures
need reimport to receive this correction. See [normal direction](DESIGN.md#coordinates-and-normal-direction)
for the frame and strength rules.

The World becomes an environment image, evaluated as a panorama when
needed. For direct Volume Scatter boundaries the bridge samples a 32³
local-space density grid and a single scattering color for reference
path transport. It uses the first object's undeformed boundary at the
saved frame. Area lights integrate a continuous aperture with fixed quadrature.
Fast uses nine rectangle or eight ellipse samples. High uses 64 or 60,
respectively. High spreads rectangle samples across 32 rows with
positive, symmetric weights and staggers ellipse spokes to reduce
correlated shadow steps. Both preserve on-axis candela and evaluate the BSDF and
visibility per sample. High increases light and shadow work for every
consumer. The minimum full spread is 1°. Narrow cones and occluder edges
can still fall between samples. Under atlas pressure samples can share a
centroid projection or receive no map. Diagnostics count those samples
separately from deferred updates. Grazing shadows can require ray visibility.

Blender reimport uses the common material comparison. When the source
texture still matches, its UV channel can follow regenerated mesh coordinates
and tangents. A substituted image keeps its authored chart. Tangent-frame
bakes have distinct source names so they cannot replace the direct image
shared by other materials. The review distinguishes generated manifests
from the input locations used to evaluate the Blender source.
Replacing a changed hierarchy remains a separate decision.

For static interchange with Blender, use
`TajsEngine --open FILE.tscene --export-glb NEW_FILE.glb` or open a
`.tproject` to export its startup Scene. The destination must be new.
The [snapshot](../engine/scene/glb_snapshot.cpp) flattens visible triangles
to world metres and preserves valid normals, tangents, two UV sets, vertex
colors, basic metallic/roughness factors and embedded RGBA8 maps. HDR
textures lose range. Scene hierarchy, animation, lights, cameras, overlays
and advanced scattering do not round-trip. Keep the native project for
further authoring.

### Geometry and texture processing

Native mesh bounds must contain every indexed position before publication
or reimport. Conservative bounds may include unused vertices. This check
covers stored geometry. Deformation and instance transforms need their own bounds.

glTF preserves authored tangent frames. For missing frames, glTF, OBJ and
FBX use [MikkTSpace](../engine/assets/tangents.cpp) with the selected UV
channel. A split duplicates the matching skin and morph entries. Untextured
geometry uses an orthogonal basis. FBX import reports collapsed faces
it drops and invalid corner normals it replaces with face normals. A missing
named UV set falls back to the only available set. If the mapping remains
ambiguous, the importer omits the affected bindings on that mesh.

DirectXMath storage types define vertex
and matrix layouts. Slang compiles row-major matrices with precise floating
point and Shader Model 6.8. Device selection requires enhanced barriers
and Resource Binding Tier 3 or higher. Material shaders index texture and
sampler heaps directly. The device owns this requirement, so projects and
individual views cannot select a different binding method.
The graphics backend maps declared resource usages to synchronization scopes,
access masks and texture layouts. Initial layouts use the same policy.
Buffers have no texture layout. Hi-Z changes individual mip layouts.
Queue fences order producers and consumers across separate command queues.
Each [recording](../engine/graphics/commands/command_queue.cpp) can retain
several independent owners. Discard drops that recording's references.
Earlier submissions keep their own references until retirement, even when
they share an input with the discarded work. The queue keeps superseded
resources through earlier uses. Tile mappings enter a native queue directly,
so even a discarded command list can leave mapping work in flight. Its
queue retains the target and attached backing through a covering fence.
On confirmed device removal the queue rejects further work. Outstanding
recordings report loss with the removal reason and retain their owners
through teardown. A submission ID distinguishes work sent to the GPU from
work lost before execution. Neither outcome proves GPU completion.
Direct GPU timestamps do not include independent work before a queue wait.
Keep capability checks for wave operations,
native 16-bit arithmetic and direct heap indexing.

Native mesh bulk uses ordered meshoptimizer index sequences and lossless
vertex streams for assets with a primitive of at least 256 vertices (v4).
Small assets retain raw v3 streams. The encoded streams have a 1 GiB decoded
limit each. Derived LODs optimize cache and fetch order after attribute-aware
simplification. Spatial splits and meshlet scans preserve source triangle identity
and balance page sizes when the vertex limit binds.

DirectXTex decodes BC1–BC5 and BC7 DDS data and encodes BC1 and BC3–BC5
blocks in independent stripes. The engine retains the fast BC7 mode-6 encoder.
Power-of-two uncompressed linear RGBA8 products use the DirectXTex box mip filter.
Other products use area-weighted coverage for odd edges, explicit sRGB
handling and signed HDR data. The engine owns mip layout and cache keys. Automatic import uses the union of material
bindings. Opaque color and compatible mixed masks use BC7. Coverage color
uses BC3 for independent alpha indices and stays at full mip residency.
Occlusion uses BC4 red. Metallic-roughness packs green and blue into BC5
and restores their channel positions in the shader resource view. Tangent
normals qualify for automatic BC5 XY only when every decoded RGBA8 blue
code is at least 128 before dimension limiting. A negative Z keeps the
automatic product uncompressed. Explicit BC5 still reconstructs positive Z.
The texture inspector identifies this loss of signed Z. The original vector length cannot be
recovered from XY alone. Data and normals cannot
share this interpretation. Ambiguous normal cross-use, HDR, unsupported
semantics and unsuitable dimensions stay uncompressed. Compression is lossy.
A filtered alpha value can still cross a cutoff. Use an explicit uncompressed
override for exact comparisons. Two-channel DDS normals have no stored Z
and use XY reconstruction when the binding and dimensions permit BC5.
The optional **Auto · normal error** policy measures the actual BC5 and BC7
products against the equivalent linear RGBA8 XYZ product. It requires a
dedicated normal with stored XYZ and block-compatible dimensions. A negative
source Z excludes BC5 before capping. The CPU compares directions at every
mip center and halfway between levels at one displaced UV per fine texel.
A change between negative, tangent and positive Z disqualifies a candidate.
Among candidates within the sampled angle limit it minimizes mip payload,
then worst error. It keeps XYZ if neither saves space within the limit.
The native texture stores the limit and scores alongside the resolved format.
The inspector prepares the edit on a worker. It publishes only for the same
project, view and texture payload, rechecking bindings against the current
catalog. Only the resolved product reaches material readers. This test cannot bound
arbitrary UVs, hardware rounding, post-transform facing or highlight error.

Import review and the texture inspector share compression choices. Auto
shows the selected format. Owned model images can be checked together
to apply a shared choice. Auto evaluates each image separately. Borrowed
assets retain their own settings. Changing compression uses the saved
native image without reading the model. A dimension limit drops whole leading
levels from the derived product, leaving the encoded source intact.
`--project FILE.tproject --reimport-textures` reapplies the policy to
imported images from stored source bytes and current material bindings.
It preserves explicit overrides, mesh identities and scene edits.

### Materials and curves

See [native material properties](DESIGN.md#native-properties),
[texture sampling](DESIGN.md#addressing-and-reconstruction) and
[import mappings](DESIGN.md#source-mapping) for the intended behavior.

glTF/GLB, OBJ/MTL, FBX, Blender and PBRT importers translate source materials
into the same [typed parameters](../engine/assets/material_properties.h) that
the editor and CLI edit. Source keys identify imported assets. A mesh slot
references a material ID, so editing one shared material affects every use.
Create a material instance for a variation. It can override the scattering
model and individual parameters independently and reset each to its parent.
Switching models preserves inactive values.
In a material instance, **Sources** shows the base-to-leaf chain and
the material that supplies each displayed field. A local override can
equal its inherited value or explicitly clear a texture. Resetting that
field resumes inheritance. The Inspector obtains these sources from
the same resolution pass as the displayed values.

The material preview starts on a sphere with both UV sets. Pick a static
mesh, including the built-in plane, to test its actual geometry and UVs.
The preview uses the open material on every section and omits mesh paint.
Mesh selection and **Backlight** belong to that view. They leave the mesh
slots, material and Scene lighting unchanged.

The [viewport picker](../editor/scene_tools.cpp) and CPU ray traversal share
the [triangle intersection](../engine/core/triangle_intersection.h). Picking
uses the hit's barycentric weights for UVs and vertex alpha, including on
thin triangles. Scene picks skip null interfaces and sections excluded from the
camera. They test triangle sidedness in mesh space, preserving authored
winding under mirrored placement. Picking uses zero edge tolerance and excludes the far endpoint.
CPU ray traversal allows a small edge tolerance and includes both endpoints
of the supplied interval.

Selection, material drops and surface placement resolve [static
displacement](#geometry) on the current World before comparing hit
distances. The viewport shares immutable meshes from the last publication.
The [displacement cache](../engine/renderer/geometry/mesh_displacement.cpp)
checks the source, height binding, signed scale, convention, steps and
linear transform. Translation changes the hit without changing the mesh.
Each query applies the same budget in World order, including hidden casters.
A new edit can require synchronous subdivision before the next draw.
The result identifies the original placement and material slot. Camera
detail cuts, shading-only relief and the collision mesh do not define
this source query.

For masked selection and material drops, the picker decodes the source to
RGBA8 and samples alpha at level zero. It shares
[CPU texel addressing and filtering](../engine/assets/texture_sampling.h)
with mesh displacement. The picker uses float coordinates for texel selection
to match the [shader](../engine/renderer/materials/material-sampling.slang).
The [picking tests](../tests/native/editor/viewport_picking.cpp) compare
the selected object with raster and software-ray IDs on controlled masks.
A resolution cap or compression can change the GPU texels. The picker
doesn't read back the displayed frame.

A metallic/roughness binding can carry a recipe for one or two original
textures. It selects a linear channel or a constant one for each field and
can invert the roughness sample. Metallic inherits the primary UV mapping and
sampler until edited under **Metallic mapping**. An independent mapping
can reference the same image. Independent mappings, different extents,
mip generation, product formats or dimension limits produce two separately sampled textures.
Otherwise both fields pack into one texture. GLB snapshot export rejects
separate products because the destination slot supports only one mapping.
The [product builder](../engine/assets/texture_product.cpp) derives green
roughness and blue metallic from the resolved inputs. Material factors apply
after sampling. The original texture IDs remain dependencies of the material
for direct channel selections. OBJ luminance, gain, bias and shininess
conversion produce native scalar images on each input's own texel grid.
Reimport compares product compression separately when the old, local and
incoming bindings all carry recipes. A format override can stay in place
while source channels change. Conflicting changes to the channel recipe
still require review.
Changing the sampling settings keeps the recipe. Assigning a replacement
texture in the inspector replaces the entire binding's image recipe.
Use **UV → Texture channels** to select the channels, invert roughness or
choose a second texture for metallic. **UV → Product compression** controls
the format of both products when sampled separately. Each
derived image uses linear RGBA8 before optional BC5 G/B or BC7 encoding.
An override leaves other uses of the same source untouched. Automatic uses
the source compression for each product (the primary source when packed).
BC4 and normal-map BC5 sources yield uncompressed products.

Use a literal for a known material value. For example, `--set-asset-property
ID roughness 0.625` writes that value directly. For a variation based on the
current material, the same option accepts a [JSON graph](../engine/assets/material_graph.h)
as its value. This example produces 0.625 from a roughness of 0.5.

```json
{"version":1,"nodes":[{"read":"roughness"},{"constant":1.25},{"scale":[0,1]}]}
```

Each node reads an existing parameter, supplies a constant, scales a value
or mixes two values using `{"mix":[a,b,weight]}` with three prior node
indices. Indices start at zero. The last node supplies the edited value.
The graph runs once against the resolved material, so a saved instance
keeps its computed override when its parent changes. Unit, type and range
errors identify the target and failing node. Both input forms produce the
same typed values for rasterization and ray tracing.

Paint modifies the opaque substrate in [one shared shader](../engine/renderer/materials/material-layers.slang).
The lower mask blends first and the upper mask blends over that result.
Linear red controls color, roughness, metallic and each normalized normal
blend. Vertex color modulates each layer once. Tint and roughness modifiers
apply last. Paint does not change coverage, emission, coat or medium boundaries.

Surface uses the metallic/roughness or specular/glossiness workflow, with
optional layers and optical interfaces. Hair replaces surface scattering on lit
triangles. It shares coverage, emission, shading normals and IOR with Surface.
The [fiber evaluator](../engine/renderer/materials/fiber.slang) uses the mesh
tangent as the strand axis and the radial normal to locate a hit across the
fiber. Raster and path tracing evaluate the same direct response. Path tracing
samples reflection, transmission, internal reflection and a higher-order tail.
Interactive environment lighting approximates each lobe with one lookup.

PBRT v4 hair stores linear RGB absorption per strand radius. Explicit
`sigma_a` takes precedence over reflectance (or `color`), then melanin
concentrations. Import converts these inputs once using the
[PBRT hair model](https://pbr-book.org/4ed/Reflection_Models/Scattering_from_Hair).
Spatially varying fiber parameters, measured, mixed and subsurface BSDFs
remain unsupported. PBRT imports use native RGB transport and sampling.

PBRT `uniformgrid` media accept a scalar, non-emissive field with 1–64 cells
per axis. Materials reference the grid in project Bulk and store the boundary's
local-to-grid transform. The path tracer integrates piecewise-constant density
over world-space segment lengths, including direct light connections. Density
scales absorption and scattering together. Sampling a free flight in optical
distance and locating its crossing cell preserves the authored phase function.
The camera must start outside a grid. This approximation can reveal cell edges.

**Spectral absorption** retains measured PBRT `sigma_a` for non-scattering
boundary media. With the setting enabled, the path tracer evaluates Beer
attenuation at 471 wavelengths from 360 to 830 nm before integrating each
segment under D65. It clamps transmission to the RGB gamut. This changes
the order of operations compared with applying Beer to three integrated
coefficients. The surrounding transport stays RGB. Intervening boundaries
split the integral, so multiple colored filters can differ from a full
spectral path. Editing absorption or adding scattering selects RGB for that
side. The sample array takes 1,884 bytes of Bulk and each uploaded curve
uses 7,536 bytes including its three color weights per wavelength.

PBRT cylindrical curves become open indexed triangle tubes. Quadratic and
cubic Bézier and uniform B-spline spans subdivide adaptively to at most 32
segments each. Rings have four sides for widths up to a tenth of the sampled
strand length and eight otherwise. U runs root to tip and V wraps around
the tube. Imported hair is single-sided because the BSDF already accounts
for travel inside the strand. Flat and ribbon curves require baked geometry.

Consecutive curves with the same state share a mesh of up to 2,048 strands
and 1,048,576 vertices. Emission or shape alpha keeps shapes separate.
Each batch has a source key based on the relative file, include occurrence,
first directive line and ordinal on that line. Reimport treats these as
positional matches when the source changes. The native mesh preserves
tessellated geometry. Keep the PBRT file to retain the original control points.
Curve batches share the geometry staging path used by other mesh importers.
Each decoded primitive has a 1 GiB limit for each vertex and index stream.
After the first 4 MiB of inline geometry, completed streams share mapped
temporary blocks of at least 8 MiB. Imported assets retain these blocks until
their last owner releases them. Editable copies use ordinary memory. Large
mesh products encode sequentially into a temporary file for chunked catalog
publication under the existing transaction. Working set, one primitive being
built, scene metadata and animation data can still grow with scene complexity.

### What is shared

The [authoring session](../engine/project/project_authoring_session.h) owns drafts,
saved baselines and transaction history on the authoring thread. A
[document key](../engine/project/document_key.h) pairs kind with persistent ID.
Use that key to locate a draft across tabs, renames and window changes.
Catalog snapshots share ordered pages of 64 records, lookup indices and
shards of the reverse dependency index. Editing a payload copies its page
and only the affected dependency shards. Transactions compare changed
pages and validate edited records and affected dependents. Opening a
catalog validates all usable records and import sources. The editor keeps
manifests with missing dependencies in the store for diagnostics and conflict
checks. Their transitive dependents stay out of the live catalog until a
refresh finds the missing files again. The browser shares directory listings
between navigation, search and tiles. Only explicit draft destinations can
supply paths absent from those listings.

The draft catalog includes newly created and imported Scenes before the
first save. Open views share the catalog payload, including through first
publication. The editor keeps its selection by entity ID. Undo, Redo and
branching preserve the allocator high-water mark, so a deleted member's
dormant overrides cannot attach to a new entity.

| Lifetime | State |
| --- | --- |
| Project session | Drafts, baselines, undo and redo across documents |
| Play session | One disposable ECS World, input state, camera and simulation time |
| Open Scene document | Selected entities and the Editor World's preview clocks |
| Document view | Camera, local visibility, tool state, debug output and any isolated Simulate or Play session |
| Render view | Image targets and temporal history |
| Native window | Host surface, input routing and presentation |

Two Edit views of one Scene share edits, Undo, entity selection and preview time.
The [Editor World](../editor/editor_world.cpp) advances once per editor update.
Each [viewport](../editor/scene_viewport.cpp) tracks the last pose, sky and
particle revisions it consumed. It can catch up after being minimized or
waiting for a render submission. Local hides apply after pose evaluation.
Pausing previews leaves camera movement and progressive rendering available.
The viewport tool menu opens **Scene previews** to pause sky and wind or
particles, freeze all previews or reset them. Animation Player Details
provides clip playback, scrubbing and **Authored pose**. Edit Source
evaluates its projection without placement overrides.
Preview state stays out of project history. **Simulate** captures the view's
visibility and runs the same animation and physics as Play with no player
or gameplay controls. It keeps editor navigation and inspection available.
The Outliner and Inspector show the simulation's own selection and read-only
state. Sibling Edit views still edit the working Scene.
Stopping either mode restores the editing camera and returns to the latest
Scene draft, including edits made in another viewport.
Docking moves the view to another host and preserves its state. Closing the
last tab releases the view while the session retains its draft. Save All
includes closed documents. Project replacement and exit protect unsaved work.
The editor holds unapplied preferences and cache changes across tab closure
and project switches. Only Apply publishes those changes.

[TajsUI](../engine/ui/) supplies widgets, layout, interaction and drawing.
The workspace gives controls their editor meaning. A reusable control should
work in the Gallery without a project, a viewport or a command dispatcher
specific to the editor.

### Import ownership and persistence

[Import](../editor/asset_import.cpp) has three ownership boundaries.

1. The editor captures the project generation, request options and catalog
   snapshot. Up to four readers decode independent sources concurrently.
   They inspect immutable metadata only. The bound limits the number of
   decoded models held ahead of publication. A single large model can still
   consume substantial memory. Replacing the project retires outstanding reads.
2. A worker validates against an isolated snapshot. For a single model or
   image in a project, [review](../engine/assets/native_import.h) retains
   the decoded source, proposed native records and decisions. The editor
   adapts the rows to the TajsUI review browser. The CLI uses the same
   proposal. Changing a choice restages from the working baseline. Retry
   reads the files again. Acceptance checks the input files, reviewed
   records and borrowed dependencies before publication.
   Editing and rendering continue on the live session. At a frame
   boundary the owner checks the target revisions, then publishes in selection
   order with one undo transaction per successful source. Unrelated edits can
   trigger bounded background revalidation using the decoded sources. Changes
   to the target or import settings require a retry.
3. Persistence runs on a frozen snapshot excluding placement edits to the
   target Scene. If a reviewed group touches an already dirty document,
   the editor defers the group save and leaves the accepted edits dirty. The project lock covers disk conflict checks, staging and
   publication. SQLite commits the references together. The owner advances
   the saved baseline without clearing later edits. Each Save and Save All
   freezes its own draft when requested. The editor processes requests in
   order, including commands issued before the import publishes. Each write
   uses the saved baseline left by its predecessor. For example, an Undo
   followed by Save All can need a write even if the draft appeared clean
   while an earlier save was in flight. The session rejects a stale request
   or receipt after a different commit or a project reopen.
   The editor rejects additional user requests at 16 waiting snapshots
   and reports that the author should retry. Save As and conflicting file operations wait for
   exclusive access. An error leaves committed drafts dirty. Cancellation
   cannot interrupt catalog publication.

The [Windows probe](../tools/validation/import_responsiveness.py) measures
message service separately from elapsed throughput, checks persisted identities
on reopen and records read, apply, commit, save, handoff and refresh spans.
The wheel probe and sampled disabled time distinguish handler responsiveness
from command availability. Neither measures the time to the next visible frame.
Allowing concurrent edits during writes would require independent graph
snapshots and revision checks for the entire write set before durable publication.
Sharing a second mutable session or replaying an old catalog over newer edits
would lose the single history and conflict boundary.

### Interactive frame ownership

The HWND thread pumps input, applies authoring transactions, extracts the
visible Scene and builds UI draw lists and overlays. A [frame worker](../engine/core/frame_worker.h)
accepts one batch at a time, with at most one frame per visible host and one
converged export step. Its render thread serializes the shared device's
command list, including viewport publication, resize, composition and Present.
Native DXGI surfaces use a nonblocking latency-event check when available.
The FSR proxy paces through Present because its optional waitable-object
tracker can keep a CPU busy per window even with frame generation disabled.
The UI continues processing edits and camera input during recording. New
edits replace the pending publication for that view. No frame queue grows
behind a slow GPU. Worker completion, frame-slot fences, window messages
and presentation deadlines wake the scheduler. A stable view can submit
into a free slot while older frames execute. Resizing or replacing shared
view resources waits for their last use.

A fresh scene can reuse an immutable UI draw list until the workspace
repaints. Diagnostics updates join the next eligible viewport presentation
when rendering is continuous. A settled view can still present UI changes
over its last image. Composition and Present share the submission path.

The [editor](../editor/editor.cpp) keeps the authoring session, history and
native windows alive across graphics device removal. It drains the recording
worker, discards pending GPU captures and replaces the device, surfaces and
view resources. It allows one automatic attempt per 30 seconds and checks a
10-second deadline between recovery steps. A blocking driver call can exceed
that deadline. After failed recovery a native dialog offers Save All and
restart. A failed save keeps the session open for retry. This route covers
committed document edits. It cannot recover unfinished imports or uncommitted
input. Scripted runs propagate device loss to the caller.

If a [material replacement](../engine/renderer/materials/material_textures.cpp)
runs out of required texture or upload memory, the Scene viewport reports
the failed allocation stage and retains the prior image when available.
Retry uses the pending World unless a newer publication supersedes it.
Camera movement alone does not retry the rejected allocation.

An interactive [asset preview](../editor/asset_document_preview.cpp) keeps
the last submitted image while a replacement loads. The workspace marks it
as updating or reports the replacement error. A prepared World alone cannot
advance the displayed revision. Discarding a recording leaves the previous
frame identity in place and requests a retry for the current edit.

The worker receives owned draw commands, thumbnail IDs, camera, selection,
overlay and immutable Scene data. A replacement render view has its own
feedback and history. The UI collects results between batches and matches
completed frames by view and renderer identity. Even an image reused for a
UI redraw stays alive through its submission fence. Close hides a detached
window immediately and retires it after recording and GPU use. Canceling an
export removes the only UI handle allowed to publish its readback.

Asset document preparation, diagnostics collection and resource retirement
still run between batches. An explicit synchronous snapshot, project teardown
or transfer to Play can drain the worker. [Window shutdown](../engine/platform/window_worker.h)
services synchronous window messages while draining because DXGI may send
them during resize or Present. Driver and pipeline calls already in progress
can still delay shutdown.

### How edits become durable

1. The active document in the invoking window supplies the target for Save,
   Undo and Redo. Edit Source in Context targets the linked source. An inline
   animation key edit belongs to the animation asset and can also be undone
   through the Scene Inspector that initiated it.
2. The session records one transaction per action. Any participant can request
   the whole transaction. The session checks for overlapping writes and
   validates dependencies before skipping intervening actions. The project
   menu previews affected documents and offers separate **Undo Project Action**
   and **Redo Project Action** commands, including when all tabs are closed.
   **Project history…** opens searchable Undo and Redo lists for the whole
   project or the active edit target. Each entry shows all affected
   documents and any path change. Older entries can be inspected. Only the
   next eligible action in that scope can run. Reviewed commands recheck
   the project, target and action after flushing pending edits across windows.
3. Targeted save starts with saved records, overlays the requested edits and
   includes required new dependencies. A linked source with a saved version
   retains its saved content. An override, attachment or binding that needs
   an unsaved member requires an explicit source save or a joint save. Allocator
   reservations can advance independently of source content. The project
   checks the prospective dependency closure, including affected saved
   Scenes, before publishing. Dependent views refresh without becoming dirty.
   Startup selection belongs to Project Settings. Choosing a replacement or
   clearing startup while deleting a Scene records one project action. Saving
   Project Settings publishes the selection and linked deletion together.
   Undo after that save can restore the deleted Scene in the next settings
   save. Save All publishes the session's dirty set.
4. Renaming or moving a Scene, folder or source file publishes the change
   immediately and adds one reversible history entry. Undo and Redo move
   the saved and working paths together, preserving independent content
   edits and their saved baselines. Moves check for conflicts before
   publication, including replacement files and changes in the affected
   documents. Queued and active saves must finish before changing project
   paths. When a draft has already moved with a folder, a first Save As at
   another location records that move separately. Saving at its current
   path keeps the earlier action and its original paths intact.
5. The first project save publishes the existing session. Reopening the files
   as a fresh session here would discard undo history and break view identity.

External changes need a separate decision. A clean session can reload the saved
snapshot. A dirty session reports a conflict and retains its drafts. See the
[authoring tests](../tests/native/scene/project_authoring_session.cpp) for
failure cases, first-save history and scoped edits.

## From authored data to a live World

### Identity and placement

[TajsECS](../engine/ecs/) stores entities and typed components. An ECS handle
belongs to one live world. Copying that world creates a new identity. Persist
authored IDs and resolve them in the destination world instead of carrying
handles across the boundary.

[Deferred commands](../engine/ecs/commands.h) run after structural borrows
end. Playback copies the World and commands, runs the batch in order on
the private copy and swaps storage on success. Existing handles keep their
World identity and generation unless destroyed. A rejected batch retains
the queue and leaves the original World and change cursors intact.
Callbacks must confine writes to the supplied draft. External side effects
cannot be reversed. Creating entities inside a batch requires a future
batch-local identity mechanism. Copy cost scales with the whole World.

The [entity graph](../engine/entity_graph/) owns parent relationships and local
transforms. Evaluation resolves parents before children. When preserving world
placement during reparenting, validate the proposed hierarchy and local
transform before committing either.

Each link is an authored placement entity with its own local transform,
a source Scene UUID and sparse property overrides. This works for empty,
single-root and multi-root Scenes. The
[linked-instance resolver](../engine/scene/scene_instances.h) expands all
nested roots under their placements in the destination ECS World. Source
selectors and navigation settings remain local to the source. The root
Scene can explicitly select an inherited component. All other nested
components participate in the World without changing its active selections.

A member is identified by its containing placement and ordered path of
source Scene UUIDs and authored entity IDs. The resolver derives runtime
IDs from these values, so unchanged paths retain their IDs across reloads
and unrelated edits. It rejects cycles, missing sources and identity
collisions. Editing a member writes sparse overrides to the containing
Scene. Removing an inherited component suppresses it on that placement.
**Review overrides** can restore the component from the current source
without clearing edits to other properties. **Edit Source in Context**
excludes that placement's overrides and outgoing member bindings.
For a nested member the in-context action names the enclosing source
Scene that receives the edit. **Edit Source** opens the member's own Scene.

The containing Scene's optional graph `bindings` list addresses both ends
of each connection. A local child attached to an inherited parent belongs
to the placement in the authored hierarchy. The resolver applies its exact
parent and typed connections, such as Data Layer membership, after expanding
all placements. Missing members leave their edits dormant. Local children
stay under the placement and unresolved layer assignments appear unassigned.
The same returning identity reactivates the edit. **Repair missing edits**
on the placement lets the author remap or discard it.

**Detach** keeps the placement ID and allocates local IDs for inherited
members. The project session follows incoming Scene dependencies and stages
affected overrides, bindings and active selectors in the same transaction.
Unverifiable remaps block the edit. Resolve missing edits in nested sources
before detaching. Save the affected Scenes together if separating them
would strand a reference or a component override. An evaluated World cannot be
saved as a draft. See the [linked Scene tests](../tests/native/scene/composition_instances.cpp).

The editor camera belongs to a document view. On close or project change the
editor saves its free camera position and orientation locally by project and
scene ID. The main view wins over detached duplicates. Scripted sessions skip
this state. Preview evaluates a selected
camera entity without writing through to the editor camera or changing capture
selection. Capture can request an entity explicitly with `--capture-camera`.
Otherwise an authored camera designation wins, followed by the camera with the
lowest local persistent entity ID. New cameras inherit project clipping settings
unless overridden. Previously authored clip distances remain explicit.

### Environment and atmospheric lighting

The global Environment owns its sky source and celestial state. A procedural
sky is a local or shared recipe. An HDRI supplies image data. Solid color,
disabled sky and ordinary HDRIs produce no celestial lights. An independent
directional light always contributes its own illumination. A new default
Scene includes one such light.

The Editor World advances a playing clock once per update across its views. Play advances the
clock at fixed simulation steps. With the clock disabled a procedural sky
uses the default noon state. [Scene extraction](../engine/scene/render_world.cpp)
evaluates both bodies once, rotates their directions with the Environment,
and inserts at most one directional per body with positive direct illuminance.
The stronger one takes the primary shadow cascades. The remaining directionals
use the local shadow budget. Sky strength scales background and indirect
radiance. Sun and moon illuminance control the direct sources. Moving the
Environment icon leaves the sky and fog in place. Transform edits still
affect spatial components and descendants.

Each renderer owns [GPU atmosphere tables](../engine/renderer/frame/gpu_atmosphere.cpp).
The frame plan publishes one radiance atlas before its first consumer.

- Medium changes rebuild transmittance and optional multiple scattering.
  The live sky integrates the spherical atmosphere with cloud cover, altitude,
  wind drift and night exposure. The camera adds discs and stars separately
  so secondary rays and probes cannot sample a second solar disc. A thin
  spherical cloud layer attenuates these details via the sky texture's alpha
  channel and contributes to indirect lighting. There is no spatial cloud
  shadow map for direct light on the ground.
- The upper 512 × 256 texels store scene-linear sky radiance. Four 128 × 64
  tiles below it store three GGX lobes and cosine-weighted diffuse lighting.
  The texture shares the HDRI binding.
- During continuous interactive playback the filter may lag by three rendered
  updates. A change of recipe, a clock jump, a stationary frame, synchronous
  drawing and path transport require matched results. Unchanged products
  persist across frames. Canceling a recording invalidates speculative work.
  The double-precision [reference integrator](../tests/native/assets/sky_reference.cpp)
  is test-only. Recipe width and height apply only to that reference.
- Finite camera segments use aerial perspective and a separate height fog
  column. A sky miss already includes atmospheric extinction. Fog still
  applies up to its authored distance. Its approximate source is the upward
  diffuse environment response. For the built-in gradient this is the
  cosine-weighted upper-sky average. [Fog checks](../tests/native/renderer/atmosphere_view.cpp)
  isolate transmittance by differencing white and black unlit targets.

### Registering an authored component

Identity, name, local transform and parent are mandatory. Linked Scene placement
is a structural relationship managed by the resolver. Other authored components
use the typed [Scene registration](../engine/entity_graph/entity_graph.h).
A detached record captures registered values for an edit. The live values stay
in TajsECS pools. Unregistered pools are runtime state and have no authoring,
duplication or persistence contract.

1. Define an equality-comparable value type. Add one row to `TAJS_SCENE_COMPONENTS`
   with a stable wire name, command key, label and editor policy. Use `Standard`
   for ordinary Inspector and Add Component operations. Keep wire names stable
   across UI renames.
2. Describe scalar, asset and entity fields in `ComponentFields<T>`. The
   [native codec](../engine/entity_graph/native_graph.cpp) reads and writes
   these fields and indexes dependencies. Use typed codec overloads for
   structured payloads such as material slots. Loading rejects unknown
   component types and fields. Sparse overrides for an absent source component
   remain stored until that component returns.
3. Define `validate_value` for the type in
   [entity_graph.cpp](../engine/entity_graph/entity_graph.cpp). The graph checks
   nonzero entity references and the project checks asset existence. Add domain
   checks for asset kinds or cross-component constraints where required.
   Exercise the contract through editor commands, duplication and save/reopen.
   The native tests use a test-only link type that stays out of Inspector menus.

Duplication remaps references inside the copied subtree and retains targets
outside it. Source-authored references resolve independently in each
placement. A containing Scene can bind a registered entity field to a local
entity or a member of another placement, including nested members.
Record replacement prepares pool capacity before publishing and advances
revisions only for changed values or membership.

### Component responsibilities

Group fields with a shared lifetime and consumers. Give a capability its own
component when entities need to compose it independently or systems need a
separate update boundary. Keep asset payloads in Assets or Scene Bulk, Scene
selectors and navigation settings on the document, and view state in the editor.

| Authored data | Consumers and invariants |
| --- | --- |
| Mesh reference and material-slot overrides | Asset resolution and render extraction bind overrides to slots of the referenced geometry. |
| Terrain surface | Terrain shares placement settings with meshes and owns either a shared asset reference or local heightfield data. A placement has one geometry source. |
| Hierarchical and local visibility | `VisibilityComponent` hides the entity and its descendants from visual extraction. Geometry visibility and shadow flags affect the placement's rendering, including its foliage. Camera selection and collision have independent rules. |
| Collision | Physics and navigation use an explicit `ColliderComponent` when present. Otherwise they use the geometry's collision flag and the asset's shared collision policy. |
| Terrain region and anchor | A region coordinate identifies a heightfield placement in its grid. Cell membership follows hierarchy. An anchored mesh prop uses its terrain parent and stored reference height to adjust its evaluated pose. |

Keep the common mesh and terrain placement settings together while they share
the same authoring lifetime. Collision gets an independent component for
explicit shapes, whereas the geometry flag controls only implicit collision.
Region and anchor fields belong to terrain authoring and residency. Move
them into independent components if those capabilities acquire consumers
that operate on entities without geometry.

### Terrain and residency

A new Terrain component owns its heightfield and paint data in the Scene. The
Scene manifest stores terrain settings and content-addressed references to
authored samples in project Bulk. The engine rebuilds render chunks, the LOD
hierarchy and fine collision geometry from those samples. Save Terrain as Asset
copies one placement's surface into a reusable Terrain asset. Placing that asset
keeps a shared reference. Starting a new region grid from a shared placement
makes that placement local so stitched edges and halos cannot change other
placements. A viewport brush stroke also makes changed shared placements local.
The Details editor can change a reusable Terrain asset for every placement
that references it. Existing generated terrain assets and their placements
retain their IDs and continue to load with their original data.

A terrain placement identifies a cell even when its grid coordinates change.
Props anchored to terrain follow the change in surface height during evaluation.
Applying that delta to a temporary graph keeps repeated evaluation from
accumulating the offset in the authored transform.

A **Data Layer** is a named entity whose active state is saved in the Scene.
Assign an entity to one layer in Details. The reference uses the layer entity's
persistent ID and remaps within each linked Scene placement. An inactive layer
omits its members and their descendants from rendered geometry, lighting,
collision and navigation when these products are built. Camera selection and
the authored hierarchy remain available. Clear memberships before removing the
layer. A viewport's eye control remains local to that view.

[World cell selection](../engine/scene/world_cells.h) admits complete active
regions nearest the focus in XZ, breaking ties by persistent ID. Local lights
and geometry follow their terrain parent. Directional lighting stays global.
Cell eviction leaves the source graph and cross-cell references intact.
The render snapshot lists only active members missing from full residency
in `excluded_cells`. Inactive layer members still fail the participation
filter. Changes to this list advance the render journal and invalidate shadow
and probe readers conservatively, even when every resident row stayed put.
The default 32 MiB budget counts vertex and index bytes of full terrain meshes
plus shared prop and foliage meshes once per backing mesh across admitted cells.
An edit that leaves an active region too large to load on its own is rejected.
Existing projects remain openable so their placement or geometry can be corrected.
With **Distant terrain proxies** enabled, the editor and Play session can spend
remaining bytes on coarse regions in composable views. Each visual proxy combines
one region's coarsest seam-preserving chunks and retains the terrain entity ID.
Its props, lights and collision stay unloaded. Path reference skips proxies.
The renderer can select lower detail and reuse live buffers across views.
The source catalog and immutable section list remain in memory. This budget
does not cover textures, physics allocations, renderer caches or total GPU memory.

### Play and simulation

**Play Scene** replaces the active viewport's image with a fresh Play World.
The editor passes the authored root, draft catalog and draft project settings
to an engine [PlaySession](../engine/runtime/play_session.h). The viewport's
local hides, camera preview, source-edit projection and overlays stay in Edit.
The [Play Outliner and Inspector](../editor/workspace_play.cpp) use their own
selection and show read-only data from this World. Other document views stay
editable. Play retains its opening asset revision. Reimport
can publish a new image under the same ID while a preview, render snapshot
or Play session still holds the old image. Each reader releases its own
reference. Clearing derived data leaves the project's source bulk intact.

[PlayRuntime](../application/play_runtime.cpp) owns a simulation worker for each
run. Embedded Play uses the existing editor recording worker. The window owner
forwards ordered input batches, coalescing adjacent pointer motion and
resetting held controls on overflow at 512 events. The simulation owner
applies HUD commands and checkpoints and advances fixed ticks. A
[Play publication](../engine/runtime/play_session.h) pairs the ECS World
epoch, observation sequence and completed tick with the Scene and camera
revisions. Camera-only changes share the last immutable Scene extraction.
The audio preview reads the published listener and occluders. The
[render view](../application/play_view.h) takes the latest compatible
observation and can skip intermediate poses. Preparing pipelines leaves
its submission cursor unchanged. Restore waits for an admitted recording to
finish submission before activating the next epoch. It rejects older work
and clears surface history even when local revisions repeat.

`Play.Published` identifies the producing update. `Play.Submitted` links
that observation to a recorded frame and reports age in milliseconds when
the host submission call returns, including Present, and the number of
skipped observations. Frame retirement is reported separately.
A minimized window can still simulate. The UI schedules
updates, so an OS modal loop can interrupt dispatch. `Play.TimeClamped`
reports time excluded by the live host's 100 ms catch-up limit.

An active Scene Camera starts a free-flight player. **F8** detaches a free
observer at the player's pose. Arrows, Page Up/Down and right-drag move the
observer while WASD, Q/E and middle-drag continue to steer the player.
Switching back restores the current player view. With no active Camera,
ordinary editor Play starts with just an observer at the editing pose.
**Play Scene without a player** also works with an active Camera, starting
the observer there. Playerless runs create no gameplay controller, HUD or
checkpoint menu.
Observer motion requests visual cells only. Collision streaming stays with
the player. Requesting additional simulation around the observer is pending.

The shared [Play HUD](../application/play_hud.h) owns its TajsUI tree and
language selection. Opening it clears held movement and pointer input.
Lighting controls edit independent lights in the live World. The Environment owns celestial lighting.
The host composites the panel over the display image after rendering, so
metering and path accumulation never see the interface.

The [audio preview](../application/play_audio.cpp) follows the player while
observing. A playerless session listens at the observer. File drop imports a
bounded mono PCM16 buffer. The host
transforms the source into listener space. A section's opaque, shadow-casting
bounding box strictly between listener and source reduces gain to one quarter.
This coarse test can over-occlude openings. The stereo mixer uses equal-power
panning, a one-metre near field, inverse-distance gain beyond it and reduced
gain behind the listener.

The [XAudio2 output](../engine/audio/xaudio2_output.cpp) is created on demand
and owns two stereo buses, Effects and Ambience, with up to 16 active voices
in total. Each voice owns its decoded samples until the voice is destroyed.
Stops release the preview device. Windows supplies XAudio2 2.9 on the target
platform, so no additional runtime binary is distributed. Mixing runs on the
audio thread independently of frame presentation. End-to-end latency still
depends on the output device. See Microsoft's [version guide](https://learn.microsoft.com/en-us/windows/win32/xaudio2/xaudio2-versions)
and [audio graph](https://learn.microsoft.com/en-us/windows/win32/xaudio2/xaudio2-audio-graph).

The [development host](../application/player_main.cpp) checks the saved startup
Scene without editor services. It creates its own graphics device and uses the
same PlayRuntime in a [standalone window](../application/play_window.cpp).
Keep simulation and input semantics in the
engine so a game exported from the editor can use them too. Export will need to
package the game's content and runtime dependencies. The development host
currently requires a project path.

Scene instantiation gives the root and every linked placement one shared World
with a fresh identity. The session owns its animation and sky evaluation state.
Stopping destroys this World without an authoring transaction or a save.
[Isolation tests](../tests/native/runtime/play_session.cpp) check repeated starts,
linked edits, handle identity, history and file contents.

The [light replication experiment](../engine/runtime/light_replication.h)
uses in-process datagrams. The host pairs sessions on the same Scene revision
and supplies a fresh episode ID when authority changes. Each heartbeat carries
the full intensity of one light. Replicas discard stale or mismatched updates
and recover a lost change on the next delivered heartbeat. The experiment has
no network listener, authentication or general World replication.

[Runtime checkpoints](../engine/runtime/play_state.cpp) return JSON to the host,
which supplies the stable root Scene ID and owns storage. Restoring creates a
fresh session, resolves linked entity IDs and clip keys, then resumes camera
pose, collision walk mode, modified light intensities, animation transitions,
sky clock and particle time. Held inputs, partial ticks, runtime-created rigid
bodies, velocities, contacts, cloth motion and renderer caches are transient.
The [editor preview](../engine/runtime/play_preview.h) keeps one checkpoint
in memory alongside the original draft and catalog. The host drains HUD
requests between frames and replaces the session only after a successful
restore. Closing Play discards the slot. The development host borrows its
session and exposes no checkpoint controls.

[Play replay](../engine/runtime/play_replay.h) identifies an in-memory route
by root Scene, host-supplied source digest and generator seed. The engine
applies recorded controls and light edits in order before each one-based
fixed tick. It saves the checkpoint before an optional presentation callback.
A dropped or late capture changes presentation counts only. The first
divergence names a checkpoint field and tick. This comparison excludes
transient state and makes no cross-platform physics guarantee.

In Animation Player Details, **Make editable copy** duplicates an imported
animation set and rebinds the player in one transaction. Select a track and
click its timeline to preview a key. Time and value edits update the native
set for all its users. The panel supports translation, scale, quaternion
rotation and up to four morph weights. Cubic tangents remain intact.

With a gameplay controller, press **N** in Play to crossfade active multi-clip players over 250 ms.
Both clip clocks advance on fixed ticks. Local translation, scale and morph
weights blend linearly, rotations use spherical interpolation, and visibility,
camera, light and material tracks switch at the midpoint. Seeking or replacing
the source cancels the transition. [Two-bone retargeting](../engine/assets/animation_retarget.h)
creates detached rotation tracks for explicitly mapped rigid chains with aligned
parent frames. It preserves bone lengths and reports endpoint error at sample times.

For windblown snow, place a **Particle Emitter** above the scene. The preview
uses time zero. Prewarm fills the initial age range. During Play, the
[particle evaluator](../engine/scene/particles.cpp) derives each local
trajectory from a seed, spawn ordinal and fixed time. Velocity and gravity
are local to the emitter. Particles follow its transform and pass through
surfaces. They use a shared opaque octahedron in raster and ray views and
do not cast shadow-map or direct shadow-ray occlusion. An emitter keeps its
newest 256 particles. Visible emitters share 2,048 slots in document order.

With **GPU particles in Play**, raster Play can publish one isolated
opaque emitter as a compact immutable batch. A compute pass generates
transforms and bounds once for compatible views. Each camera matches its
own previous spawn ordinals. Light culling reads the same bounds when the
prototype casts shadows. No placement readback is needed. Mixed content,
ordered transparency, insufficient memory and exact ray consumers use
CPU placements. Scene authoring keeps CPU geometry for picking.

A **Cloth Panel** hangs from a pinned top seam. The editor shows its rest
pose. Play simulates the first eight eligible panels in document order as
9 × 9 Jolt soft bodies with gravity, signed wind acceleration normal to
the initial panel and contacts against static colliders. Each panel keeps
its own deformed vertices and previous positions for rendering. Stopping
discards the deformation. Panels do not collide with each other.
Animation can hide a panel or emitter without stopping its simulation.
Inactive layers and statically hidden ancestry do not consume panel slots.

[Input actions](../engine/input/actions.h) map platform events to held controls
per context. Focus loss, deactivation and rebinding clear held inputs. The
[free-flight controller](../engine/runtime/player_controls.h) starts from the
evaluated Scene camera and moves a transient view on fixed ticks. A drag delta
is consumed once, while held movement scales with simulation time. Camera changes
invalidate view history. Geometry, cell residency and lighting changes require
publishing a new render snapshot.

[LevelSimulation](../engine/runtime/level_simulation.h) runs on the calling thread.
Elapsed time feeds a fixed-step accumulator. PlayRuntime limits each elapsed
interval to 100 ms so a stall during window management cannot launch the camera
across the Scene.

- Each fixed step advances the sky clock, runs mutable systems in order and
  steps the optional physics world once.
  Excess time carries forward when the frame reaches its tick budget.
- Variable systems see the resulting World read-only once per frame. Presentation
  can observe completed ticks and remaining time without changing simulation state.
- A throwing system can leave partial writes. Discard a faulted simulation
  before restarting.

### Physics and navigation

[PhysicsWorld](../engine/physics/physics_world.h) uses Jolt so rigid bodies,
constraints, character sweeps and sensor events share the same collision
shapes and cell residency. `LevelSimulation::enable_physics` creates a world
from the resolved Scene. It uses metres, seconds and kilograms. Body and
character handles belong to that simulation and never modify authored data.
Recreate the simulation after editing its source collision geometry.

New imported meshes use box bounds. Set `mesh_import_collision` in the
project descriptor to `none`, `bounds`, `sphere`, `convex_hull`, `compound`,
`mesh_triangles` or `simplified_mesh` to change this default. The asset
inspector overrides the mode per mesh. **Show collision** draws the cooked
surface, sampling up to 1,600 triangles. **Regenerate** requests a fresh
cook. Reimport replaces geometry while retaining the selected mode and
padding. Flat box axes have a minimum thickness of 2 mm.

[Collision cooking](../engine/assets/collision.cpp) belongs to the asset
revision. Creation and replacement submit work to the shared scheduler.
Bounds and spheres stay in memory. Other nonempty shapes use the enabled
derived data cache keyed by collision mode, source geometry and build compatibility.
The stored Jolt shape tree includes child shapes and materials. Material
assignment and UV edits can reuse it. Regeneration bypasses the disk hit.
A synchronous first consumer can claim
unstarted work, including after reopening a project. Previews only poll.
Terrain cooks on demand. An explicit mesh Collider can point to a separate
authored mesh and uses its full triangles regardless of its shared mode.
Explicit box and sphere components and the placement collision switch
remain instance controls.

Jolt builds local shapes and their acceleration structures. Static placements
reuse them through rigid transforms and supported scaling. Shear and unsupported
scale combinations use transformed surface triangles. Navigation rasterizes
the same geometry, with conservative obstacle boxes for bounds. The physics
world's `cast_segment` reports the closest resident hit with its entity or
runtime body. Render picking retains the visible topology. Dynamic mesh bodies
accept solid primitive and convex modes only.

Compound cooking groups welded islands and clips concave surfaces along
sampled face planes before fitting Jolt hulls. It is an approximation, limited
to 32 parts and 65,536 triangles after reduction. Open surfaces can produce
flat hulls. Simplified static meshes target a quarter of the input triangles
with meshoptimizer, locking borders and limiting relative error to 0.005.
The error bound takes precedence over the triangle target.

Each active parallel world owns its Jolt job graph. Cloth and rigid workloads
starting at 64 bodies use up to two helpers, rising to four at 384 bodies and
six at 1,024. Small rigid worlds run on the caller. Jolt resolves dependencies
and submits runnable work at simulation priority. The fixed tick ends at
Jolt's barrier. Sensor callbacks collect subshape changes under a lock for
deterministic ordering and pair aggregation after the barrier.
The Zen 3 build enables AVX2, F16C and the supporting
integer instructions. The baseline uses x64. Repeatability is evaluated
within a build. Cross-target floating-point identity is not guaranteed.

Explicit boxes retain orientation and axis scale. Spheres use their scaled
diameter. Shear and unequal sphere diameters fall back to enclosing world
boxes. Triangle colliders use transformed source geometry independently of
render detail and visibility.

**Play Scene with Collision Walk** explicitly creates a player and
starts a capsule at the Scene camera with an eye height of 1.62 m. WASD
moves horizontally while gravity and contacts control height. Both modes
use the right mouse button to look when driving the player camera.

Navigation settings author a world-space bake volume and explicit exclusion
volumes. The editor previews walkable samples from an immutable Scene snapshot.
An explicit Bake stores its samples in the Scene, with a source key for checking
whether the current settings and collision inputs match. Collision Walk uses a
transient physics character controller independently of the navigation bake.

The editor admits one [navigation job](../editor/navigation_job.h) at a time.
The editor resolves linked instances before handing an isolated document
and immutable asset catalog to the worker. The cache key includes the
expanded entity fields. Only the bake returns to the authored Scene,
preserving its links.
Only the owning editor thread publishes results, and only while view, project
generation and both input snapshots still match. Cancellation invalidates even
completed results. Teardown requests stop before waiting for the worker.

The [navigation mesh](../engine/scene/navigation_mesh.h) prototype merges
equal-height samples into convex rectangles and connects shared edges within
step height. A transient obstacle overlay accounts for radius and headroom.
After moving a blocker, rebuild this mesh from the same bake and replan the
[agent](../engine/runtime/navigation_agent.h). Routes cross portal midpoints
and favor fewer crossings. The follower is kinematic and independent of Jolt.

Pass `NavigationBackend::RecastPrototype` as the third `NavigationMesh`
argument to evaluate Recast and Detour with the same follower. The prototype
partitions filtered floor spans after carving into 32×32-cell tiles with
a one-cell border. Pass the previous mesh and optional world-space bounds
through `NavigationTileUpdate` as the fourth argument. Up to four lanes
build changed tiles. Matching tile inputs reuse immutable payloads across
snapshots. Each snapshot links its own Detour mesh. A tile window can select a resident subset. Floor sampling
still processes the full bounded grid. Recast constructs regions, contours
and convex polygons. Detour projects endpoints and finds a corridor and
straight path. Partial paths are rejected. The editor preview draws up to
4,800 Detour edges over floor samples.
The native rectangle inspector is empty in this mode.
Height quantization starts at 1 cm and grows with vertical extent. Straight
paths can interpolate across a step. Use the default native backend where
both exact step heights are required. No tile is persisted.

## From a Scene to an image

### Rendering technology boundaries

TajsRenderer produces images for editor views, Play in Editor, headless
runs and captures. Hosts supply a view request and consume the resulting
image. Changing the primary visibility method, lighting estimator or host
does not change who interprets the Scene.

| Owner | Contract |
| --- | --- |
| [Scene evaluation](#evaluation-and-planning) | Publish a consistent version of geometry, transforms, materials, lights, media and environment. Preserve source identity through batching, residency changes and acceleration builds. |
| [Frame planner](#frame-planning) | Resolve project intent, view overrides, capabilities and resource denials. Assign each contribution once and declare the producers and consumers of each product. |
| [Geometry](#geometry) and [ray queries](#software-ray-geometry) | Supply coverage, ordered intersections and visibility queries. Camera culling cannot remove off-screen casters or contributors. Missing geometry is distinct from a confirmed miss. |
| [Surface and light evaluation](#lighting-contributions) | Interpret authored materials, coverage, emission and radiometric units once. All estimators consume the same scattering and incident-light conventions. |
| Direct visibility | Supply transmittance for a light sample. Unshadowed illumination uses unit visibility. A shadow result never supplies a second lighting term. |
| Transport | Evaluate the enabled terms. Coordinate overlapping estimates by explicit coverage, replacement or sampling weights. Preserve valid black samples. |
| [View and device resources](#view-and-device-lifetime) | Share immutable uploads and pipelines. Keep targets and histories private to a view. Validate reuse against the consuming inputs and retire storage after the last GPU use. |
| Reconstruction and presentation | Consume compatible guides and resolved radiance. Keep exposure, overlays and generated frames out of physical accumulation and rendered-frame counts. |

A logical product can stay in registers, cross a pass boundary or come from
a [valid cache entry](#cache-ownership). Fusion and batching must preserve
identity, coverage and ordering. Qualify changes with completed GPU intervals,
work counters and scene-linear comparisons. The [frame ownership table](#frame-ownership)
describes the handoffs independent of pass count.

### Supported rendering combinations

Read the effective plan for the current Scene. A method retained in project
settings can be inactive. A diagnostic output may request work that Final
does not need.

| View | Primary visibility | Lighting and visibility | Reconstruction |
| --- | --- | --- | --- |
| Final with composable lighting | Hardware rasterization with triangle visibility IDs or software camera rays | Independent direct lobes, shadow method, diffuse and specular estimators, residual ambient visibility and ordered layers | Native, temporal AA, or FSR upscaling for eligible perspective views |
| Final with interactive path transport | Raster first hit or software camera rays | The path integrator honors contribution switches and owns direct sampling, visibility and continuation. Composable map, AO and indirect estimators are inactive. | Native progressive accumulation with optional path denoising. No temporal upscaling or frame generation. |
| Path Reference override | Independent software camera rays for triangles, subject to the geometry rules below | Complete contribution set, exhaustive analytic lights and fixed work. Bypasses interactive caches, sampling shortcuts and work limits. | Native raw progressive output. Capture linear radiance before display exposure. |
| Material, visibility and indirect diagnostics | Determined by the requested product | Only declared dependencies run. A raw hit view requires a tracer. An unavailable diagnostic cannot substitute a lit image. | Native diagnostic output |

**Geometry limits.** Software queries omit points and lines. Raster coverage
handles these primitives. Path views containing them require a raster first
hit. Path transport through active medium interfaces requires software
camera rays to preserve ordered crossings. A path view needing both is unavailable. Composable
lighting approximates optical boundaries as slabs and does not integrate
authored volume media. If the ray scene is unavailable, composable camera
rays can fall back to rasterization. A missing required path query cannot.

**Composable methods.** Hard, filtered and contact-hardening maps or software
shadow rays estimate direct visibility. A missing ray scene selects hard maps. Diffuse selects environment, probes or screen space.
Specular selects environment, screen space or software rays. Each lobe has
one estimator. The enabled environment supplies its residual and serves as
the fallback if the selected estimator is unavailable. Disabling a lobe
removes its fallback too. Screen or ray AO is
eligible only for environment diffuse. [Contribution accounting](#lighting-contributions)
defines the material and visibility limits of each method.

**Presentation limits.** Frame generation requires an eligible perspective
Final view, presentation support and valid inputs. Native rendering can
supply those inputs without upscaling. Orthographic Final can use temporal
AA. Confirm display cadence separately from submitted frames.

**Controls and experiments.** Native raster coverage for lines, points,
ordered layers, maps and overlays
remains independent. The full-precision split resolve, receiver lists,
secondary shading reuse, reduced detail
normals and proposal reprojection are measurement variants. They do not
establish a production scheduling policy. Project-selectable direct sampling
methods have their own eligibility rules. The CPU caustic export is a
separate diagnostic. Partial path ownership alongside composable estimators
and automatic selection between split and fused shading remain deferred.
Legacy additive reflection composition would count the covered environment
twice and is excluded.

Use the [regression fixtures](DEVELOPMENT.md#capture-and-compare)
to check analytic expectations independently of reference agreement. Use the
[benchmark procedure](DEVELOPMENT.md#rdna1-direct-lighting-qualification)
to qualify cost on a particular device and workload.

### Evaluation and planning

[Scene evaluation](../engine/scene/render_world.h) extracts transforms, geometry,
materials, lights and environment data into a render snapshot. The transform
system reads hierarchy and local transforms, sharing an immutable matrix
snapshot until those inputs, structure or document order change. Animation
reads player and node components and source assets. It owns playback and
deformation caches, writing animated values into the evaluated graph before
extraction. The renderer consumes a completed snapshot with retained payloads
and owns its GPU buffers, BVHs and streamed representation of dense foliage.

Use typed queries for matching components and preserve explicit document order
for hierarchy, stable render publication and cell traversal. Publish complete
snapshots after evaluation so each consumer sees a consistent stage.

Each renderer owns a bounded [change history](../engine/scene/world_changes.h)
for its evaluated World, including view-specific residency and LOD. Successful
publication compares ordered sections with the previous snapshot. It records
both sides of a changed row, including a removed or replaced occupant.
Material changes include descriptor and binding replacements even when a
second view already uploaded the texture. A spatial no-op consumes no entry.

Local shadow pages use caster footprints immediately. Diffuse probes read
from their own cursor before scheduling their next update. A cursor names
the World, its generation and a revision. It owns no resources. After eight
revisions, more than 64 accumulated footprints, invalid bounds or a generation
mismatch, a reader that cannot reconstruct coverage refreshes fully. Changed
lighting, materials, environment or unbounded shadow reach also invalidate
the entire probe cache. Full snapshot extraction remains authoritative.

### Geometry

The material's **Displacement steps** defaults to zero for ordinary bump
shading. At 1–6 steps each static triangle splits into four per step.
The renderer samples **Height map** at the transformed UV and applies
**Bump height** in world metres. By default it multiplies the full signed
sample by that scale. Enable **Recessed displacement** to match the
height comparison's convention without translating the mesh. This
clamps the filtered sample to [0,1] and puts white at the original
surface and black one full height below it. Negative scale exchanges
black and white. It uses the decoded source at subdivision vertices,
so resident filtering and a coarse mesh can still disagree.

The renderer rebuilds bounds and shading frames
before selecting detail, so camera, shadow and reference rays see the same
displacement. Coincident vertices within a section move together. Separate
sections can still open seams. Unsupported meshes and requests exceeding
262,144 triangles per section or 64 MiB of displaced geometry per view
retain bump shading. Collision and authoring geometry remain unchanged.

A positive **Static mesh LOD error** enables [per-instance selection](../engine/renderer/geometry/mesh_lod.cpp)
for static triangle sections of at least 256 triangles. The renderer caches
up to four simplified levels per source. Simplification locks borders and
attribute seams and reuses original vertices. The display-pixel estimate
accounts for placement, projection and depth variation. It is an error
metric, not a guaranteed distance bound. Coarsening uses hysteresis.
Whole-mesh selection retains full detail at near-plane crossings.
TajsGeometry resolves every view through [GeometryDemand](../engine/renderer/geometry/geometry_demand.h).
The ordinary default is exact indexed geometry. A single unchanged source is
implicit, avoiding a per-placement choice table. CPU whole-mesh and fixed-page
comparisons, indexed clusters and the virtualized provider obey the same
reader rules. With projected camera LOD, active shadow and ray readers
normally request the exact source. The [world-space path setting](#world-space-path-lod)
and matched-cut control have different requirements. A level-zero cluster
reorder with complete face correspondence can serve all three readers
in one row. A scene with no eligible static detail and no pending page
cooks reuses its mesh selection across camera poses. Terrain selection
and GPU visibility still evaluate the current view.

Every selected section retains its evaluated surface key (entity, foliage
owner, primitive and source page) and its source mesh, including sections
that draw unchanged. Publication validates the entire selection before
expanding any section. Terrain owns its selected level within the source
chunk. Physical page and caster rows never replace that source identity.
Within a renderer publication history, [geometry records](../engine/renderer/geometry/geometry_records.h)
assign a placement handle to the entity and foliage owner, then a section
handle to each primitive of that placement. Regrouping and page replacement
preserve the handles. Removing and reinserting a section allocates a fresh
handle. Compare logical keys across views because numeric handles are local.
Camera, map caster and ray readers have independent membership in each
physical representation. A camera page can exclude both secondary readers
without changing authored shadow permission. Map membership requires that
permission, and ray instances retain it for shadow queries. The
frame plan determines which readers actually run or use cached products.
When a rigid source accompanies camera pages solely for software rays,
the source and acceleration data remain available without allocating
raster vertex or index streams. A camera or map placement of that mesh
requires streams for the shared source. Joining or leaving such a reader
revalidates the bindings even if the number of placements stays constant.

The renderer retains an ordered list of physical slots per source, including
the pinned caster and every camera page. A compatible animation layout
reuses this permutation and refreshes the mapped dynamic slots. Changes to
the cut, grouping eligibility, terrain levels or source layout revalidate the
mapping. One-to-one camera patches preserve it. Replacing a logical ID
refreshes identity and history. Static placements can retain their draw
batches when stream bindings, layout, transforms and bounds still match.

For interactive poses with a view-independent cut, unchanged exact dynamic
meshes and no outstanding admission work, the renderer recycles one expanded
CPU section buffer. It seeds static slots once and rewrites only the mapped
dynamic slots. Replacing the selection drops this buffer. A committed, unique
surface history keeps the last drawn transforms until frame completion.
Skipped publications and ambiguous identities use full history recovery.

The editor can reuse the pose publisher during a static mesh translation.
It stages the first sample, verifies a root leaf and its primitive mappings,
and updates the affected sections while their bounds stay inside the
published envelope. Changes involving dependent entities, ray views,
simulation or unsupported placement data require ordinary extraction.
Ending or cancelling the gesture invalidates the preview publication.

Animated scenes keep CPU-authored culling bounds in GPU-local storage.
When a rigid edit preserves an unclustered instance range, the renderer
recomputes the enclosing block and its spatial masks from the new pose.
It submits the changed leaves and their parent ranges with the instance
upload on the graphics queue, after prior readers. Draw commands and
unaffected blocks remain resident. Structural or clustered edits that
cannot preserve those addresses rebuild the culling publication.

An optional **Detail page budget** selects [indexed pages](../engine/renderer/geometry/mesh_pages.cpp)
for eligible sections of at least 1,024 triangles. Each group has a pinned
coarse level and can refine through intermediate levels with locked seams.
Instances share the most demanding visible request. Refinement is immediate.
Coarsening requires 15% headroom. The threshold is the configured LOD error
or one pixel. A budget miss can exceed that target. If a full set of coarse
pages cannot be admitted, draw the original mesh. Pinned ranges for one
source share a single immutable vertex and index allocation. Each draw
holds the allocation through its last use. Refinements have independent
allocations so eviction never requires copying the pinned ranges.

#### Page admission and recovery

The fixed camera path reserves up to 4,096 CPU page rows in publication
order. A source must fit every page times every placement before it can
spend refinement bytes. Recovered sources free their rows. If others were
excluded, the renderer reruns the same priority order with the remaining
budget and checks newly exposed misses for recovery. Each such pass removes
at least one recovered source from row competition. The reservation holds
through publication. A later allocation refusal keeps excluded meshes on
their original geometry until a new selection. GPU feedback has its own
capacity checks.

For both fixed pages and GPU detail, missing the current camera target
under the payload budget triggers a whole-source recovery check. A
speculative turn request alone cannot trigger recovery. Reuse drawable
vertex and index buffers already retained or required by an exact shadow
map caster in this publication. A ray-only source may lack these buffers.
New camera streams must fit after returning the source's planned pages,
with independent buffer alignment, a known memory budget and device growth
headroom. Each distinct source stream counts once. Other placements may
use the returned capacity. When recovery cannot fit, keep complete proxy
coverage and report unmet current-view requests separately from speculative
misses. Captures distinguish recovered placements and estimated stream growth
from page residency. A recovery changes draw layout and can require reassembly.

Exact indexed geometry remains the default. Meeting a projected camera
target with a reduced surface can still put a receiver behind its exact
caster, even with every requested page resident. For a simplified camera
page the geometry publication can identify a separate, exact, opaque ray
source by placement and primitive. It requires a unique source row with
the same transform. The history record carries this row index or a missing
value and costs four additional bytes per placement row. This link never
identifies a source triangle for a simplified face.

Views sharing RenderResources on the render thread resolve immutable pages
through a weak directory per canonical immutable source. Independently
loaded copies may share a page producer after exact comparison of vertex
and index streams, bounds and source metadata. Sample hashes only narrow
the candidates. Dynamic, skinned and morph inputs remain independent.
Each placement preserves its authored source for exact queries and inspection.
Group, level, layout, clustering
and partial coverage distinguish page bindings. Partial cuts also require
the same projection scale. Complete cuts can specialize thresholds per
view while sharing vertex and index ranges. A view charges its full cut
against its payload budget. Admission charges shared physical backing once.
Only queued uploads enter the directory. Draws retain their allocation
generation and reject stale bindings before applying a placement.
Dropping a view releases its leases without invalidating another view.

The device service may retain one retired, untiled refinement buffer up to
1 MiB as replacement backing. It remains charged to device memory and
carries no selectable detail. Reuse requires the same source and byte size,
an expired mesh owner, no open recording and completion of the direct
queue fence covering that owner’s last use. Once the owner expires, newer
unrelated submissions do not extend the retirement fence.
A missed check takes the ordinary admission path without waiting. The
service drops spare backing under pressure or on source expiration
during page selection. Disabling a single reader does not evict other readers. Path Reference never requests this backing.

#### Surface publication limits

Raster visibility stores a publication row and a triangle local to its
draw mesh. For cross-publication comparisons, `capture_source_hits()`
resolves the completed frame to the full entity and foliage owner IDs,
section primitive, evaluated input triangle and facing. A simplified
triangle without exact correspondence has the value `~0U`. A background
hit has entity zero. The same face mapping serves shadow segment queries.

**TajsGeometry GPU detail** is an opt-in indexed visibility-buffer path.
The project option enables clustered paging and uses the selected error
and page budget. It requires frustum culling and a compatible raster view.
An incompatible GPU request clears the camera simplification and paging
limits, so a CPU comparison cannot start as a side effect. No workload
selects GPU detail automatically. Capture reports record the provider and
reader requests under `geometry_demand`. Check actual routed sections,
feedback, page coverage and wins separately. The authority translates
the planner's active readers into a camera request with a projected error
target and separate exact source requests for mapped shadows and rays.
The device policies are MeshPages, Shadows and RayTracing respectively.
Only optional detail yields to priority or focus. Reusing the same source
for two readers adds no second charge for its backing. Shadow targets and
ray acceleration have separate physical costs.

For each evaluated placement TajsGeometry intersects these requests with
reader eligibility. A fixed-only placement spends no camera page budget.
An unchanged source can serve all three readers in one row. When the
camera uses a different representation, maps and rays share one source
row with independent membership. Only camera rows enter camera selection.
The fixed readers need neither a page table nor a hierarchy traversal.
A camera-only alternative carries no BLAS or emissive sampling weight.
Terrain supplies its own projected cut and the full-resolution chunk for
fixed readers. Only explicit same-cut tests set `match_camera_geometry`
to let all readers exercise the same camera approximation. Path Reference
always requests the evaluated source.

A capture batch reserves rays across its requested outputs and
selects map inputs per output. A change to active map demand invalidates
camera selection reuse even when the authored shadow method is unchanged.
After the final source reader leaves, camera pages may remain resident.
The renderer retires dropped source buffers behind submitted commands.
When the last ray reader leaves a view, publish an empty ray scene and
retire the view's exclusive atlas and instance tree. A later reader can
reuse mesh streams or a compatible atlas still held by another view.
Restoring a released instance tree requires a build.

[GeometryRecords](../engine/renderer/geometry/geometry_records.h) tracks
placements and sections across publications. One-to-one camera page
replacements and threshold edits preserve live ray placements and emitter
slots when the source stays pinned. Changes to row count or consumer roles
require a new publication. Failure restores the previous rows and tree nodes.

For each publication, GeometryRecords lists the surface rows that participate
in rays, preserving their relative order for tie breaking.
[TLAS leaves](../engine/renderer/transport/ray_acceleration.cpp) address
slots in that list. CPU queries and [GPU traversal](../engine/renderer/transport/ray-query.slang)
use the same mapping. A hit uses its ray slot for geometry and its surface
row for the shared instance material, advanced properties and emitter lookup.
Receiver projection links also address ray slots.

Moving camera-only rows past a ray participant replaces the four-byte
index per participant. The [ray publication](../engine/renderer/transport/ray_scene.cpp)
retires the old buffer with the other replaced resources. With the same
ray inputs and backing, the tree and ray instances survive. Reordering
ray participants can still change topology. The shared surface buffers
and per-row texture footprints follow the new publication. Visibility
readback requires a matching completed frame. Editor picking uses the
input World snapshot synchronously.
Source residency costs memory even when all camera pages are rejected.

Independent cuts can cause false self-shadowing when a coarse receiver
lies inside its exact caster. Matching logical identity alone does not
guarantee agreement at the surface. The opt-in geometry trace records
published streams, pose, per-command submissions and visibility winners.
The directional receiver diagnostic exposes the primary hard tap, including
world bias, projected depth, plane correction result and stored depth.
Geometry owns residency and the mapping from a
durable source and placement to physical streams. Consumers own their
projection, error tolerance and validity requirements. Camera rejection
cannot evict required caster or secondary geometry. Future TajsShadows
and TajsGI consumers should reuse the stream mapping and publish their
own demand and change footprints. A physical descriptor slot is never a
geometry identity or a cache key.

Instance and advanced material tables expose only live rows. Fresh buffers
reserve the unused tail of the final 64 KiB allocation block. Appending,
shrinking and regrowing within capacity updates changed rows and view lengths.
Shrinking below half the allocated block count releases excess capacity.
Structural changes can still reconstruct CPU row maps, draw batches and
culling tables. Generated particle tables use their own allocation policy.

An animation layout identifies a fixed static subsequence. Queued editor
poses share that baseline and own their dynamic rows. A new view or a
change in eligibility can reconstruct the complete request. Fully resident
cuts retain their row mapping across compatible motion. A change in scale
can alter shared error thresholds and requires another selection. Surface
history belongs to each fenced frame slot and includes changes accumulated
while that slot was idle.

A detail command limit can make a resident leaf unavailable for camera
selection. The parent replaces its entire sibling group. Descendants must
check every ancestor when a group is incomplete. This limits selectable
work and leaves physical page allocations intact.

After full-page admission, the remaining budget can fund compact
branches on multiple eligible local pages. Each branch retains the
sibling groups needed for coverage. Cross-page carriers keep their pinned backing.
This changes physical residency independently of the command limit.

Stable pose publication stages only dynamic destination rows. The renderer
exchanges them with the resident table on its owning thread and restores
the preceding rows if publication fails before commit.

Position morph targets and affine skinning can reuse bind vertices,
deltas, joint influences and topology on the GPU. Each output carries
current vertices and previous positions. A retained view keeps its pose
alive. A GPU reduction computes local bounds from the current vertices.
Eligible unclustered placements transform these bounds directly into
the culling buffer. Grouped parents, CPU scene queries and software ray
geometry still depend on CPU evaluation, as do normal or tangent deltas
and regenerated normal frames.

Ray publication keeps a rollback journal for changed instance rows and
refit nodes. A replacement tree preserves the previous storage until
commit. Abandoning a publication restores the preceding query state.

Large and animated sets reconstruct visibility from the same resident
buffers used for indexed drawing when their descriptors fit. Deformed
meshes also address previous positions, including GPU morph subranges.
The view owns a small stream table and fence-versioned raw descriptors.
Meshes in one pool share descriptors. Replacing a physical binding or
introducing a new receiver invalidates the table. Ordered layers use their
own vertex streams except where raster path transport includes them in
primary visibility. Small static sets without shared ray readers prefer a packed atlas and switch
to resident streams if local growth is denied. Descriptor-limited views
still need the atlas. If the required representation exceeds the 32-bit
address range or available local memory, the planner reports
`visibility_address_limit` or `visibility_budget` and marks dependent output
unavailable. Independent outputs such as shadow maps remain eligible.

Static triangle streams can store a single secondary UV and vertex color
when every vertex has bit-identical values for both. The indexed draw
broadcasts that record. The visibility atlas stores it after the vertex
prefixes and decodes it using the stream stride. Original vertex indices,
triangle order and previous positions are preserved. Deformation and
nonuniform attributes retain the complete vertex records.

Views sharing RenderResources can join the same pending GPU page cook
and reuse its immutable partitioned hierarchy. The directory holds weak
references. Each view retains its own demand and cut. Cold preparation
still partitions the complete source.

The CPU admits complete subtrees with pinned roots.
Outside the dense instance path, paged views keep sources below 1,024
triangles exact across raster and software primary visibility. Standalone
whole-mesh LOD and fixed world-space LOD have separate eligibility.
Virtual geometry forests averaging fewer than 1,024 source triangles
per page also keep their original indexed meshes. This avoids expanding a small source into
many draw rows and keeps eligibility independent of camera motion.
For patches with opposing triangle orientations, the longest input edge
sets a lower bound on replacement error in both CPU page reductions and
virtual geometry parents. The two hierarchies can select different cuts
at the same tolerance. This protects narrow silhouettes
that can disappear even when geometric distance to the reduced surface is
small. The pixel target estimates geometry error and does not bound radiance.
The derived-data cache keys grouping and simplification by vertex attributes,
triangle order, layout and builder version. Source vertices and asset names
remain owned by the current asset. Interactive page hierarchies cook on the
background queue. Views sharing render resources reuse the immutable hierarchy
and can join its outstanding cook. Each viewport polls batches of up to 32
sources and queues up to 32 MiB of new input per batch. A larger source runs
alone. The viewport draws original meshes until a batch completes. Removing
a source drops that reader's ticket. Workers never publish GPU resources.
Captures prepare any missing hierarchies synchronously for deterministic output.
Dense repeated-instance views prepare unique cuts and coverage indices
during initial publication. Deferring these cuts until the first draw
would rebuild the entire placement table a second time.
At admission, visible placements exceeding the pixel target take priority
over speculative turn requests. Each page uses the maximum current error
across placements separately from the expanded window used for prefetch.
The detail budget covers logical payload. The separate physical backing
limit includes aligned allocations and pinned ranges. A request can fit
the payload budget and still fail backing, row or device admission.
Frame diagnostics expose these constraints separately.
A camera-only page substitution with stable rows can reuse the published
materials, lighting and source casters. It replaces the affected row bindings,
rebuilds the indirect command layout, and retires the old allocations behind
the queue fence. Camera-only page swaps leave caster footprints unchanged.
Enabling mapped shadows publishes eligible source casters from the current
World. Structural changes require full publication.
For partial interactive GPU cuts, [camera culling](../engine/renderer/visibility/frustum_culling.cpp)
dispatches [page requests](../engine/renderer/geometry/page_requests.slang)
from bounds and error for every published page placement. This works at
rest and before any child draw. The GPU tests the unjittered frustum and
reports the source and group within this publication, desired level and
projected error relative to the target. Level zero requests the detailed
subtree. Level one keeps the pinned root. Resident detail also competes
for the next cut. A frustum candidate can still be occluded.

Each viewport keeps at most one outstanding request copy for the current
selection. Each workgroup reduces the projected errors of all placements
of one source page to a single maximum. The request input stores only bounds
per placement, with page identity, error and residency shared across its
placements. The GPU output and readback each use one 16-byte record per
distinct page. The input, output and readback share a 5 MiB payload limit
with at most 65,536 distinct groups.
The dispatch can span two dimensions. The dense instance path has its own
crossover. A source exceeding the remaining byte budget keeps its exact
representation. Other published sources still contribute GPU requests.

The recording retains its own table and buffers. Cancellation, failed
allocation and expiry allow another request even at the same pose. Replacing
the World, page mapping or projection discards the old table, even when
ordinals repeat. A budget change alone preserves compatible requests.

A completed request can guide admission for up to four recorded frames.
The direct queue has three slots and a completion can arrive after preparation
when the renderer acquires the next slot. A continuous walk or pan can exceed
the original cut window if every recorded step since issue stays within
5 cm and 0.035 radians of summed rotation. For larger steps the camera must
remain within 0.125 m and 0.125 radians of both the cut anchor and the issuing
pose. A delayed vote ranks optional detail. Each draw culls the complete
available cut against the current camera. The next cut is anchored to the
requesting pose so a stopped camera can still refine. These limits bound
the age of the vote without guaranteeing an identical ranking today.

`Renderer::page_demand()` counts batches per viewport. A batch is outstanding,
accepted, expired, superseded or invalid. Request age counts recorded frames
in this viewport, including the issuing frame. CPU and GPU request counts
sum unique source/group candidates per selection before retention or
full-forest expansion. An accepted request can still lose admission. Check
the winning rows to establish what actually drew.

The CPU predicts initial demand and handles discontinuities, unavailable
feedback and sources without a published page table. Shadow maps and ray
queries can retain exact source rows independently of camera requests.
When all complete subtrees fit the detail budget, feedback limit, rounded backing
limit and device admission, the renderer can retain the complete forest.
Small meshes stay exact in that case. Camera translation and rotation then
change GPU selection without CPU republication. A change to the lens,
extent, budget, scene or shadow policy still rechecks the publication.
A funded page contains its alternative levels in one immutable allocation.
The first page carries the upper ranges spanning sibling pages in both
its pinned and detailed forms. Page demand uses local bounds. Each upper
command has its own subtree bounds and references the same placement
across the page batches. The renderer admits cross-page links only when
the whole set of commands fits. Otherwise all sibling pages draw their
terminal ranges together.
Direct draws exclude the upper ranges so a fallback cannot draw both cuts.

Page allocation bytes sum pinned payload, resident detail and alignment
slack once per source. Upper ranges are included in those payloads wherever
stored. The device ledger also covers live replacements and spare backing.
Fence-held bytes are a subset of live allocations and may still belong to
the active publication. Adding them to active bytes double-counts shared
backing. The ledger peak measures allocation overlap, separate from sampled
DXGI residency.
The GPU compares projected error against the camera for each instance and
draws a group only when its parent needs refinement and the group does not.
Within one renderer publication, geometry correspondence uses the entity,
foliage owner and authored primitive. The page selects physical storage.
An exact triangle remap survives reordering. Simplified triangles have no source
ID, even when they share a page with exact triangles. A row-only witness on
a mixed page cannot prove source occlusion. A triangle witness can prove
it, so visibility queries keep searching past uncertain hits.

For synchronous diagnostics, `project_source` intersects a bounded world
segment against the named surface in the current prepared ray scene.
It returns source identity, barycentrics and position only for a unique
intersection. The caller chooses the segment and must handle missing,
stale, ambiguous and incomplete results. This query does no alpha or
lighting evaluation and never requests ray residency. It scans published
rows and is intended for individual probes outside per-pixel shading.

Mapped shadows use one fixed authored caster per paged or LOD-varying casting section.
Camera pages never cast alongside it. The source remains resident while
maps are active, so camera refinement costs extra storage but does not
change caster identity. The visibility buffer marks the simplified suffix
of each camera page independently of the page's reported LOD. Directional
map and software-ray shadows can lift the comparison point for these
triangles when the three edges and vertex normals agree on local convex
curvature. This estimates a smooth surface and cannot establish exact
source correspondence.

#### Shadow receiver projection

A simplified receiver with a linked triangle source in a prepared ray
scene can [locate that surface](../engine/renderer/shadows/receiver-projection.slang)
along the camera ray, one pixel's world width to each side. Only a unique,
closer, compatible and light-facing intersection can move the shadow
receiver. The primary directional light tries this when the curvature
estimate leaves the receiver in place. Point and spot lights share one
lookup per pixel within the active local shadow mask or lighting pass.

A shadowed map sample or a ray blocked by the linked source can trigger
a retry from the corrected point. Local lights check range and cone again
and recompute the finite segment or map projection, including the cube
face. The retry tests all casters, including the receiver's own section.
Ambiguous layers, missing sources, unsupported connections and uncovered
or deferred map retries retain the original result. Camera depth, material
evaluation and the requested cut stay unchanged. The correction supplies
no general [surface correspondence](DESIGN.md#surface-agreement) for
shading, picking or painting. A
[receiver capture](../tests/native/renderer/indirect_route.cpp) records
the original point, projection status and any applied correction.

#### Geometry work and capacity

Command overflow uses the finest resident cut. The CPU
triangle estimate counts that cut, while GPU counts describe selection.
Lens and error changes can replace selection metadata without replacing
unchanged vertex or index buffers. Path Reference bypasses this hierarchy.

The geometry source inventory describes evaluated sections after displacement
and before camera detail selection. Captures and editor diagnostics retain
the inventory with the frame. Counts refer to placements, including individual
particles in compact batches. Exact rays refer to source triangle intersections.
They make no guarantee about shading or the detail a consumer requested.
Compact particle instances need expansion for ray queries. Lines and points
have raster coverage only.

Cutouts retain source triangles because a positional error tolerance cannot
bound coverage at an alpha cutoff. Ordered, transmissive, medium and hair
surfaces also retain source triangles and stay out of placement regrouping.
GPU geometry groups repeated opaque and cutout placements in first-seen
mesh order before publication. Fixed camera geometry keeps source order.
The first submission at an exactly equal depth can therefore win a
different surface identity after grouping. Check coincident surfaces
separately from [fixed reader reuse](DESIGN.md#exercising-surface-contracts).

When placement counts exceed 4,096 but unique
geometry fits, the renderer can retain the original index range and one
coarse forest cut per mesh. The camera chooses a range per placement at
draw time. Mapped shadows and rays use the original mesh, even for these
repeated instances. A partial local redraw switching between indirect and
direct submission replaces the whole affected slice. Adjacent
instances selecting the same range can share an indexed draw without
changing the order of coverage tests.

Large instance blocks retain source order. Spatial bounds carry membership
masks so the GPU can reject distant subsets without renumbering placements.
A fully enclosed block can emit a single draw only for an unconditional
camera range with every placement eligible and no occlusion or prediction
work. When only projected error thresholds change on resident pages, the
renderer replaces the indirect command table and retires its previous
version after the GPU fence. Geometry and visibility bindings stay intact.

After funding detail ranges, the page budget may also fund an opaque
coverage index stream for repeated meshes. It merges only bit-identical
positions in the visibility ID and shadow passes, preserving corner order
and primitive IDs. Masked and blended coverage, attribute reconstruction
and material shading use the original indices. Both index views share
one immutable GPU allocation and retire together.

Unfunded sources stay exact. Camera motion can reuse this
publication across positions while projection or source edits invalidate it.

#### World-space path LOD

World-space path LOD is an optional placement-level error budget in
metres. A conservative transform norm scales each source simplification
error. The selected triangles serve both primary and secondary path hits.
This replaces static screen-space selection and detail paging for that
view. Camera turns, translation and projection changes cannot change the
level. A close approach can reveal the chosen approximation. Terrain and
animated geometry retain their own update rules. Path Reference ignores
the setting and uses the original source.

In same-cut comparisons, interactive unpaged ray views select levels using distance to
the world bounds and the projection's diagonal field of view. This covers
any rotation at the current eye position plus the translation allowance.
Offscreen placements stay available for secondary rays. Distance changes
can still change the selected level and require new atlas membership.

#### Camera selection and reuse

Interactive CPU paging can keep exact source streams when the aligned
vertex and index buffers of all unique eligible meshes fit the page
budget and device admission succeeds. This avoids changing ray geometry
on camera turns. GPU detail can retain already backed subtrees after
current demand is satisfied, subject to the page budget and device headroom.
Source changes and current demand take priority over retention.

Interactive mesh selection covers bounded camera rotation and translation.
GPU detail uses the same limits in all hosts. Bounds
include both the farthest corner's angular displacement and the camera's
travel radius. The GPU still selects funded groups for the current pose. This
may request more detail within the same page budget. Changing the source,
projection, extent or detail policy forces a new selection. Terrain retains
its separate error test.

The visibility resolve uses an address table followed by native mesh streams.
A streaming publication may reuse an exclusively owned buffer on the same
direct queue. It preserves live ranges and copies new or relocated streams
into free space. Queued draws finish before the replacement writes. Shared
generations and fragmented or undersized buffers require a new allocation.
Canceled recordings invalidate their generation. Optional growth is capped
at one eighth of the payload or 16 MiB, whichever is smaller.

The budget counts refined vertex and index payloads once per page.
Report CPU storage, staging ranges and GPU allocation sizes separately.
An indexed page replacement leaves unchanged buffers intact and keeps
earlier draws alive through their fences. The [surface key](../engine/scene/render_world.h)
combines entity, foliage owner, authored primitive and page. Change tracking
and motion use this key across publications. Source rows index geometry and
materials within one publication only. Reordering draws does not change
identity. A different owner or incompatible mesh invalidates motion.
Exact page and cluster permutations map hits back to section-local source
triangles. Recovering a source face requires the matching native mesh.
Simplified pages can leave exact queries incomplete. Path Reference uses
the original geometry.

#### Material bindings and mip demand

[MaterialTextures](../engine/renderer/materials/material_textures.cpp)
visits base and layer bindings, but `mip_pin` recognizes specific material
fields by address. A layer normal can therefore take the generic pin even
when a base normal could stream. When a refreshed row has a masked layer,
`same_bindings` declines the shortcut. That can trigger preparation for
the publication while cached GPU textures remain reusable. Compare
[binding requirements](DESIGN.md#material-requirements-for-geometry)
separately from upload counts.

Interactive raster views can also limit [material mip uploads](../engine/renderer/materials/material_mips.cpp).
Views merge projected footprint requests for compressed and uncompressed sRGB opaque
base color and linear normal, metallic-roughness and occlusion maps.
Each streamed binding selects UV0 or UV1 on the current mesh. The shared
render mesh retains bounds and both UV spans per connected component
of its indexed triangles. The first visible request builds these charts
from referenced vertices. Changing a texture binding or opening another
view can reuse them. Replacing the mesh replaces its charts. Each view
projects the charts for its own camera and placements. Bindings on the
same instance share each projection. Each visible component contributes a
request using its projected bounds and the absolute linear UV transform.
For large meshes the renderer can split projection into ranges across
workers. Workers read immutable charts and keep independent minima. The
render thread combines them before admitting transfers.
A small UV island can request finer levels even when another spans the
whole image. Repetition cannot reduce the scale-only estimate. Distortion
and perspective within a connected component can still hide local detail. An incompatible use of the same
texture interpretation pins the chain for all receivers in the view.
The pinned suffix keeps the levels with a longest edge of 64
texels or less available under pressure, rounded up to a legal block
extent for compressed images. A promotion batches adjacent levels that fit and can span multiple updates.
Each strip respects the KiB payload allowance and compression block boundaries. For eligible chains of at least
512 texels on the longest edge, the first promotion reserves a tiled
texture and copies the pinned suffix. Subsequent promotions map only
missing tiles. The packed mip tail is backed as a unit. Each view exposes
only initialized mips after the graphics fence completes. Returning to
the pinned chain releases the promoted backing after its last reader.
Unsupported layouts and denied mappings use admitted replacement chains
or retain the previous view. Texture batches use the copy queue with a
direct fallback under slot pressure. Queue waits protect previous readers
and shader publication without a CPU fence wait. The derived-data cache stores GPU-ready
mip chains keyed by encoded contents and interpretation. CPU retention
evicts idle chains to 90% of the project target. A worker recovers evicted
products on demand. Decode scratch, active transfers and encoded source
storage are separate from retained CPU payload.

Each interactive view accounts for pinned, promoted and pending GPU
payloads, including temporary suffix replacements. The project GPU target
is soft because required pinned and coarse textures remain available.
Local device pressure can independently pause promotion. Eviction favors
smaller footprints and hysteresis limits churn. Diagnostics report requested
and resident payload, pending transfers, blocked requests and target excess.
In captures, `gpu_budget_blocked` counts requests above the view's remaining
payload budget. `gpu_admission_blocked` counts promotions that fit that
budget but could not obtain GPU backing during this update. A denied
promotion keeps the current levels usable and can retry on later demand.
For a shared chain each attached view records its requested level and the
detail its local budget admits. A view over its own target can report excess
while a second view still funds the detail. Closing, hiding or failing a
view withdraws its demand. A retained descriptor still protects its last
image. A reader that can fund the same initialized suffix can reuse it
through a weak reference without a second allocation or upload. Submitted
copies keep their targets through completion. An unbound
promotion without another funder can retire without another view polling
the stream. Device pressure can still evict shared detail. Per-view payload totals
can include the same backing more than once and exclude allocator
alignment and retired resources. Disabling streaming preserves the authored
product. Coverage maps and fixed captures use full products.

[Frame planning](../engine/renderer/frame/frame_plan.cpp) distinguishes
testing a ray segment from shading its hit. A raster Lighting view can
stream camera textures while shadow or occlusion rays test coverage. Pin
masked and blended base color, including any shared use of that same
product. Only camera rows contribute projected texture demand and ordered
view layers. Retaining an exact source for a caster or ray alongside
camera pages cannot add a second projected request or draw a second pane.

Software primary hits, traced reflections, probe updates and path integration
can need shading inputs outside projected raster demand. In
[`publication_for`](../engine/renderer/frame/frame_plan.cpp), a required
ray stage classified by `ray_needs_full_material` as a shading reader
disables mip streaming for the publication. These views keep complete
products even while waiting for acceleration. Diagnostic outputs also
keep complete products. This policy is separate from
[geometry selection](../engine/renderer/geometry/geometry_demand.h).
Changing path LOD alone does not enable
[streamed shading at ray hits](DESIGN.md#streamed-ray-queries).

The GPU panel and the capture's `material_mips` report show the publication
policy and the first ray consumer blocking a streaming request, even if
admission denies the output.
The completed pass list identifies what actually executed. A streaming
policy alone establishes neither a promotion nor a particular sampled level.

Each published texture slot also stores its reason for staying complete.
A fixed view sets the reason for the whole publication. In a projected
view, the [material owner](../engine/renderer/materials/material_textures.cpp)
merges all uses of each product before assigning streaming work. Coverage
takes priority over mip generation, sampler and encoding restrictions
and other unsupported bindings. The result is independent of traversal
order. A complete coarse tail needs no promotion. The per-frame counts
charge each pinned product once, even when several materials reference it.

The [device residency manager](#device-residency) already arbitrates
physical allocation. Shared mip scheduling still runs through each view's
[`update_mips` and `release_mip_demand`](../engine/renderer/materials/material_mips.cpp).
These paths inspect peer claims and can abandon a promotion or demote the
shared stream. Check [stream ownership](DESIGN.md#resources-and-caches)
separately from device admission and per-view descriptor updates.

The frame's finest requested, merged, admitted and resident mips can refer
to different products. Count products below the view's requested detail
separately. Admission records the view's own claim, including unfinished
transfers. A peer can fund a finer level. The endpoint inventory reads
each view's descriptor, which can still expose an older suffix until
that view prepares again.

#### Draw ranges and culling

**Mesh cluster culling** partitions eligible static meshes into ranges of
at most 64 vertices and 124 triangles. When a visibility block selects
between ranges of a mesh, each indirect draw supplies the first triangle
as a root constant. The pixel shader adds this base to the draw-relative
primitive ID before tagging the facing bit. Whole meshes use plain indexed
arguments with base zero, including in the same camera. Blocks reserve the
largest stride for that view and pack records at their own signature's stride.
Extra bounds, commands and camera draw records have a 16 MiB budget. A mesh that exceeds the remaining
budget falls back to whole-instance culling.

Camera and light views share [indexed draw ranges](../engine/renderer/visibility/indirect_draws.cpp).
New immutable triangle meshes share bounded vertex and index buffers.
Mesh-local indices, primitive IDs and asset ownership survive packing.
Deformation streams and separately admitted geometry pages keep independent
allocations. A pool stays alive until its final user releases it and queued
draws retire. Replacing a binding rebuilds the command layout.

Fresh immutable buffer uploads may run on the copy queue. The copy
submission retains both sides until completion. The graphics queue waits
on its fence before consuming the new buffers. Small updates, patches,
pre-admitted destinations and queue pressure use direct uploads.
Particle generation can use a compute queue for fresh outputs with
immutable inputs. A generation carries its producer fence until graphics
publication. Previous placements and camera history remain view-owned.

A page that cannot fit a contiguous free range can map disjoint 64 KiB
tiles from existing heap space on devices supporting tiled resources.
All backing ranges must be acquired before publication. The direct queue
maps the fresh buffer before filling it. The resource retains its mappings
through the last reader. Failure returns to ordinary budget admission.

Large static blended sections can reject contiguous offscreen triangle
ranges without changing blend order. Per-scene bounds are keyed by immutable
mesh identity and retired on removal. Until background preparation finishes,
the full source section is drawn.

Compatible adjacent single-mesh draws compact into a shared indirect
range. The GPU preserves source order, including ties at equal depth.
Each mesh keeps its own base vertex and first index. Cluster primitive
bases exclude the pool offset. For isolated small triangle draws a direct
camera submission can replace a single indirect call when only conservative
frustum rejection is at stake. Shadow filtering, prediction, clusters and
occlusion-dependent draws retain their selected command path. Each draw references
the original instance buffer, preserving material, entity and motion data.
Only camera draws consume camera depth. **Wave operations for culling**
selects wave reductions for both kinds of view. Disabling it or using a
device without wave operations selects scalar masks.

The opt-in camera prediction experiment projects current bounds into the
previous completed view. It draws a provisional depth buffer, tests every
candidate against that current depth and preserves original draw order.
The camera indirect buffer retains a first-pass visibility mask per
64 candidates, with separate words for partial blocks. Singleton blocks
reuse their rejection count. The current frustum fixes the geometry cut
across both passes. If the retest admits no new candidate, the first pass
already owns the winning depth and primitive identities. A GPU predicate
skips both recovery clears and draws. Even one newly visible candidate
requires ordered replay to preserve equal-depth winners. Explicit prediction
measurement retains both passes for comparison. No CPU readback decides
whether to redraw.
A cut, resize or missing completed view uses the current-frame path.
The extra draw can cost more than it saves on sparse scenes.

Large ordered batches with host bounds can reject a whole range against
the frustum before testing individual bounds. This preserves primitive
order and leaves depth rejection to the individual tests. The ordered
prefix experiment draws a contiguous prefix once, builds current depth,
then draws only surviving suffix batches against that depth. Strict depth
ties keep their original winner. Hardware occlusion queries count passing
samples in diagnostic runs and never gate production draws.

Interactive path dimensions use each explicit axis or its corresponding
output dimension when zero. Scale applies to both before clamping to the
output. Path Reference always uses native dimensions. Changing the sample
seed invalidates accumulation. Restart at target applies only to bounded
interactive accumulation.

### Software ray geometry

A CPU BLAS retains an immutable indexed source and leaf-to-face order.
The CPU atlas indexes those BLAS ranges. CPU traversal fetches the three
corners on demand. Upload preparation can still allocate temporary packed
records. Capture reports separate leaf order, atlas directory and accepted
upload scratch from GPU payload and heap backing.

For an eligible rigid primary atlas, rasterization, mapped shadows and
software rays read the same indexed draw streams. Each BLAS contributes a
28-byte header and one 32-bit face index per triangle. An additional eight
bytes per vertex preserve the expanded layout's packed normal and tangent.
The ray descriptor range is separate from the visibility table. GPU node
builds reserve temporary position storage at 48 bytes per triangle. A
compatible patch stages only changed position ranges and copies predecessor
nodes before updating affected slots. The indexed table is still repacked
and uploaded in full. CPU builds need only the table and nodes on the device.
Old streams, descriptors and acceleration remain protected through their
final submissions.

Sharing requires compatible resident vertex and index streams across the
atlas and enough descriptor and address space. Absent draw streams, mixed
animated inputs, explicit split layouts and the expanded comparison can
require expanded storage. A separate deformation atlas can coexist with
an indexed primary atlas. Sharing geometry does not eliminate acceleration
nodes, page payloads, material data or shadow targets.

The ray cache indexes rigid geometry by immutable source and builder
using weak references. A compatible atlas can keep previously used
detail up to half the active triangle bytes, capped at 16 MiB and
subject to memory headroom. Retained triangles have no live placement
until requested again. A new source or incompatible layout may still
require an atlas rebuild.

TajsBVH builds one mesh hierarchy (BLAS) per immutable source and builder.
The top-level hierarchy (TLAS) indexes placements. Either builder can use a
median split, 16-bin surface area heuristic or Morton order. Both default to
binned SAH, with compressed BVH8 for GPU mesh traversal. Stable instance and
source triangle IDs break equal-distance ties. The CPU keeps binary hierarchies
for queries. GPU traversal can use the binary tree, stackless escape links,
four-child groups or eight-child groups with conservative byte bounds.
Wide uploads compact the node stream and remap placement roots. Each mesh retains its triangle range. A mesh that cannot be encoded conservatively in its original space
keeps its binary tree. A single leaf needs no traversal. Scalar and packed
box tests admit a small rounding margin at finite ray endpoints and shared
edges. CPU and GPU triangle tests admit the same barycentric rounding
margin at shared edges while enforcing the requested distance interval.

[Ray queries](../engine/renderer/transport/ray-query.slang) own GPU traversal,
sidedness, material coverage and closest-hit or occlusion decisions. A
transport method chooses the query and weights the result. A geometric CPU
hit alone cannot establish textured visibility. Shadow segments start on
the outgoing side of the geometric plane and stop short of finite emitters.
The offset accounts for world-space precision. Reconstructed receivers use
a sampling-scale floor and path hits include error from distance traveled.

TajsPT runs compute on the direct queue. Path Transport and Path Reference
each have a **Wavefront execution** setting, enabled by default. Switch it
off for a fused compute comparison. Both schedules use the same sample
sequence, BSDFs, history and region budget. Preview reconstruction remains
a graphics pass.

For opaque Compressed8 transport with independent samples, 8×8 groups
generate paths with stable pixel and sample IDs. An indirect dispatch reads
the packet count each bounce. Groups of 32 traverse, shade, evaluate direct
lighting and shadow visibility, then sample continuation. A raster first
hit skips the first traversal. When mesh proposals are available, a separate
kernel tests the nearest emitting triangle before each nonfinal continuation.
It samples from a copy of the path RNG. Continuation uses the same proposal
eligibility to weight later emission, including when a light sample is blocked.
Each group with survivors queues its base ID and a 32-bit mask, keeping
neighboring rays together. Empty groups drop out. Traversal, shadow and
mesh-light kernels keep pending Compressed8 child masks in 4 KiB of group-shared
memory. Each thread owns a column with all 16 stack entries. Both persistent
rays and transient interactions use stable IDs in separate buffer ranges.
An 8×8 accumulation pass combines samples in order. Each view retains
storage for up to 524,288 paths at a time. Full-width dispatches reuse it
within the same command list. This costs up to 256 MiB for path state
plus about 258 KiB for queues, counters and arguments before allocation
overhead. Sparse packets and material traffic can cost more than fused compute.

Binary traversal, optical and thin materials, participating media, all-hit
light proposals, reservoir reuse and instrumented ray counters use fused
compute. Check the selected shaders in Diagnostics. A recorded indirect
dispatch can have zero active groups. Ray counters describe a separate
replay and cannot establish the wavefront queue population.

In an Edit viewport using Path Transport or Path Reference, choose
**Inspect path** beside the sample count and pick a pixel. **Restart &
inspect** restarts a finished view on pick. The panel pins the first new
sample while accumulation continues. Dismiss it to pick again. Pixel
coordinates refer to the internal render grid. Disable ray counters first
because both instruments use the same diagnostic binding.

Native callers set `FrameOptions::path_pixel` for one recording. The
wavefront or fused integrator writes `CompletedRenderFrame::path_inspection`.
The camera intersection distinguishes a miss from a hit with position,
side, UV, surface row and evaluated material inputs. Interpret the row
within that frame's Scene publication. Software rays supply the source
triangle directly. Raster uses the visibility identity from that frame.
A cached image has no new sample and no record.

The RGB rows follow the [first scattering event](DESIGN.md#light-transport),
which can differ from the first intersection. Analytic light at the first
surface splits into direct diffuse and specular. A reflected continuation
or sampled mesh emitter splits by the receiving lobes' RGB response at the
actual direction, including their common sampling weights. Later events
retain that classification. Transmission and medium scattering have their
own rows. Null crossings and pure attenuation preserve the term behind
them. The raw total comes from the integrator before atmosphere, averaging,
reconstruction and display. Use ordinary shaders for timing.

BVH8 traversal intersects two groups of four child boxes at a time.
The ray signs select near and far byte planes before decoding. Parallel axes
retain a separate conservative slab test. Compressed8 uses direction signs to
prioritize inner children. Path transport, local shadow masks, ray AO, ray
reflections and selected direct shading passes specialize for Compressed8.
With ray counters enabled, path transport uses the general traversal shader
to decode the same mesh data. The specialized instrumented shader corrupted
radiance on RDNA1. Use counters-off frames for timing comparisons.
Pipeline preparation
and recording select them from the effective frame layout and required outputs. Binary fallback
meshes remain valid. Other permutations use the same shared ray query code.

Rigid movement refits changed TLAS branches. A nonzero **Instance rebuild
threshold** permits a fresh build when the estimated cost rises by the given
percentage over the last full build. Animated mesh refits require matching
topology and a valid previous pose. They rebuild after the refit limit or when
estimated traversal cost more than doubles. Separate pose buffers keep rigid
geometry resident across animation updates. The optional split triangle layout
separates the 48-byte intersection record from 148 bytes of shading attributes.

Binary and Compressed8 request GPU node builds by default. Turn off
**Build BVH nodes on GPU** for CPU-built nodes. CPU queries keep their own
hierarchy. In the Binary layout, median and binned SAH share the spatial
partitions through a compact stream of leaf ranges and split depths.
Compute groups reconstruct the links and
bounds eight levels at a time. Morton instead sorts groups of up to four
triangles on the GPU and combines subtrees of up to 4,096 triangles.
Both preserve leaf order on a compatible refit and insert UAV barriers
between dependent dispatches. Atlases beyond the 32-bit byte-address range
use CPU nodes. Stackless and Wide4 use CPU packing.

The CPU defines the Compressed8 topology. CPU packing and bottom-up GPU
reduction encode the same logical groups with conservative bounds.
Compressed8 uses 96-byte groups with explicit references. It preserves
  binary triangle order. Both encoders assign child slots by quantized center
  and octant, so slot order can change on refit.

Compatible pose refits can retain topology and triangle order. A change to
topology, eligibility or root mapping requires a fresh layout. Source triangle
identity and closest-hit ties remain independent of visit order. Capture
reports identify the actual layout and build path of each bound mesh,
including binary fallbacks.

For expanded atlases, binary Morton, partitioned binary and Compressed8 builds can replace multiple compatible
slots when the existing leaf ranges, internal links and partition encoding
remain valid. Morton updates reserve unchanged mesh intervals at every merge
level and compact only the dispatched jobs. Switching builders invalidates
the predecessor layout. Split ray streams can share an immutable attribute
buffer across generations when all changed slots match byte for byte.
Changed streams and nodes still need overlapping storage until retirement. The GPU
copies unchanged ranges from an immutable predecessor and updates the
affected nodes. Frame totals include both primary and deformation atlases
and distinguish host uploads from GPU copies. The combined replacement
payload is capped at half the atlas for rigid edits. Compatible pose updates
may exceed this limit when at least one mesh stays unchanged. CPU query arrays still need
a new generation. Growth, changed membership or incompatible topology
can require a full pack. A retained subset reports its unused bytes.
Page-backed ray publications can reuse a compatible rigid superset within
the spare capacity limits. Only selected placements enter traversal.

Background builds are opt-in. Shared background tasks build
immutable rigid meshes and pack static atlases. Their shared queue admits
up to 256 outstanding jobs and 16 MiB of input data. One oversize job can
run alone. Animated poses stay synchronous. Interactive composable views can
use fallback lighting while jobs run. The render thread checks current mesh
membership, applies the latest placements and publishes complete geometry.
Software primary visibility, path lighting and captures require complete
geometry. Workers own no GPU resources, documents or live transforms.

### Frame planning

Editor, Play, headless and capture hosts submit the same typed frame request.
Hosts select an output and supply view overrides and capabilities. Project
settings retain the user's choices. The [frame planner](../engine/renderer/frame/frame_plan.cpp)
owns resolution. Primary visibility has one value per request. Before upload,
the planner assumes the requested resources can be admitted and inspects
the resulting pass inputs. A required ray reader requests an atlas even
when its last result was cached. A missing atlas cannot suppress its own
build. Once materials are known, transmission-only lighting checks for
a compatible receiver before requesting shadow rays. Capture batches use
the union of their views' ray requirements. A publication that excludes rays
withdraws the previous atlas from use even when the geometry is unchanged.
The owner may retain the storage for a later request.

Reconstruction constraints apply before backend initialization and during
planning. A host without generated-frame
presentation keeps the request visible and skips presentation products.

The [render settings schema](../engine/scene/render_settings.cpp) owns
project defaults, units, validation, method choices and enable switches.
[Project eligibility](../engine/renderer/frame/project_plan.cpp) uses a
fully capable Final view to explain dependencies independently of hardware.
A switch controls membership. Its retained estimator and quality values survive save,
reload, undo and method changes. Only the projected request uses an off state.
Path transport consumes the contribution switches and supplies its own
estimators. Independent geometry, shadow and indirect work limits tune their
own consumers. A quality choice cannot enable disabled LOD or paging.

Project values describe intent. A camera inherits project clipping unless it
has explicit distances. A view owns output selection, Reference, diagnostics
and history. The device supplies actual binding, traversal and presentation
capabilities. At launch the Play host freezes particle and terrain extraction
choices with the settings snapshot. Simulation can restore that snapshot
without evaluating renderer policy. Editor preferences and diagnostic
instrumentation remain separate from scene radiance.

A settings edit changes the view request. Re-extract the scene only when
publication inputs change, such as ray demand, streamed materials, terrain
proxies or inherited camera clipping. Recreate a renderer for an immutable
layout change when the view consumes it. Histories compare their own
effective inputs. Exposure leaves linear lighting intact and probes retain
their last evaluated inputs across unrelated diagnostic views.

The plan records requested and effective providers and a reason for each
substitution. A recording starts with scene and device capabilities.
Each failed admission narrows the available resources for that recording.
The planner replays the original request with all denials so far. The next
recording can retry. No fallback writes project settings. Diagnostics and
captures retain the authored values, view overrides, initial capabilities,
denials and effective decisions. Settings preview can use the last published
availability, but it discards that frame's cache hits. A pass declares
the products it reads and writes. Each read must follow a producer or a valid
published cache entry. A skipped pass cannot make stale data available.
A capture's `products` object records each logical version, its producer,
source, executing consumers and any external use. An export identifies a
supported readback or host interface. It does not imply a CPU transfer.
An empty consumer list can occur for a published scene that the view does
not need, or an unused attachment of a shared output layout.

#### Frame ownership

The Scene publishes evaluated inputs. The planner owns dependencies and
provider admission. Each pass owns its declared outputs. The recorder
finalizes reuse decisions, then target allocation checks the
resulting order for missing inputs, duplicate producers and invalid cache
claims. A cache hit keeps the original producer and omits that pass's reads.
Only compatible completed or queue-ordered products can satisfy a read.
The recorder visits stages in the declared dependency order, executes
the selected producers and checks that every stage was visited. Exposure
and display read the plan's selected output product.

| Boundary | Producer and handoff |
| --- | --- |
| Coverage | The camera pass writes depth unless a prepass supplied it. With prediction, the prepass supplies provisional depth to the pyramid. Recovery publishes the complete first pass or the ordered replay after current-frame retesting. |
| Surface | One primary provider supplies the guides. Visibility resolve reads the winning triangles without replaying compacted geometry. Native points and lines still need their own coverage. |
| Direct lighting | Shadow owners supply visibility. Unshadowed lighting uses unit visibility without a texture. A visibility diagnostic can request the constant image explicitly. A visible sky initializes the HDR target. With the background hidden, surface lighting initializes it to black before shading. |
| Indirect lighting | Lighting supplies eligible receiver responses together with base radiance. Composition consumes the active estimates and replaces their covered shares. The immutable opaque result seeds ordered view layers, which publish final color and picking IDs. |
| Transport | Each update writes the full image directly to path history. Denoising and presentation never write into the raw accumulation. |
| Display | Reconstruction owns its resolved color. FSR can produce presentation guides during upscaling or in a separate native-resolution recording. Metering reads the selected color. Preview produces display color and, when needed, separate scene and overlay images. |

A product describes a value, independent of texture identity or pass count.
An ordered overwrite may reuse storage once the previous value has no
remaining readers. Independent controls can share a draw or dispatch. A
change to grouping must preserve those dependencies and be evaluated with
matched inputs, completed GPU timestamps and linear output checks.

**Quality and limits** in Project Settings resolves three independent presets
for Final using the last view's capabilities. Custom is the default in each
domain. It reads the saved numeric fields directly. Low, Balanced and High
supply their own limits without overwriting those fields. Geometry selection
uses the same resolved limits before publication. Probe work is measured in
cells refreshed per frame. Path Reference requests full geometry and ignores
interactive lighting quotas. The actual frame and capture report remain
authoritative when availability changes.

### Lighting contributions

The evaluated snapshot supplies geometry, material slots, lights, media
and environment to primary visibility, shadow queries, indirect lighting
and path transport. Draw and acceleration structures may reorder primitives.
For the same evaluated hit, recover the matching source instance and
vertex modulation through the [current row mapping](#surface-publication-limits).
A different cut can change the hit and its interpolation.

Rasterization supplies texture gradients directly. Visibility-buffer
resolve reconstructs them from the triangle. Ray hits and deferred guide
reads without a footprint use explicit base-level samples. These adapters
supply the tangent frame, geometric normal, UVs and vertex tint. The
[material layer evaluator](../engine/renderer/materials/material-layers.slang)
owns texture channels, paint order, optical boundaries and the conversion to
a [BSDF](../engine/renderer/materials/pbr.slang). A guide that already carries
painted roughness supplies it directly. Coverage uses the same opacity and
cutoff across representations. Stochastic coverage uses the sample domain
of the consumer, so individual camera, shadow-map and ray samples can differ.
For a fixed consumer and sample, blended coverage uses the entity, foliage
owner, primitive and face. Moving the same section to a different physical
row preserves its pattern. This assumes unchanged face order.

[Analytic lights](../engine/renderer/emitters/lights.slang) supply a unit
direction from receiver to emitter, distance in meters and scene-linear
illuminance perpendicular to the ray. Light publication normalizes the
authored hue to unit Rec.709 luminance so tint preserves photometric
intensity. Local lights apply inverse-square
falloff, range and cone profile here. Directional lights have unbounded
distance. Visibility and scattering are separate factors. Each BSDF lobe
includes its projected cosine once. The geometric plane separates reflection
and transmission even when a normal map tilts the shading frame. Shading
resolves unlit emission or coat attenuation once for the outgoing direction.

[Camera footprint](../engine/renderer/materials/camera-footprint.slang)
uses the evaluated triangle in clip space and the internal pixel center.
Its homogeneous barycentric plane supports off-center samples without
dividing by each vertex W. Raster gradients evaluate the same triangle
at both quad lanes, including across visibility boundaries. A projected
point on that plane establishes neither coverage nor a matching source
face. Integration must check clipping, edge ownership and occlusion
before reusing a surface. A failed projection is unknown, distinct from
a valid constant UV field.

The [material sampler](../engine/renderer/materials/material-sampling.slang)
computes isotropic mip levels from the longer transformed texel gradient,
including for default trilinear filtering. Each binding carries the cooked
level-zero width and height in one 32-bit field. The sampler uses these
dimensions for filter selection and mip demand. For a [resident suffix](#material-bindings-and-mip-demand),
the sampler compares the longest dimension of the product with that of
the bound view. Each halving drops the highest set bit by one position.
The difference gives the first resident product level, including for
[odd widths](DESIGN.md#addressing-and-reconstruction) and separate suffix
allocations. Promotion and eviction can replace the texture descriptor
while retaining the binding table. The sampler clamps in product space
and addresses taps in the bound view.

Hardware gradient estimates can differ for oblique footprints. GPU diagnostics
and capture reports identify the effective primary sampling policy. A traced
hit without ray gradients can differ in color from a minified raster sample
even when the triangle and texture coordinates agree.

The evaluated mesh owns the tangent UV set. Its identity travels with
the material row across page replacements and ray instance reordering.
A normal binding can reuse the authored frame on that UV set under
translation or positive axis scaling. Other charts, rotations, reflections
and singular scales use the mapped surface derivatives, with a reference
tangent for degenerate UVs. Visibility reconstruction uses screen-space
gradients. Traced shading and alpha coverage sample the resident base
level. For linear coverage the shader gathers four addressed alpha taps
and interpolates them with the original fractional texel coordinates.
This keeps hardware filtering from rounding a value across the cutoff.
Differences in hit coordinates and compressed texels can still change
coverage near a threshold.

Normal filtering can erase a narrow highlight or create a bright one
when the averaged normal points toward the specular peak. A traced
base-level sample can flicker as the camera moves. The
[moving highlight test](../tests/native/renderer/l4_direct.cpp) compares
both responses with shading each texel before averaging radiance.
Preserving that integrated response under minification remains open.

The [normal filtering comparison](https://github.com/tajemniktv/TajsEngine/issues/318)
uses the winning visibility triangle. Each minified normal binding uses
four quadrant centers with half-size gradients. Tangent frames, paint
weights, other material inputs and visibility stay at the pixel center.
TajsMaterials combines mapped directions after decoding and normalizing.
The variance trial adds `(1 - length) / length` to roughness to the fourth
power, clamped to the supported range, using the length of the mean of
those directions. A single short source vector cannot establish variance.

Four shaded samples uses fused lighting to average the four responses,
including environment lighting and the exported inputs to composition.
Single-normal guides use the mean direction and authored material
roughness. Later screen and ray passes still consume one guide per pixel.
Only opt-in views select the comparison shaders. Ordinary lighting and
normal guides compile without the comparison loop. The comparison adds
no cooked texture, material row or guide attachment.
Subpixel taps can themselves be minified, so the trial cannot resolve all
variation. Software primary rays retain resident-base sampling even
when comparing hemisphere corrections. Path Reference and secondary rays
keep their ordinary lookups.

The [height comparison](../engine/renderer/materials/relief.slang)
uses the same opt-in raster variants. It projects the view onto the
winning triangle and shifts both UV sets together before material and
normal-guide evaluation. It keeps the original gradients. A 32-step
search reads the resident height base. Both rays concentrate samples
near the top using quadratic depth spacing. Limited parallax interpolates
the crossing with bounded travel. Metric relief divides travel by the
view cosine and bisects the interval five times. The optional directional
query checks the recessed point against the same chart before applying
the sun contribution. The material lookup uses fused lighting to retain
the triangle derivatives. Geometric positions, coverage, motion, shadow
casters and secondary hits do not move. Thin ridges can fall between
samples. Crossing UV seams, losing height detail and moving the lookup
without moving geometry can all change the result.

**Connected relief** uses the sampled height to place a direct-light
receiver along the view ray. Light selection, range, cone and attenuation
use that point. With software shadows, an outward connection first
tests the height field up to the original plane or the emitter, whichever
comes first. A clear connection traces the full segment from the recessed
point, including the space below the plane. The [triangle test](../engine/renderer/transport/ray-query.slang)
ignores only a crossing matching the receiver row, plane and height UV.
Other triangles on the same placement can still block it.

This comparison assumes a locally planar, continuous chart. A mirrored
chart across a seam can look like a blocker. Coincident surfaces with
the same chart are indistinguishable. Use mesh displacement when the
connection crosses charts or when the silhouette or a shadow cast on
another surface needs to move. Shadows Off keeps
the lighting position and skips both blocker tests. Conventional maps
can hide another caster behind the plane, so the comparison requires
software shadows or Shadows Off. Camera-depth light lists and local
blocker masks cannot serve a recessed point. Lighting uses inline rays
and retains the directional visibility pass for ordinary receivers.
Indirect transport and picking still use the geometric hit.

For blended surfaces, [raster path primaries and shadow maps](../engine/renderer/materials/surface-eval.slang)
compare effective opacity against the high 24 bits of a hashed sample
scaled to `[0,1)`. The key combines pixel coordinates, source row,
primitive and sample index. Shadow maps use index zero for stable redraws.
Raster paths use the first sample index of the batch plus one. Paths
sharing that primary hit also share its coverage decision. Software rays
use their own ray, instance and source triangle keys. Ordinary camera
view layers composite straight alpha in order.

Sheen keeps the Charlie distribution and its 0.07 roughness floor.
[Surface evaluation](../engine/renderer/materials/pbr.slang) approximates
height-correlated Smith masking from the projected area of that distribution.
The [directional albedo table](../tools/validation/charlie_albedo.py)
integrates the reference lobe. Direct evaluation reserves the larger of
the view and light allocations for sheen. Environment lighting uses the
view allocation with diffuse incident lighting, an approximation for
directional sources. The path sampler draws Charlie half-vectors and
accounts for rejected directions.

By default, the base and coat shading normals on an exterior non-hair
surface face both the view and the geometric normal. The geometric normal
replaces a direction that fails either test. Rasterized closed primitives keep
their authored outward frame on interior views. This hemisphere check
can change abruptly at grazing angles. It does not reconstruct the
distribution of directions lost when averaging a normal map.

The [hemisphere comparison](https://github.com/tajemniktv/TajsEngine/issues/318#issuecomment-8264256529)
separates two steps on raster visibility triangles and software primary hits.

- At decode, the optional BC5 limit caps the radius of filtered signed XY
  at 254/255 before reconstructing positive Z and applying normal scale.
  It can move valid directions too. Signed XYZ bypasses this operation.
- After normal mapping and paint, the tilt option keeps the azimuth of a
  rejected direction. It rotates toward the geometric normal to the first
  point on the arc satisfying both closed hemispheres, adds 1/255 of the
  geometric normal and normalizes again. A missing tangent direction or
  nonpositive geometric view cosine retains the geometric fallback.
- The [view-independent comparison](https://github.com/tajemniktv/TajsEngine/issues/320)
  keeps an outward mapped normal for the oriented side. Only tangent and
  inward directions use the geometric normal. For an exterior hit, direct
  GGX reflection requires both directions above the geometric and shading
  horizons. A view below the mapped horizon can lose the entire lobe.
  Exchanging the directions on a fixed frame tests the bare response.
  It cannot establish energy balance under a different projected cosine.

The software primary pass packs the result into its existing guides.
Lighting rechecks the packed directions with the selected horizon rule.
Indirect passes may approximate the response using one guide. Secondary
intersections and Path Reference use the ordinary rule. These opt-in
approximations do not move a hit, change a geometric horizon or
establish a physically correct distribution.

Camera switches select contributions at the first receiver. A traced composable
reflection or probe still evaluates the secondary receiver's own lobes,
emission and analytic lighting. Incident environment remains a shared
input. Glossy hits follow the requested shadow policy even if the primary
receiver needs no shadow map. Probes always test direct visibility.
Screen estimates use the visible surface's lighting buffers. Their
receivers can still require direct lighting and shadow visibility when
the corresponding camera contributions are hidden. Occluded and
off-screen hits remain unavailable to these estimators.

Primary and secondary composable hits share the direct response and
approximate absorption through a slab. Both scale mesh-space
thickness by the thickness map's green channel and the cube root of the
absolute placement determinant. This is an approximation under nonuniform
scale. Screen and environment transmission evaluate both coat crossings
and sheen attenuation along the sampled direction. A zero-thickness sheet
transmits straight through. The glTF compatibility index zero supplies
reflection only. Traced volume paths use the actual distance between boundaries.
Both use the same RGB Beer attenuation for a given travel distance. A zero
attenuation distance disables absorption. Pure absorption blocks a black
channel at any positive distance. For collision sampling in participating
media, the [extinction calculation](../engine/renderer/transport/path-volume.slang)
uses the smallest positive normal binary32 transmission as a finite floor.

[Environment lighting](../engine/renderer/materials/environment-lighting.slang)
combines the same layers for a filtered source and the analytic hemisphere.
Their convolution estimates differ because the hemisphere has no texture
or prefiltered mip chain. Path transport samples incident radiance directly.

Primary visibility selects hardware rasterization or software camera rays.
Rasterization always uses the visibility buffer for opaque triangles,
including when a software primary request falls back to hardware.

For raster triangles the visibility buffer records the winning source row,
primitive and orientation. The material preview and lighting resolve that
winner using the same interpolation and gradients. Hard, filtered and
contact-hardening directional shadow maps use that same receiver in a
screen-space resolve. The receiver position and normal come from the same
homogeneous interpolation and explicit triangle derivatives as lighting.
Native raster interpolation can round those values differently. A small
change in projected position or bias can cross a shadow texel or depth
threshold and flip a hard-shadow sample. For matching exact surfaces,
check coverage and triangle IDs alongside scene-linear differences and an
unshadowed control. For different cuts, inspect
[changed coverage](DESIGN.md#expected-visual-differences) and
[shadow detail](DESIGN.md#checking-shadow-detail) separately. Points
and lines use a native depth-tested draw.
Post-depth occlusion requires a consuming geometry pass, depth prediction
or explicit measurement. With composable visibility-buffer shading and
frustum culling, the occlusion switch requests previous-depth prediction.
The current pyramid retests every candidate before conditional ordered replay.
Its first level stores the farthest depth of each 2×2 camera region. The
two-pixel guard on projected bounds makes finer levels redundant. Clamp
bounds in camera pixels before converting to pyramid coordinates and
retain partial edge cells at every reduction.
Transparent layers run after recovery. Graphics queue order protects the
previous pyramid independently of diagnostic readback. Direct visibility
streams reuse local geometry and upload a small address table. Only the
packed atlas path requires admission for new local geometry storage. Lighting evaluates the
material once outside the light loop. The planner specializes single-target
opaque visibility lighting when every material uses the isotropic substrate.
Scene publication flags additional lobes and optical interfaces. Those
scenes, receiver diagnostics and inline shadow rays keep the general shader.
Both compact variants use the common evaluator and BSDF. Masked paint is
already evaluated. The fused variant keeps the result in shader locals.
Only the split resolve stores the substrate, emission, ambient visibility,
world position, normals and flags in six 16-byte planes per pixel at full
precision. Lighting consumes that record without
reconstructing the winning triangle a second time. Its frame-local UAV
belongs to the view, is ordered across reads and writes, and retires on
resize or when inactive. Unsupported layouts and allocation denial retain
the fused resolve with a reported reason. No project profile selects pass
fusion. A path kernel evaluates its first hit inline or reads the shared
surface interaction. Path Reference owns its primary override independently.
Guides, scene publication, ray queries, history and display remain renderer
services. The same
[analytic sampler](../engine/renderer/emitters/direct-sampling.slang)
enumerates lights or selects weighted candidates for eligible receivers.
The receiver evaluates visibility, medium attenuation and scattering.

The [transport plan](../engine/renderer/frame/transport_plan.h) assigns
enabled camera contributions to evaluators. Today composable lighting or
full path integration owns the whole set. Environment illumination and
visibility enter the owned terms as inputs. Neither adds a second image.
A future partial path estimator needs disjoint ownership and a scheduled
producer and consumer for its partial result. Overlapping estimates require
one owner with an explicit combination rule. The frame checks coverage,
ownership, primary input and pass compatibility even on a cache hit.
Captures report the primary provider, requested and effective transport,
the Reference override and each term's owner separately.

Primary visibility identifies a receiver. Surface evaluation determines its
physical weights before contribution selection. Disabling a lobe removes
its outgoing energy without moving its share into another lobe. The
scene-linear image contains the following disjoint terms.

| Contribution | Ownership |
| --- | --- |
| Surface emission | Camera-visible self-emission. Unlit base color remains visible. Emission at a lighting source remains available to other receivers. |
| Direct diffuse and specular | Reflected analytic light, including the projected cosine and light visibility once. Glossy substrate, sheen, coat and the directional fiber response follow specular. |
| Visibility | Shadows Off gives analytic lights unit geometric visibility. With no eligible analytic response, the composable view skips receiver lists, shadow maps and visibility. |
| Indirect diffuse and specular | Each method owns one reflected share. Off removes the entire corresponding share, including environment fallback. |
| Transmission | Opposite-side diffuse and dielectric transport. A screen-refracting layer samples the opaque scene in place of its slab estimate. Coverage and depth ordering remain active. |
| Environment and background | The environment supplies incident radiance, including uncovered directions. The background controls camera misses independently. Either can use the same sky product. |
| Participating media | Camera and named volume transport, free flight, aerial perspective and fog. Material absorption along an optical path remains part of transmission. |

The frame plan resolves these choices before scheduling work. Raw material,
visibility and hit diagnostics can explicitly request their own inputs.
Reconstruction, exposure and display consume the composed result and never
supply lighting. Changing effective contributions invalidates radiance
history. Probe reuse depends on secondary shading inputs, independently of
camera emission and background.

Authored material occlusion attenuates ambient radiance at the shaded
surface, including secondary hits. It leaves emission and analytic direct
light intact. The optional visibility estimator attenuates only the
uncovered environment diffuse share. It has no work when environment
illumination or reflected diffuse is disabled.

**Diffuse indirect** uses the enabled environment for uncovered directions.
The probe method uses world-space lobes. The screen-space method instead
replaces the environment share covered by visible directions.
A valid black probe keeps its coverage. In a coverage diagnostic the three
channels describe screen, world and remaining environment. Each eligible
receiver has unit total coverage before tint and atmospheric attenuation.

Environment diffuse uses irradiance divided by π before material tint.
The built-in linear sky admits an exact cosine integral. Image-based
lighting can supply preconvolved spherical harmonics. The diffuse substrate applies both
the view and the mean incoming interface transmission.

For a plain HDR panorama the renderer keeps source radiance for visible sky
and transport misses. It projects texels by solid angle and convolves the
whole sphere for cosine diffuse and eight normalized GGX lobes. Longitude
wraps within each lobe. Constant fields share the source texture. Authored
image-based lighting retains its supplied mips and irradiance. The scene
holds the immutable source and filtered textures together and retires
both on replacement. Changing strength or orientation reuses those textures.

For sufficiently detailed HDR sources the filter separates concentrated
highlights before resampling. A bounded list retains each selected texel’s
native direction and excess RGB flux, ranked by solid angle times excess
peak channel. The convolved field retains the rest, including all unselected
texels. Publication folds the list back into the diffuse strip. Specular
shading integrates it against normalized GGX. Both specular terms fade together toward the original image
at the mirror endpoint. The list lives in the filtered allocation and its
count follows the same scene publication and lifetime.

Filtered specular radiance carries the incident field. The renderer weights
it once with a shared table of integrated single-scattering Smith GGX
responses for the two Schlick terms. View cosine and perceptual roughness
index the table independently of the environment source. This split
approximates the correlation between directional lighting and the BRDF.
The table also stores the normal-view anisotropic correction for both
terms. The correction fades with view cosine since it cannot represent
the full dependence on view azimuth. Single scattering omits paths that
reflect between microfacets.

**Specular indirect** defaults to Environment. Screen space and software rays
estimate the same substrate lobe independently. The material supplies its attenuated receiver response once. Composition replaces
the covered part of the existing environment term using tracer confidence.
For response R, hit radiance H, matching environment E and confidence c, the
change in scene-linear radiance is `R * c * (H - E)`. A black hit can remove
energy. Misses and skipped samples leave the uncovered share intact.
Direct light, emission, coat,
sheen and transmission retain their own contributions. Hair, anisotropy and
retroreflection keep their environment estimates.

Final retains the environment when a ray request lacks ray geometry
or a tracer lacks its receiver attachment. Raw hit output needs a tracer and defaults
to screen space when Final has no tracer. An unavailable raw tracer
cannot present environment lighting as a hit. Environment-only specular
diagnostics need the response but skip tracing.

[Secondary shading](../engine/renderer/indirect/secondary-radiance.slang)
owns outgoing radiance at a confirmed probe or reflection hit. It evaluates
the shared ray material, emission, direct lighting and environment. Probes
use a diffuse continuation for ordinary surfaces and always test light
visibility so cached values survive a change of view shadow method. Live
reflections honor the view's shadow and diffuse policies. Callers own ray
selection, miss handling, camera attenuation and coverage. Path integration
owns recursive sampling and never consumes these interactive estimates.

The indirect limit counts closest-hit queries. One probe cell needs 48.
While both sources compete, probes get half the whole cells, with a minimum
of one if it fits. Reflection candidates share all remaining slots using a
rotating pixel order. The limit excludes secondary shadow queries. Zero
removes this shared limit. Unchanged unjittered views retain reflection
pixels as the rotation advances. A changed camera, Scene, effective lighting,
traversal, diagnostic, slot allocation, shadow coverage or probe refresh
invalidates that reuse. Display exposure and inactive path or probe controls
leave retained hits intact. Temporal reconstruction never supplies lighting
samples.

Project settings control secondary hit processing. The cache belongs to
each view and starts disabled. Reuse still traces every requested hit.
It can substitute direct
radiance from the previous frame only when the Scene publication, enabled direct responses, surface,
side, position, barycentrics, outgoing direction and visibility policy match.
A reused result expires immediately. Collisions and allocation failures use
fresh shading. Reduced probe normal detail can omit a detail normal on a
plain dielectric probe hit. It keeps opacity, emission, layered materials
and glossy shading on their full paths. Neither option affects Path Reference.

Screen and ray ambient occlusion estimate visibility for reflected environment
diffuse only. The frame plan chooses the diffuse provider first. Probe or
screen gathering supplies its own visibility, so it skips the extra AO pass.
A fallback to environment diffuse can restore it. Direct light, transmission,
specular, emission and path transport remain independent. Material AO is a
separate authored input. The ambient visibility view can inspect either
estimator independently of the lighting configuration.

The first directional light consumes a dedicated visibility product.
Additional lights, including a second directional light, use the same local
shadow policy. Atlas capacity alone cannot establish that a ray is unnecessary.
The receiving surface owns the ray origin and normal. For finite emitters
the shadow segment ends before the emitter. Lighting owns the BSDF and map filtering.

Project settings select shadow maps or ray tracing independently of the
retained map filter. Directional maps use cascades. Hard, filtered and
contact-hardening modes select their receiver filter. Local maps use one
tap for hard shadows and a 3×3 filter for either filtered choice. The
resolved frame technique combines source and filter. Ray tracing and
disabled shadows have no effective map filter.

When the evaluated scene has no shadow-casting light, composable lighting
uses unit visibility. It requires no shadow maps or shadow rays. Other
ray consumers can still require the scene. The directional visibility
pass belongs only to the first directional light. Local shadows do not
depend on its depth or visibility products.

For eligible triangle views, a separate local shadow pass records one opaque
receiver blocker bit per scene light row after the first. The same row number
survives light-tree iteration and receiver-list overflow. Raster coverage and
visibility-buffer interpolation follow the lighting pass exactly. The mask
stores only occlusion, so tracing a conservative candidate cannot enable a
lighting lobe. The view owns a single R32G32_UINT target at internal resolution. Rows 1–32 use the
first word and 33–64 the second.
It is regenerated for each consuming frame, released through fence retirement
when inactive or resized, and has no history. Only covered pixels are consumed.

The frame planner selects inline queries for software primary visibility,
nontriangle scenes, instrumented shadow receivers, more
than 64 additional rows or denied mask storage. Admission retries on later
frames. Ordered view layers query their own receivers. When no local shadow
ray can be requested, neither the mask pass nor inline traversal is needed.
Other passes may still require ray data.

The shadow system owns per-view map storage. Scene publication assigns
local projections and tracks caster changes. Depth arrays and cascade
metadata are allocated on the first map request. Cached maps survive
temporary ray and diagnostic views, retaining pending updates. A change
in layer count retires the old atlas. A cancelled submission invalidates
the affected cache before reuse. A valid directional cascade can keep its
projection through a camera turn when its texel scale is unchanged and the
new receiver slice, including blend overlap and filter margin, fits entirely
inside it. Split and view metadata still follow the current camera.

**GPU shadow culling** is on by default for shadow maps. Each updated
directional map, cascade and local light slice tests caster bounds in its
own light projection. Off-camera geometry can cast shadows. Cached views
require no culling. A dirty local slice culls, clears and draws once
for the enclosing rectangle of changed pages. Indirect buffers have a 64 MiB budget per
renderer. Additional views draw all eligible casters directly. Capture
reports show the dirty, indirect and direct view counts.

The optional local shadow cache divides each 512 × 512 atlas slice into
64 × 64 texel pages. A caster edit invalidates pages under both its previous
and current bounds. Changes to atlas slots or projections invalidate the
whole atlas. When a publication exceeds the change journal, local shadow
tracking can still consume the old and new caster bounds directly. Unknown
bounds require a complete refresh. All pages stay resident.

The shadow limit counts dirty projection views per rendered frame. Zero
refreshes all. Charge the sun and its cascades first, then refresh at least
one waiting local slice. Reserve all dirty local projections before spending
any remaining slots on optional sun detail. Report any overrun. A budget enables page tracking
and prioritizes the oldest assigned light faces with deterministic ties.
With N stable dirty slices and k slots per frame, a face waits at most
ceil(N/k) − 1 eligible frames. Deferred slices cannot sample stale depths.
Suppress direct contributions from missing slices and report missing coverage.

Optional directional detail uses visible receiver bounds to request
world-aligned pages for the first sun. Reuse requires compatible depth,
projection, caster coverage and backing. Each update can refine at most two
pages after required work. Cascades supply visibility where detail is missing,
invalid or outside the page's guarded filter footprint.

A [receiver diagnostic](../engine/renderer/shadows/shadow_receiver.h) samples
one pixel and light inside the producing visibility and lighting passes.
It records the actual cascade or local slice, blend and finite or directional
ray interval. A map supplies no caster identity. The GPU any-hit path can
name one accepted blocker. A proxy or missing coverage can leave the result
incomplete. Ambiguous fragments and stale publications cannot name a caster.
The probe resolves after opaque and masked lighting. Ordered layers can
later change both the visible color and the picking ID. The capture host
reads the composited entity separately when these layers execute. Only
an explicitly instrumented frame allocates the receiver readback. On
a camera route that is the last draw, preserving the ordinary prefix.

For CPU diagnostics, [finite shadow queries](../engine/renderer/transport/shadow_segment.h)
check one published ray scene. A known opaque blocker is conclusive. A miss
is incomplete if the segment could cross missing or coarse geometry or an
unresolved alpha mask. Callers can pass a publication token to detect stale
queries. Physics uses its own collision shapes.

Screen-space diffuse gathers current opaque direct diffuse and emission.
It replaces covered directions and never reads its own result. Screen
reflections read pre-composition radiance. Shared surface shading selects
camera and source lobes from the same evaluated response. When camera
controls hide emission, direct lobes, transmission or diffuse environment
response, screen reflections can read a separate source with those terms
intact. It retains the slab approximation and authored occlusion. Ambient
visibility only attenuates eligible residual diffuse environment light.
Both sources exclude reconstruction and presentation.

Screen refraction transmits the visible opaque surface image. It respects
hidden surface emission on that image and cannot recover off-screen or
occluded surfaces. A tap without an opaque hit takes incident environment
radiance independently of camera background visibility. Camera-only sky
details never supply illumination. A path through glass instead evaluates
the next hit directly and can reach a hidden emitter.

Interactive paths apply the direct switches to analytic illumination at
the first surface. The first scattering event assigns subsequent paths to
reflected diffuse, reflected specular or transmission. Later vertices
integrate incident light without applying the camera lobe mask again.
Disabling a term leaves sampling densities and MIS weights consistent.
An excluded proposal may contribute zero. Analytic shadows apply along
the path. Mesh sampling and geometric continuation retain their physical
visibility. The path integrator owns sampling wherever a method is enabled,
so it never schedules the corresponding composable provider or residual AO.

Path Reference is a viewport or capture override. It enables every
contribution and uses independent camera rays, exhaustive analytic lighting
and native-resolution progressive radiance. Authored material and light
properties and spectral absorption remain applicable. The project owns a
separate reference target, seed, bounce limit, whole-sample batch size,
continuous viewport choice and mesh-light sampling choice. Selecting the
override projects those values before explicit capture overrides. Returning
to Final restores the interactive sampling controls. The raw mean bypasses
reconstruction, exposure
adaptation, adaptive budgets, interactive proposals and secondary caches.
Switching roles or primary providers discards pending and completed path
samples and timing feedback. A finite request cannot reuse a mean containing
more samples than its target. Display mapping leaves the linear result intact.

Provider constraints travel with the completed frame. Points and lines
require raster camera coverage and are absent from ray queries. A path
view that also needs oriented medium crossings is unavailable in that
case. Composable lighting reports unsupported volume media and approximate
slab transmission for authored optical interfaces. Its scene reflections
cover opaque isotropic substrates. Directional substrates and view layers
retain their environment response when enabled.

With at least two bounces, `mesh_light_sampling` can add one emissive
triangle sample to eligible reflection events in vacuum. A shared table
weights transformed area by emitted luminance. The shader converts its
discrete probability to solid angle and combines the two directions of
sampling with the power heuristic. Both use the same material coverage and
nearest-hit query. Media, transmission, coated emitters and environment
lighting retain continuation sampling. Changing the sampler restarts
accumulation.

**Direct light sampling** defaults to evaluating every eligible analytic
light. For more than eight light records, a reservoir can select a single
light connection from eight candidates at the first surface, including
after null interfaces. The selected connection still evaluates optical
boundaries and medium attenuation. A deterministic opaque blocker ends
a straight connection immediately. Blended coverage and transmission
retain ordered intersection handling. Reuse
proposes the previous winner plus seven fresh draws. The estimator accounts
for both proposals and re-evaluates radiance and visibility at the current
hit. Only the light index persists, in the private path history alpha
channel. Camera or scene edits discard it with the path history. This can
increase noise for small, strongly occluded or sharply specular sources.
Both primary-only methods use the complete list for subsequent bounces
and volume scattering events.

**Spatial reservoir** draws eight candidates at each opaque primary and
secondary hit in Final path lighting. It counts and selects lights in the
existing world-space tree at the receiving position. The estimator includes
the proposal probability and traces fresh visibility. A selection does
not persist to the next sample. Mesh emission keeps its separate MIS path.
Path Reference, thin or complex transport, media and scenes with point or
line geometry fall back to all lights. The frame plan exposes that choice
to project settings and captures. The optional tiled list for raster lighting
is a diagnostic control. Overflow falls back to the full tree for that tile.

A diagnostic variant can reproject a proposal index for an opaque raster
first hit in vacuum. It checks the previous surface and depth, motion and
scene revision. Only a complete single-sample frame can contribute. It
never imports previous radiance, visibility or weights. This experiment
stays off in projects, continuous accumulation and fixed references.

The [CPU caustic diagnostic](DEVELOPMENT.md#capture-and-compare) exports
a biased photon estimate separately from the rendered image. Its output
does not participate in direct lighting or path accumulation.

A finite target counts accumulated samples per pixel. The sampling rate
controls how many samples each pixel receives per rendered frame. The final
frame takes only the remaining samples.
Raster-assisted paths share one jittered first hit per batch, so raising the
batch size can reduce silhouette coverage at the same accumulated sample count.
Independent software camera rays sample each path separately.
Raster-assisted TajsPT reads filtered roughness from the guide and samples
metallic and base color again at the resident base. Under minification
even channels in one packed texture can describe different footprints.
The path reader requires full material residency. Changing streaming
budgets cannot resolve this discrepancy.

Hardware and software hits use one
[guide writer](../engine/renderer/frame/primary-targets.slang). It preserves
the full entity ID for picking, packs shading normal with roughness, and
stores the geometric plane separately for position reconstruction.
The frame graph selects the guide attachments read by consumers of
triangle visibility. With no guide demand the depth and identity draw
feeds lighting directly. Picking can recover the entity from the original
source row while that publication is current. Explicit auxiliary readback
requests retain normals and motion. The native point and line
tail and shared path or software interactions keep their matched
attachment layouts. Missing
vertex normals fall back to the triangle plane. Two-sided sheets orient
that plane toward the viewer. Procedural meshes with mixed winding use
authored outward normals for sidedness. Fiber scattering uses its strand
frame.

[Temporal guides](../engine/renderer/reconstruction/temporal-guides.slang)
use render resolution, forward device depth with 1 reserved for clear,
signed world normals and scene-linear color at unit pre-exposure. Motion XY
maps current to previous top-left UV and includes both projection jitters.
Z predicts previous device depth. W marks a valid projection. Each consumer
must still reject disocclusion and incompatible histories for its own view.

FSR upscaling and frame generation inputs are independent. Both require
perspective composable lighting. Native-resolution presentation can supply
generation inputs without an upscaler. Path history can contain multiple samples and its private alpha can hold
light proposals. It supplies no reactive mask. Path transport, raw reference and
diagnostics bypass both presentation stages.

Optional eye adaptation meters resolved Final lighting before overlays.
Each view trims the darkest 5% and brightest 10% of a center-weighted log
luminance histogram. A uniform 30 cd/m² field maps to middle gray before
display compensation. Half-lives govern adaptation to light and shade, with
a slower response and adjustable loss of color at low luminance. Camera cuts
start a fresh meter. Motion preserves it. This display pass needs neither
depth nor motion vectors and leaves scene-linear captures, accumulation,
diagnostic views and Path Reference independent of the meter.

### View and device lifetime

[Renderer](../engine/renderer/) owns image production. Views sharing a device
can share immutable geometry and textures. Each view needs its own targets
and accumulation history because cameras, sizes and sample counts can differ.

Frame targets belong to one view at its current resolution. Resize creates
camera depth and the display preview. The plan selects additional color
targets, surface guides and receiver attachments. Active targets persist
across compatible frames. Disabling their last producer replaces sampled
descriptors with typed null views. Earlier submissions retain their own
descriptor snapshots and resources through fence retirement. A newly
allocated target cannot inherit history from a disabled provider.

#### Cache ownership

A cache hit requires both compatible inputs and a published result. The
direct queue can consume earlier writes in order before fence retirement.
Canceling a recording leaves its diagnostic plan inspectable, but withdraws
its preview and readbacks. The next recording resets dependent view histories
and probe stamps. Independent map and sky owners reject interrupted writes.
Storage can outlive valid data. Scratch buffers never authorize a cache hit.

| Owner and scope | Valid data | Retention and invalidation |
| --- | --- | --- |
| [RenderResources](../engine/renderer/geometry/render_resources.h) per device | Immutable meshes, texture and mip streams, environments, ray and visibility atlases with matching sources, layout and sampling policy | Views hold published generations. Prune expired weak entries. Drop unclaimed build tickets and reject stale results. |
| Device pipeline caches and view pipeline jobs | Compiled state for the shader set and variant | Share published pipelines for the resource pool lifetime. The requesting view owns pending work, failures and retries. |
| Geometry selection per view | Displacement, LODs, clusters and pages from the current source, transform and selection inputs | Discard unseen source entries. Keep pinned coverage and admit refinements within the page budget. Replacing source geometry replaces its derived data. |
| RenderScene and RayScene per view | Current placements, materials, lights, draw batches, acceleration and path sampling tables | Hold the current publication. Refit compatible topology and rebuild incompatible geometry. Pack requested emitter, grid and spectrum tables on demand. A retained superset serves a smaller request until geometry or materials change. Readers that outrun the bounded World change history refresh fully. |
| Surface history and depth prediction per view | Previous surface transforms or poses by stable key. Prediction requires the immediately preceding completed compatible visibility frame. | Replace poses on a surface frame. Reject changed identities and incompatible poses. Discard history on cuts or resize. Missing depth evidence disables prediction. |
| ShadowSystem per view | Assigned projections, matching caster coverage and valid map pages | Keep maps across inactive frames. Dirty affected pages on caster or projection changes and replace resized atlases. |
| GpuAtmosphere per view | Medium tables, directional sky and filtered lighting for the evaluated sky recipe | Retain the latest set. Rebuild changed inputs. Only continuous interactive playback may lag the filtered lighting by up to three updates. |
| DiffuseProbes per view | World cell stamps, spacing, radius and known lighting coverage | Admit the atlas on first use and retain it across idle frames. Scroll overlapping cells in two neighborhoods. Replace the least recently used neighborhood. Invalidate influenced cells or refresh fully on unknown reach or changed shading. |
| Reflection scheduling per view | Previously sampled slots in a stable unjittered view | Rotate through the retained target. Reject changed inputs, allocation, unsettled lighting or an intervening incompatible frame. |
| SecondaryCache per view | Exact secondary direct response for matching hit, bias, visibility and publication | Read only the previous bank. Never reinsert reused answers. Drop both banks on disable, layout change or history reset. |
| ViewHistory and FSR per view | Reprojectable color and guides for the same unjittered projection, clip range and effective lighting | Keep provider storage while compatible. Reject discontinuities, provider changes, changed shadow coverage or probe updates. Ordinary camera motion uses reprojection and per-pixel rejection. |
| ViewHistory path accumulation per view | Completed samples for a fixed scene, camera, medium, contribution selection and estimator | Keep the latest batch across idle frames. Restart on changed inputs. Only light proposal reprojection may carry a validated proposal through motion for one frame independently of radiance. |
| EyeAdaptation per view | Exposure from the preceding metered frame | Keep one meter through motion. Reset on bypass or a surface history cut. |
| Nested GPU timestamps per renderer frame slot | A written query prefix resolves on the recording list. Its submission must retire successfully and each child must lie within its stage. | Allocate on demand, retain through retirement and release on slot reuse with detail disabled. Store only values in completed history. Detailed frames are excluded from adaptive path timing feedback. |
| Completion diagnostics per view and process | Terminal submission records with explicit status and frame identity | Evict oldest records at capacity. Only successful matching measurements may feed scheduling decisions. |

#### Full-frame path updates

Visible composable views keep rendering after temporal and probe convergence.
TajsPT integrates every pixel at the configured render resolution in one
scene recording per update. It traces 1–32 whole samples per pixel, limited
by the remaining accumulation target. Depth is independent (1–64 bounces).
The editor and standalone player submit this work with the rest of the frame.
Large workloads can stall interaction. No timing controller reduces work.
Across frames the view retains accumulated radiance until invalidated.

Finite path views stop at their sample budget until an edit or camera change
requires another frame. UI-only redraws reuse the completed image and do not
count toward the viewport's frame rate or advance scene history.
After resize the host must query the replacement preview. Retain resources
referenced by already submitted work until the graphics fence completes,
even if the view closes or the caller abandons an export.

[Publication diagnostics](../engine/core/diagnostics/publication.h) follow
a request by World, view, source revision and request ID. A pending preview
keeps the previous accepted key on frames that still display it. Ordinary
scene publications use the renderer's ID as the view key. Join a recorded
frame to its command recording, submission and fence through the frame
summary. Play updates report the simulation instance and fixed tick interval
separately from recording, UI redraw and presentation.

The recorder preserves the last accepted, completed and failed operations
and up to 16 pending operations for device-removal reports. This record
survives ordinary history wrap. Evictions and dropped staging events limit
what can be reconstructed. A pending fence provides no GPU duration.

#### Device residency

One [residency manager](../engine/graphics/diagnostics/resource_events.cpp)
per native D3D12 device serializes admission through allocation. All wrappers
share its [policy and counters](../engine/graphics/memory/gpu_memory.h).
Graphics decides whether the backing fits. Each consumer decides which
substitutes are valid and when a replacement is ready to publish.

| Constraint | Charge | Behavior |
| --- | --- | --- |
| Physical backing limit | Pooled blocks including slack, committed allocations and explicit sparse texture heaps across both memory segments | Count each heap once. A placement in existing space adds no backing. |
| Subsystem hard ceiling | Live allocation ranges attributed to the creating subsystem | Applies even to required inputs and placements in existing blocks. Views and descriptors that reuse a resource add no range. |
| Subsystem soft target | Unused portion of the target up to the hard ceiling | Protect it from lower-priority optional growth and from equal-priority growth that would exceed the requester's own target. Required work can use this space. |
| Streaming allocation limit | Optional mesh page ranges including pinned roots and material mip promotions including mapped tiles | Additional shared range ceiling. Required mesh and texture inputs, ray products, shadows and staging still count toward their respective subsystem and device totals. |

Editor Settings uses MiB. Zero disables the corresponding override. Higher
priority numbers win. Lowering a ceiling restricts new allocations. Existing
readers keep their backing. Replacements must fit alongside old generations.
Pending retirement is a subset of live ranges, counted once across command
slots and views through final release. An outstanding hold on a virtual
texture includes tiles added before the last hold clears.

D3D12MA uses a preferred pool block size of 16 MiB. Under a tight ceiling,
try an actual placement before opening a dedicated allocation of the required
size. Render targets and depth resources use dedicated, zero-initialized
allocations because a history descriptor can be read before the first
producer pass. [Optional allocations](../engine/graphics/memory/admission.h)
try compatible ranges before growing within the caller's allowance and
device headroom. The native resource retains its allocation and allocator.
The manager holds a weak allocator reference to avoid a COM cycle.

DXGI reports process video-memory usage and budget by segment on adapter
node 0. It overlaps managed backing and includes external costs such as
swap-chain buffers, descriptor heaps, vendor resources and driver overhead.
Compare these figures separately. The physical backing limit controls
managed allocations only. It cannot cap process usage or guarantee residency
in local VRAM.

Interactive readers sharing RenderResources reuse compatible pages and mips.
[Outstanding requests](../engine/graphics/memory/residency.h) compete across
the device by subsystem priority, then by viewport focus. A subsystem ceiling
can prompt other views of that subsystem to yield. It cannot free capacity by
evicting another subsystem. On subsequent frame preparation, readers yield
exclusive refinements, keep required coverage and retry. Upload completion
checks for a remaining reader before publication. A queued draw can delay
the handoff. [Graphics](../engine/graphics/d3d12/device.cpp) collects
completed copies on frame admission and while polling for completion.
An abandoned upload can release its staging and destination even if no
further uploads are submitted.

The [editor](../editor/editor.cpp) withdraws a Scene view's requests when
its tab becomes inactive or its window is minimized. It releases the render
view early if its streaming allocations could help a waiting reader.
Otherwise it allows five seconds for a quick return. Camera and simulation
state survive the release. Queued work retains its own references until
completion. If extracting a Scene fails while recording, the next idle
planning step withdraws the failed view's demand. The last preview remains
available. Publishing a valid Scene lets the view request detail again.

[Ray uploads](../engine/renderer/geometry/render_resources.cpp) and
[GPU BVH builds](../engine/renderer/transport/gpu_bvh.cpp) use required
buffers. [Local shadow maps](../engine/renderer/shadows/local_shadow_maps.cpp)
and base [directional cascades](../engine/renderer/shadows/directional_cascades.cpp)
use required depth arrays. The extra directional detail layer is optional.
Replacing a resident local atlas prepares the new array before publishing
the new light layout. A denied allocation leaves the old layout usable.
Admission is per allocation. A frame has no advance reservation covering
an entire ray build, target resize, shadow update and streaming requests.

When budget data is missing, attempt allocation within the caller's growth
limit. A denied depth pyramid disables occlusion for that frame. Shadow
culling can use a smaller indirect buffer and draw the remaining views
directly. Both paths retry on demand. In the editor, a denied required
Scene allocation during preparation or recording marks that viewport failed
and offers Retry. A failed recording is canceled so other windows can
continue. A rejected resize can still display the prior image while the
renderer exposes a valid preview. Device removal follows device recovery.

### Capture and units

Interactive views can accumulate continuously. A frozen export uses
[finite refinement](../engine/renderer/frame/capture_refinement.h). Check progress
after each completed frame. Path transport must reach the requested sample count.
Other outputs may need temporal history or probes to settle.

#### Matched Edit captures

[Compare renderers](../editor/workspace_experiment.cpp) freezes an Edit
viewport when the dialog opens. The [editor](../editor/editor.cpp) retains
the working catalog, camera and lens, local hides, clip positions, sky clock,
particle time, resolution and render intent. In source context the comparison
uses the same mounted Scene as the editor. An edit or Undo made during capture
cannot replace that snapshot. Play and Simulate Worlds are outside this workflow.

The [preserver](../tools/capture/experiment_inputs.cpp) encodes the reachable
native assets and their bulk objects, including required import archives.
Engine Content is an explicit dependency checked by identity and digest.
It reopens the staged inputs before publishing the directory. A separate
headless process uses [the same run path](../tools/capture/experiment.cpp)
as a command-line replay. Both variants read one evaluated World. They use
separate histories, Composable lighting, native pixel centers, full source
meshes and mip chains. The camera determines the terrain cut. Each diagnostic
is a separate draw. A publication change, missing cell or unavailable full
detail prevents publication of a matched set.

[Comparison](../tools/capture/experiment_comparison.cpp) counts coverage and
64-bit entity ID disagreements separately. Lighting compares scene-linear RGB
over the entire image. Linear depth in meters and surface diagnostics compare
only common foreground IDs. A matching entity can still cover different
primitives. The optional triangle ID comparison counts row differences
and triangle changes within a row separately on that same population.
Its PFM stores the one-based section row and the low and high 16 bits of
the section-local triangle index. The viewer shows both indices from zero.
Rows refer to the current publication.

Numeric differences use the largest absolute channel difference at each
pixel. RMS averages its square over the included pixels before taking the
square root. Incompatible surface populations, missing producers and
empty intersections have explicit statuses. Neither variant supplies an
independent correctness reference.

This is a local quick comparison. It does not create an authored Experiment
asset, a benchmark or a persistent Lab layout. See
[Compare renderers](DEVELOPMENT.md#compare-renderers) for the controls,
artifact layout and replay command.

#### Units

Use meters for world distances and seconds for physical rates. Mesh scale is
dimensionless. Directional illuminance uses lux, point and spot intensity use
candela, and surface emission uses linear RGB luminance in cd/m².
Display exposure changes how the image is viewed. Compare scene-linear captures
before exposure when investigating lighting or material differences.

See [Development](DEVELOPMENT.md#capture-and-compare) for a repeatable capture.
