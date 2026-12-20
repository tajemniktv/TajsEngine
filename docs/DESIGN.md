# TajsEngine design

Taj's Engine is a personal graphics research engine and editor. The central
research goal is real-time global illumination that approaches a converged
path-traced image on a Radeon RX 5700 XT, including while the camera and world
move. The editor is part of the product. Creating a world, changing it, walking
through it and finding out why a pixel looks wrong should all be enjoyable.

This page defines **what the engine should do**, the vocabulary for discussing
it and the decisions that implementations must preserve. Start here when a
change crosses systems or introduces a new concept. [Architecture](ARCHITECTURE.md)
explains how the current engine works and where it has limits.
[Development](DEVELOPMENT.md) covers procedures. Tests and measurements establish
what works for a particular revision and workload.

| Find | Start here |
| --- | --- |
| Product priorities and dependencies | [Direction](#direction) · [System map](#system-map) |
| What a name means | [Vocabulary](#vocabulary) |
| What must stay true across systems | [Shared contracts](#shared-contracts) |
| What happens to an edit | [Projects and assets](#projects-and-assets) · [Scenes and Worlds](#scenes-and-worlds) · [Authoring and Play](#authoring-and-play) |
| Who owns time, poses, terrain, audio or behavior | [Simulation and other domains](#simulation-and-other-domains) |
| Who decides what gets drawn | [Rendering](#rendering) · [TajsGeometry](#tajsgeometry) · [TajsMaterials](#tajsmaterials) · [Light transport](#light-transport) |
| What a change affects | [Settings](#settings-and-effective-behavior) · [Execution ownership](#execution-ownership) · [Invalidation](#what-changes-invalidate) |
| How to judge a result | [Qualification](#qualification) · [Design checks](#design-checks) |
| Which choices remain unsettled | [Open and deferred work](#open-and-deferred-work) |

A **contract** is a required guarantee. A **direction** names a destination
whose implementation can evolve. **Open** identifies a choice still to make.
**Research** identifies a hypothesis worth testing. A design decision says
nothing by itself about availability, correctness or suitability as a default.

When sources disagree, use this page for intent and check current behavior
against code and tests. Record a gap when they differ. Earlier discussions,
research notes, experiments in TajsGodot and closed issues are context.
Changing an existing guarantee calls for an explicit design decision.

## Direction

- **Author first.** Create a project, import or make assets, assemble a Scene,
  edit a linked source in context, undo, save, reopen and try unsaved changes in
  Play. Prioritize this loop over standalone packaging. Shipping a game or a
  commercial engine is outside the present goal.
- **Make experiments comparable.** Let people and agents change one meaningful
  method, inspect its actual inputs, see the result and explain the cost.
  Establish physical baselines, improve execution while preserving the answer,
  then evaluate approximations against a declared error and time budget.
- **Share foundations.** A new reader of an existing surface, light or asset
  should be able to request what it needs without reconstructing a private
  version of the world. Share definitions first, computation when the question
  matches and storage when interpretation and lifetime permit it.
- **Keep the target concrete.** Design for Windows 11 x64, C++23, Direct3D 12
  with the Agility SDK, Slang, a Ryzen 7 5800X (Zen 3) and an 8 GB RX 5700 XT
  (RDNA1). Use capability checks. The baseline must work without dedicated ray
  hardware or mesh shaders. Other devices, APIs and engines can inform research.
  They carry no general compatibility promise.
- **Keep native data evolvable.** Native formats may break. Preserve project
  data and transaction safety. When a format change would strand TajsEngineLab,
  upgrade that project explicitly and update checked-in fixtures. Avoid a
  general chain of legacy readers.

## System map

Use these layers to locate responsibilities. A layer can span several modules.
A workflow can use several layers directly. The table implies neither a library
per row nor a requirement to build everything in order.

| Layer | Responsibility | Question to answer |
| --- | --- | --- |
| S0 · Models | Mathematics, machine behavior, physical models, information and change | What is being represented and what constitutes an error? |
| S1 · Contracts | Units, coordinate frames, time, identity, ownership, consistency and validity | What can a caller rely on? |
| S2 · Primitives | Values, math, containers, memory, tasks, synchronization, encoding and diagnostics | What mechanism has the same meaning for many owners? |
| S3 · Infrastructure | Platform, graphics, storage, asset processing, ECS, documents, streaming, tests | How is work executed and data published safely? |
| S4 · Domain foundations | Geometry, materials, texture signals, spatial queries, cameras, lights, poses, shapes and fields | What is the meaning of a surface, sample or query? |
| S5 · Systems | Rendering, simulation, animation, audio, terrain, navigation and effects | How do algorithms consume those meanings? |
| S6 · World orchestration | Sessions, evaluation, clocks, cells, environment and Play isolation | Which state belongs together now? |
| S7 · Authoring | Workspace, documents, inspectors, viewport tools and previews | Who can inspect and change that state? |
| S8 · Workflows | Import, edit, play, validate, optimize and deliver | Can the author accomplish the intended task? |

**Ownership follows the decision.** Core supplies mechanisms. The domain
defines valid inputs and substitutions. The owner of live state accepts or
rejects results. Graphics owns device operations, submission and physical
lifetime. Platform owns native windows, input and OS integration. Runtime is
part of the engine. Application composes services and hosts commands. Editor
owns interaction, workspace and presentation. Engine operations must work
without editor or capture state.

For example, a worker can finish a navigation build, but only the requesting
World can say whether the result still applies. A graphics allocator knows
whether bytes fit. TajsGeometry knows whether those bytes provide adequate
surface coverage. A query specifies whether that coverage is acceptable.

**Dependencies form a graph.** Distinguish containment, prerequisites, data
flow, ownership and evidence. Record what a change invalidates. A GPU request
in one frame can influence residency in a later frame without making either
frame wait for its own result. Graph-based authoring tools may share typed
connections, validation, diagnostics and undo. Each domain defines its own
legal graphs and evaluation semantics.

## Vocabulary

Use these terms in new design discussions, interfaces, diagnostics and user
documentation. Existing filenames, command flags and implementation types can
retain historical names until changed deliberately.

### Authored and live state

| Term | Meaning |
| --- | --- |
| **Project** | The authoring boundary for content roots, catalog, project settings and optional startup Scene. |
| **Catalog** | The authoritative inventory of persistent assets, paths, references, revisions and dependencies in a project. |
| **Asset** | A persistently identified item. A path locates it. A rename or move preserves its identity. |
| **Scene** | One reusable authored hierarchy. Startup, independently openable and linked are roles of the same asset. Level, Composition, prefab and Blueprint do not name separate native hierarchy types. |
| **Document / draft / view** | A document owns editable state and history. Its draft contains the working changes. A view presents that state with its own interaction and display choices. |
| **Entity / component** | An entity is an object in a hierarchy. Components give it data and capabilities. An object in the UI refers to an entity, with no second actor hierarchy. |
| **Placement / linked instance** | A placement locates a use of an asset. A linked Scene instance is a placement with a source Scene and local overrides. Two uses of one source remain distinct. |
| **Material instance** | An asset that inherits a material or another material instance and overrides selected properties. Its inheritance chain is independent of Scene placement. |
| **World** | Live state for one independent session. Nested Scenes and loaded cells participate in their containing World. A World is internal execution state. |
| **Play / PIE** | Play-in-Editor starts an isolated live session from the chosen authored state, including unsaved edits. Stop discards simulation changes. |
| **Viewport / camera** | A viewport is a view onto a World. Its navigation camera can be independent of an authored Camera component. |
| **Cell** | A spatial unit of world membership or streaming. An author need not split a Scene along cell boundaries. |

### Data and execution

| Term | Meaning |
| --- | --- |
| **Identity / revision** | Identity says which thing. Revision says which state of that thing. A revision is meaningful within its owner and lifetime. |
| **Owner** | The authority that can accept a change and publish the result. A worker or device performing computation does not thereby acquire that authority. |
| **Handle / generation** | A handle locates a live object in a particular owner. A generation distinguishes reuse of a slot. Persist durable IDs and resolve them in the destination. |
| **Source / provenance** | Name the source boundary, such as a file, imported primitive or evaluated mesh. Provenance records the derivation and any lost correspondence. |
| **Cook / product / DDC** | Cooking derives a usable representation. A product is a named result with dependencies. The derived data cache stores regenerable results. |
| **Snapshot / publication** | A snapshot is a coherent, immutable observation of state. Publication makes a complete version available to its readers. A delta requires a known baseline. |
| **FramePlan / render graph** | The plan identifies required products and effective providers. The render graph orders the work and manages execution dependencies. |
| **Consumer / reader / provider** | A consumer asks for a result. A reader uses a particular product. A provider implements the method that produces it. One system can play several roles. |
| **Demand / admission / residency** | Demand states what readers want. Admission decides what can be funded. Residency describes the backing available for use. A request or pending upload proves neither availability nor use. |
| **Retirement** | A superseded resource remains protected until its final readers and submitted work are finished. A logical eviction can precede physical release. |
| **Requested / effective** | Requested records intent. Effective identifies the resolved behavior and the reason for any difference. Execution evidence shows what actually ran. |

### Geometry and image formation

| Term | Meaning |
| --- | --- |
| **Evaluated surface** | A placed section at a specified World revision and pose, including its material binding and applicable deformation. |
| **Representation** | A physical form serving a reader, such as indexed streams, cluster pages, ray acceleration input or a collision shape. |
| **Cluster / page / cut** | A cluster groups geometry for processing. A page groups data for transfer and residency. A cut selects hierarchy elements that together represent the required surface. |
| **LOD / residency / winner** | Level of detail describes a representation's fidelity. Resident alternatives are available to choose from. The winner is the representation that actually supplied a sample. |
| **Correspondence** | The mapping between a result and a named input. Object identity, section identity and a known original face are distinct claims. |
| **Exact / approximate / incomplete** | Exact names a reference and its numeric conventions. Approximate permits stated error. Incomplete means required coverage or evidence is missing. A proven miss differs from an unknown answer. |
| **Coverage / visibility / transmittance** | Coverage decides participation at a sample. Visibility asks whether a connection is blocked. Transmittance measures how much passes along it. |
| **Signal / binding / resident view** | A signal is a typed property. A binding supplies its producer and mapping. A resident texture view exposes available levels of a particular cooked product. |
| **Contribution / estimator / output** | A contribution is a physical term. An estimator computes it. An output exposes a result for viewing or measurement. |
| **Baseline / reference / qualified** | A baseline is a named comparison. A reference supplies an expected answer within stated limits. Qualified describes a tested claim for a specified scope. |

## Shared contracts

### Coordinates, numbers and physical meaning

- Use metres for distance, seconds for time, kilograms for mass and dimensionless
  scale. State angle units at boundaries. The native camera uses a left-handed
  frame with +X right, +Y up and +Z forward at zero rotation. With row vectors,
  compose `local × parentWorld` and `world × view × projection`. Specify the
  memory layout separately from the mathematical convention.
- Identify the space and origin of every position, direction, normal, bound and
  ray endpoint. Convert source units, axes, winding and tangent handedness
  together, once at a defined boundary. Transform normals by the inverse
  transpose of the linear transform when invertible. Handle reflection,
  singular transforms, degenerate triangles and missing attributes explicitly.
- At a projection boundary state the viewport, sample center, jitter, clipping
  and depth convention. The native camera maps near to 0 and far to 1 in
  normalized device depth. An infinite perspective far plane approaches 1.
  Compare physical depth in a common space. Screen depth, view-axis distance
  and ray length are different quantities.
- Bounds used to reject work must contain the relevant evaluated geometry,
  including deformation. Validate finite values, indices and ranges before
  publication. Distinguish conservative bounds from tight bounds. Specify
  precision, conditioning, quantization and absolute or relative tolerances in
  the units of the claim. A universal epsilon cannot describe all these cases.
- Preserve small local detail through hierarchy evaluation and large world
  handoffs. A view may choose a relative origin without moving another view's
  World. Pair history with the corresponding prior pose, camera and origin.
  The storage precision and origin strategy for large worlds remain open.
- State the physical quantity and color interpretation at every conversion.
  Directional illuminance uses lux, point and spot intensity use candela,
  surface emission uses luminance in cd/m². Keep scene-linear lighting,
  texture transfer, exposure, tone mapping and display encoding distinct.

### Time, authority and change

A saved asset revision, draft edit, World revision, simulation tick, render
sample, presentation and GPU completion fence answer different questions.
One tick can feed many views. A view can skip publications or redraw without a
tick. A submitted frame can outlive its view.

1. The owner captures immutable inputs, their identities and revisions, the
   relevant time and the intended destination. State the work and memory limits.
2. Background work can be canceled, delayed or superseded. The owner validates
   the destination, input generations and current request before publication.
   Completion order cannot choose simulation order or overwrite a later edit.
3. Publish a coherent replacement. Keep the prior usable version where allowed,
   or report the result as pending, degraded or unavailable. Never describe old
   data as current. A failed operation leaves unrelated edits intact.
4. Invalidate affected products using old and new influence, including removals.
   If a reader missed a revision or cannot establish what changed, rebuild or
   reset the affected state conservatively. Preserve unrelated valid work.
5. Protect every reader through its final use, including uploads and work on
   other queues. Cancellation, a closed tab and Stop have to obey the same rule.

Keep interaction, simulation, rendering and background preparation responsive
through the entire operation. Moving decoding to a worker still leaves indexing,
publication, pipeline creation and upload costs to account for. Bound queues
and scratch space. Explain waits at genuine conflicts. A slow import must allow
unrelated documents to remain usable.

### Resources and caches

Each persistent product has one owner. Specify its key, inputs and revisions,
readers, validity domain, error allowance, invalidation triggers, byte budget,
eviction order, fallback and retirement condition. An address or descriptor
index is insufficient identity.

Combine active demand across views and domains before deciding what shared
backing to release. Protect mandatory inputs. Prefer reuse when compatible.
A disabled method stops generating exclusive work and releases exclusive
resources after safe retirement. A retained shared product must identify its
remaining reader. Explicit spare capacity needs a named budget and release rule.

Report requested and resident payload separately from physical allocations,
heap backing, transient staging, outstanding generations and device usage.
Count shared backing once. Include old and new allocations at replacement
peak. An eviction pending retirement can still occupy those bytes. Account for
CPU source retention, worker scratch and disk caches separately. Budget denial
must lead to a defined result, including under simultaneous demand from several
views.

## Projects and assets

The Content Browser, importers, commands and editors use one project inventory.
Create, rename, move, delete and reference by stable identity. Folders and
filtered views show the same hierarchy. Moving an asset preserves references.
A missing startup Scene must leave the project openable for repair. Never
silently choose another startup asset.

**Import is a conversion with evidence.** Preserve source provenance and the
information needed to reproduce supported products. Handle glTF/GLB, FBX,
OBJ and other adapters through explicit source conventions. Identify the
evaluated input when a tool such as Blender has already applied modifiers or
baked data. Report approximations, generated attributes, unsupported features
and discarded relationships. A successful decode alone cannot establish
correct transforms, normals, animation, materials or placement.

Validate staged assets and dependencies before committing. Reimport matches
source members deliberately, preserves stable identities for continuing
members and distinguishes replacement from local overrides. Ambiguous matches,
removed members and conflicting hierarchy edits need an explicit outcome.
Reusing an asset ID cannot certify unchanged topology or face order.

Keep original data, authored changes and derived products separate. A
regenerable cache may be cleared without deleting source content, material
overrides or Scenes. Key a cook by the relevant source contents, interpretation,
settings and builder version. Storage layout, compression and deduplication
must preserve the same authoring behavior.

Save, Undo and Redo follow the edited document and affected assets across all
views. Validate references and revisions together. A failed save must leave
a recoverable project and a clear dirty state. Closing a tab should release
the view without forcing loss of the draft. Resolve outstanding changes
explicitly when closing the owning document or project.

## Scenes and Worlds

An author can open a lamp Scene alone, link it twice into a room and place that
room in Campus. The same Scene may also be selected for startup. Folder, size
and root count do not determine its role.

- Identify a linked member through its placement and ordered source path.
  Keep local overrides on the placement. **Edit Source in Context** targets
  the shared source while showing its surroundings. Detaching creates local
  editable content. Detect cycles, missing links and identity collisions.
- **TajsECS** supplies live entities and typed components. The entity hierarchy
  owns placement. Evaluate parents before children and validate reparenting
  before changing relationships. A mesh, light and camera can share an entity.
  Use a child for independent placement. Keep geometry pivots with the asset.
- A containing World owns evaluation, simulation and active selections.
  Nested Scenes supply content without automatically replacing the active
  camera, environment, clock or simulation. A preview or Play session can own
  an independent World.
- Support one continuous editable world. Keep cell selection, object visibility,
  geometric detail and physical residency distinct. Declare which region,
  layers, lights and off-camera objects a query requires. Moving a camera can
  change visible detail without changing the source. Missing cells can make a
  shadow or ray query incomplete. Exact partitioning and regional LOD remain open.

### Simulation and other domains

| Domain | Direction and shared boundary |
| --- | --- |
| Animation and deformation | Evaluate a pose for a specified time and placement. Share it across bounds, raster, rays and tools. Keep prior positions only across a valid correspondence. Skinning, morphing, cloth and particles must declare how they affect bounds and history. |
| Physics and navigation | Use the same entities, spaces, terrain and time. Give collision shapes and traversability their own derivation and validity. Camera detail changes alone cannot change collision. Validate delayed builds against the live World. |
| Terrain and foliage | Treat terrain as an ordinary editable Scene object. Sculpting, paint, holes, collision and streaming must agree on the edit. Preserve scatter recipes and placement identity through batching, shadow selection and queries. |
| Environment | Own atmosphere, time of day, sun and moon. An authored Directional Light contributes independently. Separate visible sky from illumination and reflection products. Update dependent caches when inputs change. |
| Audio | Follow live listeners, sources, transforms and session lifetime. Isolate preview and Play. Spatialization, acoustic queries, mixing and authoring depth remain open. |
| Input and behavior | Route input through the active context. Keep simulation actions distinct from editor gestures. Attach behavior through typed components with inspectable properties and explicit references. |
| Procedural worlds and effects | Preserve recipe inputs, seeds where relevant, time and dependencies. Water, weather, fluid models and the breadth of gameplay systems remain open. |

**Scripting direction.** Readable, diffable text owns the program. A visual
editor may edit a supported subset of that same program. Preserve unsupported
text or decline the edit with a diagnostic. Keep editor-time execution explicit.
Language, runtime and visual coverage are open. A useful first example is a
streetlamp with editable intensity and an on/off event shared by the Inspector,
text editor and Play.

## Authoring and Play

**TajsUI** owns consistent behavior for controls, menus, popups, docking and
detached windows. Share focus, pointer capture, drag thresholds, drop validation,
cancellation, keyboard navigation and accessible state. Keep item identity
through filtering and multi-selection. A gesture that previews many changes
should commit one undoable edit or restore its starting state. Exercise the
same production widgets in the Gallery, including disabled, mixed, error and
cross-window states.

- Make project discovery and opening straightforward. Show real progress for
  required startup work. Prepare everything else without blocking entry.
- Create assets and Scenes in the Content Browser. Create objects from the
  viewport or Outliner. Support placement previews, direct gizmos, configurable
  shortcuts and numeric dragging with explicit units. Let terrain tools reach
  the relevant surface directly.
- Keep the Outliner, viewport and Inspector synchronized. Distinguish viewport
  hiding from saved runtime visibility. Looking through a Camera, setting it
  active and aligning it to a free view are separate operations.
- Keep Editor and Project settings searchable with common controls. Show the
  owning scope, inherited value, override, effective result and reset behavior.
  Keep lens and scene choices with their owners. Experimental methods can be
  slow. Label their cost and limitations and make meaningful controls accessible.
- An active viewport remains responsive and reports real frame progress.
  Reusing cached work and reaching a progressive sample limit are distinct
  from pausing the viewport. A disabled overlay leaves no background behind.
- People and agents use the same validated commands, selection state and undo
  semantics. Test deterministic results headlessly and use real native input
  when focus, capture or window behavior is the subject.

**Play Scene** takes the selected draft, its dependencies and relevant settings
into an isolated World. Keep editor-only hides, navigation and tool overlays
out of gameplay. Use ordered input and explicit simulation steps. A restart
or restore must distinguish the new lifetime even if tick numbers repeat.
Stop returns to the intact editing session. Shared immutable data may outlive
either reader. Play does not implicitly write simulation changes back.

## Rendering

**TajsRenderer** coordinates one execution framework. Editor, Play, headless
runs and captures use the same evaluation and planning rules. A host declares
its World, time, camera, output and overrides. A frozen comparison and a live
streaming run can intentionally use different populations. Record that choice.

1. Publish a coherent World snapshot with geometry, poses, materials, lights,
   media, environment and changes.
2. Resolve project intent, permitted view overrides, content, device capabilities
   and resource availability into one immutable effective configuration and
   **FramePlan**. Expose active, inactive, unsupported and fallback reasons.
   A denial requiring a different plan goes back through the resolver.
3. Identify the producer and readers of every needed product, including inputs
   required for future refreshes. The execution graph schedules passes,
   barriers, queues and transient lifetimes. Avoid hidden method changes within
   passes. A fused implementation can keep a logical product in registers.
4. Publish visible results and diagnostics against the same frame identity.
   Distinguish planned, cached, executed, completed and displayed work. A debug
   output can itself change demand.

| Purpose | Guarantee |
| --- | --- |
| **Composable Lighting** | Independently controllable contributions with named providers, including independent direct diffuse and specular controls. |
| **Path Transport** | Interactive integration with explicit sampling, termination, bounce, work and reconstruction policies. Show which contributions can actually be isolated. |
| **Path Reference** | Native-resolution converging control with explicit seeds, samples, depth and reset conditions. Bypass interactive approximations, estimator-changing caches, upscaling and frame generation. Selecting it leaves persisted interactive settings intact. |

Keep primary visibility independent of lighting where supported. Compare
conventional raster, visibility-buffer raster with split or fused resolve, and
software camera rays with matched inputs. Preserve a software-ray primary and
an independent reference path. Name the actual providers in settings. A broad
label such as “Hybrid” cannot identify which work produced a pixel.

### Settings and effective behavior

| Scope | Examples | Persistence |
| --- | --- | --- |
| Project | Rendering methods, quality and work budgets | Saved intent shared by views |
| Scene and components | Active camera, environment, authored visibility, lens and light parameters | Saved with the owning asset or placement override |
| Editor and user | Key bindings, workspace and presentation preferences | Independent of authored content |
| View and capture | Free camera, diagnostic channel, reference override, export sample count | Local to the request or session |
| Device and experiment | Available features, budget denials, explicit trial switches | Report separately from authored intent |

For each contribution expose enablement separately from the method. If nothing
reads the result, mark it inactive. When a requested combination cannot work,
identify the dependency and the fallback or reject the request. Never silently
drop paths required by another enabled contribution. A disabled shadow method
must not induce hidden ray work. A capture must not rewrite the project.

## TajsGeometry

**Direction.** TajsGeometry is the single primary geometry system. Its target
is GPU-driven virtualized geometry. It owns evaluated surface correspondence,
geometry products, hierarchy, error, geometric demand and the mapping to
resident backing. World owns placement and time. Readers declare their extent,
projection, tolerance, completeness and freshness requirements. Shared resource
management arbitrates physical capacity across domains and views.

### Execution ownership

| Operation | Owner | Required result |
| --- | --- | --- |
| Import, simplification, cluster generation, hierarchy construction and page compression | CPU, asynchronous at import or cook time | Versioned products, conservative bounds and error, recoverable source and explicit correspondence. |
| Storage, I/O and publication | CPU | Schedule reads and preparation. Publish coherent changes to instance tables and available page mappings. |
| Instance, frustum and occlusion culling | GPU | Identify candidate work. Recover conservatively from motion, camera cuts, stale occlusion and disocclusion. |
| Hierarchy traversal, LOD selection and cluster culling | GPU | Select a valid cut for each reader from published coverage. Identify desired refinement even when its payload is missing. |
| Geometry streaming requests | GPU | Report missing page identities, desired detail and priority without a synchronous CPU decision on the current draw. |
| Residency and memory budgeting | CPU with GPU feedback | Merge reader demand, admit transfers and replacement peaks, publish ready generations and retire old ones safely. |
| Work compaction and indirect command generation | GPU | Produce bounded work with explicit handling of capacity overflow. |
| Rasterization and visibility | GPU | Hardware rasterization feeds shared visibility. Optional compute rasterization must match the visibility contract and justify its cost. |
| Material evaluation and lighting | GPU | Resolve the winning surface against the matching publication through TajsMaterials and the selected lighting providers. |

A missing child must be identifiable without first drawing it. Keep enough
reachable metadata to request it and enough resident coverage to finish the
frame. Replace a region only when the replacement covers it coherently. Avoid
holes and duplicate coverage during refinement. A lost or late request can
delay detail. It must never authorize an unmapped read.

For example, the camera can request finer geometry for a doorway while a
shadow view still needs its frame as a caster. The GPU draws a complete
available cut and requests the missing pages. The CPU can merge the request
with another view's demand. Once the upload completes, publish the refinement
only if its source and mapping are still valid. Turning away cancels the
camera's need. It says nothing about the shadow reader's remaining demand.

**Under pressure**, prefer exact source geometry when compatible backing is
already retained or the complete replacement is safely affordable. Otherwise
keep bounded proxy coverage and report unmet detail. If even required coverage
cannot be supplied, report unavailability. An exact query must be able to
decline a degraded result. Count exact recovery separately from a successful
page cut. A ray acceleration structure alone does not establish reusable raster
streams.

### One surface, several readers

- Preserve placement, section, pose, material and known face correspondence
  through reordering, clustering and compaction. Report a simplified face as
  approximate. A displaced child can have an exact evaluated triangle without
  a known original polygon. Never present its local index as proof of ancestry.
- Camera, shadow, ray and GI readers can select different cuts. A camera turn
  alone must leave fixed readers valid. Retain off-screen casters and indirect
  contributors when required. Check receiver and blocker together. A coarse
  receiver inside an exact caster can shadow itself despite matching identity.
- Preserve authored topology and surface classes. Declare support for masks,
  ordered layers, transmission, media boundaries, hair, points, lines,
  deformation and procedural producers. A specialized representation has to
  expose its coverage, validity and fallback to the same system.
- Distinguish selecting a visible object, editing its source, intersecting an
  evaluated surface and querying collision. Each operation names the surface
  it promises. Picking an exact masked surface must honor its sampler and
  cutoff at the agreed sample.
- **TajsRT** supplies reusable software intersection and visibility queries.
  **TajsBVH** supplies acceleration, build, refit and traversal products.
  Preserve exact intersection controls. Choose layouts and CPU/GPU build work
  by update, transfer, traversal, memory and whole-frame cost together.

The [current GPU detail implementation](ARCHITECTURE.md#geometry) is an
opt-in path. Production intent does not qualify today's defaults. CPU reference
selection and exact controls remain useful. Existing LOD selectors, dense
instance optimizations and special fallbacks need a named purpose and evidence
before consolidation or removal. Hierarchy topology, page encoding, proxy
algorithm and compute raster thresholds remain open.

## TajsMaterials

TajsMaterials defines typed surface properties, their producers and their
physical interpretation. Import, Inspector, material instances, future graphs,
previews and transport should agree on one parameter schema. A signal can come
from a constant, an image, a calculation or a layer. Changing the producer
preserves the meaning of the property.

Start with an ordinary physically based material that remains editable after
import. Assign materials through mesh slots. Editing the shared material affects
every use. An instance can override selected fields or the scattering model and
reset to its parent without losing unrelated values. The Inspector should
explain automatic choices, overrides, effective formats, unsupported inputs
and quality loss. A future graph should produce the same validated surface
definition. MaterialX, OpenPBR and any particular graph language remain open.

1. Preserve original bytes, provenance and authored overrides. Map format
   conventions into typed expressions including channels, inversion, transfer,
   scale, UV chart, transform, sampler and normal convention. Resolve instance
   chains and placement overrides before deciding product compatibility.
2. Cook immutable products keyed by the effective interpretation, dimensions,
   channels, filtering and mip rules, relevant cutoffs, codec, quality and
   builder version. Pack fields together only when their sampling requirements
   are compatible. One image can legitimately produce several products.
3. Publish runtime bindings and resident levels separately from the authored
   signal. Merge compatible demand, protect required coverage and expose the
   actual sampled representation. Keep the prior valid binding until replacement
   is safe. Never sample unpublished or uninitialized levels.
4. Reconstruct the hit attributes for the correct pose and surface. Evaluate
   coverage, shading properties, emission, scattering and optical boundaries
   consistently across primary hits, shadow queries, secondary hits and previews.

### Sampling and interpretation

- Decode color transfer once. Filter color in linear light. Keep scalar data
  and alpha linear. Preserve the source's intended tangent convention and UV
  chart, including mirrored mappings. Separate geometric and shading normals.
  Reconstruct positive normal Z only for inputs for which that is valid.
- Specify sample location, texture coordinates, address and filter modes,
  footprint, mip policy and fallback. Raster gradients, visibility reconstruction
  and ray estimates can use different mechanisms. Compare the same quantity.
  An invalid derivative helper need not invalidate a valid center sample.
- Matching projected area on average does not guarantee per-sample alpha
  agreement. State whether coverage is deterministic or stochastic. Distinguish
  filtering normals from integrating the resulting shading over a pixel.
  Qualify highlight loss, motion and outliers as well as mean error.
- Keep expression semantics independent of physical packing. Compare split and
  packed fields, independent ramps and masks, UV seams, sampler changes and
  reimport. Preserve lossless and uncompressed controls.

For example, one encoded image can supply both an sRGB color and a linear
scalar. The original can be shared. The two mip chains may require different
filtering. Changing the descriptor cannot repair a mip built with the wrong
transfer. Likewise a material override changing the alpha cutoff can invalidate
coverage assumptions without changing any source pixels.

### What changes invalidate

| Change | Reconsider | Preserve when still valid |
| --- | --- | --- |
| Placement, topology, pose or displacement | Old and new bounds, correspondence, ray structures, casters and motion | Unaffected placements and immutable source data |
| UV chart, tangent, normal or roughness | Dependent shading, texture demand and history | Geometric intersections for a shading-only edit |
| Mask, cutoff or opacity mapping | Camera, shadow and ray acceptance, including cached exclusions | Unchanged positions and compatible products |
| Page or mip arrival | Resident bindings, actual selected surface, samples and affected history | Authored identity and unrelated readers |
| View, origin or camera cut | Visibility, reprojection, temporal confidence and demand | Other views' cameras, histories and fixed readers |

A signal used for displacement or coverage carries those dependencies even if
it also supplies shading. The name of a texture slot alone cannot determine
the affected work.

## Light transport

Share physical definitions across rendering purposes. A surface scattering
function (BSDF) must agree with its sampling rule and probability density.
Declare the integration measure, sample domain, weighting and termination.
Count projected cosine, visibility, emission and each light path once.
Geometric orientation separates reflection and transmission. Define medium
entry, exit, extinction and transmittance for supported boundaries.

| Product | Responsibility |
| --- | --- |
| Direct light | Evaluate enabled lobes from declared emitters with consistent units, attenuation and sampling. Keep mesh emission and sampled emitter distributions consistent with the evaluated surface. |
| TajsShadows | Supply visibility or transmittance for the light connection. Disabling direct shadows gives unit visibility. It does not select another hidden shadow provider. |
| TajsGI and indirect specular | Account for indirect radiance. Reflections belong to the specular contribution. Define what a screen-space miss does and how estimates replace or combine with one another. |
| TajsAO | Declare which unresolved ambient term is modulated. Avoid applying occlusion again to already integrated visibility. |
| Environment | Control visible background and incident illumination separately. Account for celestial lights, emissive geometry and environment sampling without duplication. |
| TajsPT | Integrate the requested path contributions for interactive or reference purposes. Preserve valid black samples and report actual work and convergence. |

Specialize uncommon expensive paths where warranted. Measure whether enabling
a capability taxes ordinary opaque work when no surface needs it. Compare
shared traversal and shading with the cost of separate estimators.

**Reconstruction and presentation** consume compatible depth, motion, surface
guides and history. Key temporal state by view and relevant revisions. Reset
or reject invalid history. Report rendered resolution, displayed resolution,
samples per rendered frame, accumulated samples and generated frames separately.
Exposure, overlays, denoising and presentation must leave the raw physical
comparison available.

An interactive view can keep rendering after a progressive estimator reaches
its limit. A frozen export has a finite completion condition and reports
progress or failure. Report the requested limit and actual samples under
motion separately. Temporal upscaling, including FSR on the target device, is a candidate
for compatible interactive outputs. The reconstruction strategy remains open.

## Qualification

Trust a claim at a stated boundary. A passing test for one representation,
fixture or adapter does not qualify an entire subsystem. A default is a
candidate. Imported assets, benchmark fixtures and references also need checks.

### Reference hierarchy

| Level | Question | Example of independent evidence |
| --- | --- | --- |
| L0 · Mathematics | Are units, signs, conditioning and precision correct? | Hand calculation, known identity or higher-precision solution |
| L1 · Data | Did the intended information survive conversion? | Source corners, attributes, known texels and decoded channel ramps |
| L2 · Geometry | What surface and coverage should this sample see? | Independent clipping, pixel area, depth, barycentric or finite-segment calculation |
| L3 · Scattering | Does the material respond correctly? | Known limits, energy checks and independent integration of a lobe |
| L4 · Lighting | Is the light contribution correct? | Analytic emitter, blocker, distance or environment fixture |
| L5 · Transport | Does the physical solution converge to the expected answer? | Independently implemented integration with matched scene semantics |
| L6 · Path Reference | Does the native control preserve qualified behavior? | Compare native raw output and convergence against lower-level controls |
| L7 · Production | Is the delivered method acceptable for the workload? | Matched comparisons under motion, edits, resource pressure and a declared frame budget |

These levels describe evidence. S0–S8 describe responsibilities. Two paths
using the same importer, simplifier or shader can detect disagreement while
sharing the same mistake. Record shared assumptions. Test a known bad input
to show that the comparison can fail. A passing fallback cannot qualify a
provider that never executed.

### Evidence for a decision

- **Define the claim first.** Pin the revision, build, adapter and driver,
  input hashes, World and pose, camera route, seeds, resolution, settings,
  actual providers, reference, tolerances and unsupported cases.
- **Check the answer before pricing it.** Start with identity, coverage,
  depth and attributes. Compare scene-linear contributions before display
  processing. Inspect local extremes, temporal stability, missing work and
  convergence alongside aggregate image error.
- **Measure the right work.** Separate startup, cold and warm caches, stable
  views, motion, edits, replacement and retirement. Distinguish throughput
  from paced presentation and interactive latency. Correlate CPU work, actual
  GPU queue intervals, waits and overlaps by submission. Summed pass durations
  can overstate the critical path. Keep intrusive diagnostics separate from
  timed runs and check equivalent work.
- **Report the distribution.** Keep raw samples, repeated paired comparisons,
  median, p95, relevant tails and worst frame. Include work counters, peak
  backing, upload traffic, denied demand and time to usable detail. Report
  fallback, skipped and unsupported cases separately. A software adapter run
  cannot establish RX 5700 XT performance.
- **State the conclusion narrowly.** Record what passed, failed or remains
  unmeasured, the conditions for adoption and the changes that invalidate
  the result. Keep run data and milestone history with the validation work.

## Design checks

These examples join several contracts. They describe what a useful check
would establish, without claiming the current engine passes it.

| Exercise | What must be distinguishable |
| --- | --- |
| Place two linked lamps, override one, edit the source, undo, save and reopen | Local versus shared changes, persistent identity and active selections |
| Import a mirrored animated cutout, change its material and reimport while older work finishes | Source conversion, posed bounds, sampler and tangent interpretation, old versus current revision |
| Play an unsaved Scene, interact, stop and reopen the editor view | Draft versus runtime changes, shared immutable assets, independent clocks and safe teardown |
| Cross a cell boundary with an off-screen caster while another view stays fixed | World membership versus camera detail, shadow validity and frozen versus live captures |
| Deny a child page, overflow a request queue and replace a mip with a frame in flight | Required coverage, exact recovery versus actual page use, physical peak and last-reader retirement |
| Toggle a method off at startup and on → off → on during use | Requested and effective settings, exclusive work, retained shared inputs, history and release |
| Translate a known scene far from the origin with two independent cameras | Local detail, world placement, ray endpoints, collision and motion continuity |

TajsEngineLab is an ordinary authored project. A walkable Campus with graphics
stations is the showcase direction. Keep small analytical fixtures and
repeatable routes alongside realistic scenes. A showcase should remain useful
to explore without a special test application.

### Open and deferred work

- **Open** — large-world precision and partitioning, hierarchy and page layout,
  exact error budgets by reader, cross-view priority policy, material graph
  representation, advanced filtering and the detailed simulation and scripting
  choices above. Resolve them against real consumers.
- **Research** — compute rasterization, alternative acceleration and reuse
  strategies, learned techniques and advanced compression require matched
  controls. Perceptual shortcuts follow qualified physical baselines.
- **Deferred research vocabulary** — TajsDeltaTrace asks where refinement
  could change a hit. TajsRayProof asks when a prior exclusion remains valid
  for another ray. TajsAdaptiveBVH explores choosing traversal work from
  measured costs. The combined experiment and its TajsMaterials research
  milestone (TM5) are outside current foundation work.
- **Tooling direction** — an architecture explorer could expose dependencies,
  reverse impact and claim-specific evidence. Its representation is open.
  Keep the design readable without a separate tool or private research library.

When a decision changes, update the relevant contract and its vocabulary here.
Update [Architecture](ARCHITECTURE.md) when implementation boundaries change.
Keep alternatives and experiments separate until a decision is made. A reader
should be able to recover the intended behavior from this repository alone.
