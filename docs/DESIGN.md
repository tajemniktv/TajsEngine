# TajsEngine design

Taj's Engine is a personal game engine and editor for building and exploring
worlds. The aim is to make that enjoyable, from placing the first object to
walking through a world of your own. Research is a central use of the editor.
It should be easy to try an idea, see what changed and find out why.

The original challenge was real-time global illumination on a Radeon RX 5700 XT
that approaches a converged path-traced image even as the camera and world
move. It remains a useful test of how geometry, materials, lighting and
reconstruction work together.

This page defines **what the engine should do**, the vocabulary for discussing
it and the decisions that implementations must preserve. Start here when a
change crosses systems or introduces a new concept. [Architecture](ARCHITECTURE.md)
explains how the current engine works and where it has limits.
[Development](DEVELOPMENT.md) covers procedures. Tests and measurements establish
what works for a particular revision and workload.

| Find | Start here |
| --- | --- |
| Product priorities and responsibilities | [Direction](#direction) · [System map](#system-map) |
| What each system needs and supplies | [System dependencies](#system-dependencies) · [Shared services](#shared-services) · [Content](#content-and-authoring) · [World](#world-evaluation) · [Simulation](#simulation-and-other-domains) · [Images](#rendering-dependencies) · [Hosts](#hosts-and-tools) |
| What can be shared or must change | [Feedback](#feedback-and-ordering) · [Change impact](#change-impact) · [Dependency checks](#dependency-checks) |
| What a name means | [Vocabulary](#vocabulary) · [Named systems](#named-systems) · [Engine and hosts](#engine-and-hosts) |
| What the engine builds on | [Core primitives](#core-primitives) · [Information model](#information-model) · [Shared contracts](#shared-contracts) |
| Which assumptions an implementation must preserve | [Foundations](#fundamental-models-and-contracts) · [Numbers](#arithmetic-and-error) · [Space](#coordinates-numbers-and-physical-meaning) · [Projection and rays](#projection-coverage-and-rays) · [Sampling](#sampling-and-reconstruction) · [Execution](#machine-and-execution-model) · [Physics and light](#physical-models) |
| What must survive a handoff | [Data and persistence](#data-and-persistence) · [Time and publication](#time-authority-and-change) · [Conformance](#conformance-and-uncertainty) |
| How objects stay connected | [Typed references](#typed-references) · [Editing linked instances](#editing-linked-instances) · [World membership](#world-membership) · [Streaming](#streaming) |
| What happens to an edit | [Projects and assets](#projects-and-assets) · [Asset ownership](#asset-ownership) · [Saving and undo](#saving-and-undo) · [Engine Content](#engine-content) · [Scenes and Worlds](#scenes-and-worlds) |
| Who owns shared data | [Resources and caches](#resources-and-caches) · [Spatial queries](#spatial-queries-and-acceleration) · [Textures and materials](#texture-and-material-ownership) |
| Why a change reached a reader | [State and versions](#state-and-versions) · [Dependencies and invalidation](#dependencies-and-invalidation) · [Publishing an edit](#publishing-an-edit) |
| Who runs a project | [Runtime](#runtime) · [Sessions and Worlds](#sessions-and-worlds) · [Component and system lifecycle](#component-and-system-lifecycle) |
| What runs while editing | [Authoring](#authoring-and-play) · [Editor World](#editor-world) · [Simulate](#simulate) · [Play in Editor](#play-in-editor) |
| Where to run an experiment | [Everyday controls](#everyday-controls) · [Lab workspace](#lab-workspace) · [Fixtures and experiments](#fixtures-and-experiments) · [Runs and reproduction](#runs-and-reproduction) · [Snapshots and captures](#snapshots-and-captures) |
| How the editor fits together | [TajsUI](#tajsui) · [Editor terminology](#editor-terminology) · [Windows and docking](#windows-and-docking) · [Specialized editors](#specialized-editors) · [Selection and focus](#selection-and-focus) |
| Who owns time, poses, terrain, audio or behavior | [Simulation and other domains](#simulation-and-other-domains) |
| Who decides what gets drawn | [Rendering](#rendering) · [TajsGeometry](#tajsgeometry) · [TajsMaterials](#tajsmaterials) · [Light transport](#light-transport) |
| How lighting methods cooperate | [TajsLighting](#tajslighting) · [TajsShadows](#tajsshadows) · [TajsGI](#tajsgi) · [Reconstruction and presentation](#reconstruction-and-presentation) |
| What a change affects | [Settings](#settings-and-effective-behavior) · [Geometry execution](#geometry-execution) · [Invalidation](#what-changes-invalidate) |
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

- **Make worlds easy to author.** Create a project, import or make assets,
  assemble a Scene, edit a linked source in context, undo, save, reopen and
  try unsaved changes in Play. Prioritize this loop over standalone packaging.
  Shipping a game or a commercial engine is outside the present goal.
- **Support both ways of experimenting from the outset.** Give an isolated
  experiment and an ordinary authored world equal access to the same methods,
  controls, diagnostics and comparisons. A surprising result in a city street
  should be easy to investigate in a tiny Scene. A technique developed on a
  single triangle should be easy to try on that street. Support both workflows
  even when that requires extra tooling.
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

Browse TajsEngine by responsibility. The branches group related work.
Follow [system dependencies](#system-dependencies) across branches to find
the inputs to a feature or the readers affected by a change.

- **Foundations**
  - [Models and guarantees](#fundamental-models-and-contracts)
  - [Arithmetic](#arithmetic-and-error), [coordinates](#coordinates-numbers-and-physical-meaning) and [sampling](#sampling-and-reconstruction)
  - [Machine and execution model](#machine-and-execution-model)
  - [Physical models](#physical-models)
  - [Identity, references and state](#information-model)
  - [Time, ownership and change](#time-authority-and-change)
  - [Core primitives](#core-primitives)
- **Shared infrastructure**
  - Platform, execution, synchronization and diagnostics
  - [Projects, asset processing and storage](#projects-and-assets), [Engine Content](#engine-content)
  - [Graphics and resource management](#resources-and-caches)
  - [Streaming](#streaming) across Worlds, geometry and textures
  - [Spatial indexing and queries](#spatial-queries-and-acceleration)
- **World**
  - [Scenes, linked instances and TajsECS](#scenes-and-worlds)
  - [Data Layers, visibility and cells](#world-membership)
  - [Runtime, sessions and World systems](#runtime)
  - [Simulation and environment](#simulation-and-other-domains)
- **Rendering**
  - [TajsRenderer, primary visibility and frame planning](#rendering)
  - [TajsGeometry](#tajsgeometry) and [TajsMaterials](#tajsmaterials)
  - [TajsRT and TajsBVH](#spatial-queries-and-acceleration)
  - [TajsLighting](#tajslighting)
    - Direct lighting and [TajsShadows](#tajsshadows)
    - [TajsGI](#tajsgi) — indirect diffuse and indirect specular
    - [TajsAO and environment lighting](#light-transport)
    - [TajsPT and light transport](#light-transport)
  - [Reconstruction and presentation](#reconstruction-and-presentation)
- **[Engine systems](#simulation-and-other-domains)**
  - Physics
  - Navigation
  - Animation and deformation
  - Audio
  - Terrain
  - Foliage
  - Procedural generation
  - Effects
  - Input, behavior and scripting
- **[TajsUI](#tajsui)** — shared widgets, layout, interaction and drawing
- **[Editor](#authoring-and-play)**
  - [Workspace and docking](#windows-and-docking), [specialized editors](#specialized-editors) and viewport tools
  - [Editor World](#editor-world), [Simulate](#simulate) and [Play in Editor](#play-in-editor)
- **[Research and qualification](#research-and-comparison)**
  - [Lab workspace](#lab-workspace), captures and comparisons
  - [Fixtures and saved experiments](#fixtures-and-experiments)
  - [References, measurements and design checks](#qualification)

### Engine and hosts

The **Engine** supplies operations that work without editor or capture state.
A **host** chooses what to run and where results go. Several hosts can use
the same engine services in one process.

| Owner | Responsibility |
| --- | --- |
| Core | Reusable mechanisms and value types. Each domain defines which inputs and substitutions are valid. |
| Platform | Native window lifetime, device input and OS integration. The host chooses which windows to open. |
| Graphics | Device resources, queues, submission, synchronization and presentation to a surface. |
| Runtime | The engine services that run Worlds. Projects supply gameplay. |
| Application | Process entry, mode selection, service composition and translation of command-line requests into engine operations. |
| Editor | Authoring interactions, windows, tools and workspace layout. The project authoring session validates and commits edits. |

For example, the Editor chooses which viewport displays a Scene. TajsRenderer
produces the image. TajsUI arranges it alongside controls. Graphics submits
the work and presents the window. Platform delivers the next input event.

The owner of live state accepts or rejects a worker's result. Only the
requesting World can say whether a navigation build still applies.
A graphics allocator knows whether bytes fit. TajsGeometry knows whether
those bytes provide adequate surface coverage. A query specifies whether
that coverage is acceptable.

## Vocabulary

Use these terms in new design discussions, interfaces, diagnostics and user
documentation. Existing filenames, command flags and implementation types can
retain historical names until changed deliberately.

### Named systems

These names identify systems and their responsibilities. An experiment
identifies the techniques that actually ran within each system. For example,
TajsShadows can use shadow maps, ray queries or a combination of the two.

| Name | What it refers to |
| --- | --- |
| [TajsECS](#scenes-and-worlds) | The entity and component model used by a live World. |
| [TajsUI](#tajsui) | The UI framework shared by editor and runtime hosts. |
| [TajsRenderer](#rendering) | The renderer that plans and executes work for a view. |
| [TajsGeometry](#tajsgeometry) | The primary geometry system, including virtualized detail and reader-specific representations. |
| [TajsMaterials](#tajsmaterials) | Material definitions, signal interpretation and surface evaluation. |
| [TajsRT](#spatial-queries-and-acceleration) | Software ray queries, including hit and visibility results over a declared population. |
| [TajsBVH](#spatial-queries-and-acceleration) | Bounding volume hierarchies and the algorithms that build, update and traverse them. |
| [TajsLighting](#tajslighting) | The common lighting framework. It defines what each contribution means and how methods combine to produce illumination. |
| [TajsShadows](#tajsshadows) | Visibility and transmittance along lighting connections, including shadows from directional and local lights. |
| [TajsGI](#tajsgi) | The branch of TajsLighting covering indirect diffuse and indirect specular illumination. |
| [TajsAO](#light-transport) | Ambient occlusion for a declared unresolved ambient term. |
| [TajsPT](#light-transport) | Path integration shared by interactive rendering and Path Reference. One integrator can estimate several lighting contributions. |
| [TajsScaler](#reconstruction-and-presentation) | Provisional name for scaling research. Identify the actual reconstruction technique in results. |

### Authored and live state

| Term | Meaning |
| --- | --- |
| **Project** | The authoring boundary for content roots, catalog, project settings and optional startup Scene. |
| **Catalog** | The authoritative inventory of saved assets, paths, references, revisions and dependencies in a project. The authoring session overlays unsaved changes for editor tools. |
| **Asset** | A persistently identified item. A virtual path locates it in a content library. A rename or move preserves its identity. |
| **Source file / imported asset / native asset** | A source file supplies input to an importer. Imported describes how an asset originated. Native describes its TajsEngine representation. An imported mesh can be a native asset. |
| **Engine Content** | The engine's read-only asset library. Projects can reference its assets directly or duplicate them into editable project content. |
| **Scene** | One reusable authored hierarchy. Startup, independently openable and linked are roles of the same asset. Level, Composition, prefab and Blueprint do not name separate native hierarchy types. |
| **Project authoring session** | The authority for edits, transactions, saved baselines and Undo and Redo across the open project. |
| **Document** | The editable state of an asset or settings in the authoring session. Opening another editor on it shares the same document. |
| **Saved state / working state** | The last successfully saved contents and the current editable contents. A new document can have working state before its first save. |
| **Edit target / transaction** | The edit target is the document or project content the author is changing. A transaction groups all changes from one action, including changes to other documents. |
| **Undo scope** | The context used to choose a transaction from the shared history. Any affected document can request Undo or Redo of the whole action. |
| **Entity / component** | An entity is an object in a hierarchy. Components give it data and capabilities. An object in the UI refers to an entity, with no second actor hierarchy. |
| **Placement / linked instance** | A placement locates a use of an asset. A linked Scene instance is a placement with a source Scene and local overrides. Two uses of one source remain distinct. |
| **Material instance** | An asset that inherits a material or another material instance and overrides selected properties. Its inheritance chain is independent of Scene placement. |
| **Runtime** | The part of the engine that runs Worlds and executes project behavior. |
| **Runtime session** | One run of an activity such as Play or Simulate. It owns the lifetime of one or more Worlds. |
| **World** | An independent set of live entities, systems, time and simulation state. Nested Scenes and loaded cells participate in their containing World. |
| **Behavior component / World system** | A behavior component acts on behalf of an entity. A World system coordinates work across the World and can outlive individual entities. |
| **Editor World** | The Scene's working state evaluated for editing. Selected systems can advance in preview while ordinary animation playback, physics and gameplay remain stopped. |
| **Simulate** | Run animation and physics in an isolated session with the editor camera and inspection tools. Gameplay stays off. |
| **Play / PIE** | Play in Editor starts a fresh session in the editor window from the chosen Scene's working state, including unsaved edits. Gameplay, animation and physics run in isolation from authoring. |
| **Player / observer** | The player remains controllable in gameplay. An observer can inspect the same World through an independent camera. A Play session can have an observer without a player. |
| **Cell** | A spatial unit for streaming parts of a World. An author need not split a Scene along cell boundaries. |
| **Streaming source** | A requester that specifies the region and services it needs, such as a player needing collision or a camera needing visible surfaces. |
| **Data Layer** | A named group whose activation controls participation in a World independently of where its members are placed. |
| **TajsEngineLab / Lab workspace** | TajsEngineLab is an authored project. The Lab workspace is a layout for comparison tools in any project. |
| **Fixture** | An asset defining a repeatable test case, its inputs, conditions and expected observations. |
| **Experiment** | An asset defining what to run, measure and compare on a Fixture or Scene. A benchmark is an Experiment configured to measure performance. |
| **Run** | One execution of an Experiment or an unsaved setup, with its actual inputs, measurements and results. |
| **Viewport snapshot / capture set** | A viewport snapshot saves one image. A capture set records several requested outputs and the conditions used to produce them. |

### Editor terminology

| Term | Meaning |
| --- | --- |
| **Workspace / layout** | The workspace is the author's working environment across all editor windows. Its layout describes where editors, panels and tabs sit. |
| **Native window / editor window** | A native window is an OS window managed through Platform. An editor window hosts part of the workspace in a native window. |
| **Widget / panel / tab** | A widget is a TajsUI element. A panel groups tools for a task. A tab brings a panel or editor to the front of a group. |
| **Specialized editor** | The tools and layout for working on a particular kind of content, such as a Scene or material. Closing its tab can leave the document open. |
| **Inspector** | A panel for inspecting and editing the properties of the current target in its editor. |
| **Viewport / camera** | A viewport presents an interactive rendered view of a World. Its navigation camera can be independent of an authored Camera component. |
| **Selection / focus** | Selection identifies the items being inspected or manipulated. Focus determines which control receives keyboard input. Neither by itself changes authored content. |

Use the content name on the tab and the editor name for the tool. Opening
**BrushedMetal** opens the **Material Editor**. A document view is an
internal term for one presentation of the document, including its local UI
state. The preview viewport is one part of that presentation.

### Data and execution

| Term | Meaning |
| --- | --- |
| **Identity / version / revision** | Identity says which thing. A version identifies a particular state. A revision tracks change within an owner's history. Its number has meaning only in that scope. |
| **Reference / resolution** | A reference names a target and the type expected there. Resolution checks what the target means in a specified context and whether it is available. |
| **Scene binding** | An authored assignment connecting a declared input to a target. The Scene that makes the assignment owns it. |
| **Owner** | The authority that can accept a change and publish the result. A worker or device performing computation does not thereby acquire that authority. |
| **Handle / generation** | A handle locates a live object in a particular owner. A generation distinguishes successive lifetimes of an owner or slot. Persist durable IDs and resolve them in the destination. |
| **Source / provenance** | Name the source boundary, such as a file, imported primitive or evaluated mesh. Provenance records the derivation and any lost correspondence. |
| **Product / cook / derived data cache (DDC)** | A product is a named result with dependencies, from a cooked texture to a frame's depth buffer. Cooking builds a usable representation from source data. The DDC stores regenerable build products. |
| **Resource / backing** | A resource is a usable allocation or object such as a GPU texture. Backing is the storage that supports it. Several readers or logical products can share backing. |
| **Snapshot / publication** | A snapshot is a coherent, immutable observation of state. Publication makes a complete version available to its readers. A delta requires a known baseline. |
| **Render view / frame** | A render view identifies one observation and its history across frames. A frame is one rendering of that view. A headless run can render without a viewport or window. |
| **FramePlan / render graph** | The plan identifies required products and effective providers for a frame. The render graph orders the work and manages execution dependencies. |
| **Consumer / reader / provider** | A consumer asks for a result. A reader uses a particular product. A provider implements the method that produces it. One system can play several roles. |
| **Demand / admission / residency** | Demand states what readers want. Admission decides what can be funded. Residency describes the backing available for use. A request or pending upload proves neither availability nor use. |
| **Streaming** | Bringing data into use and releasing it as demand changes. World, geometry and texture streaming have different units of work and criteria for readiness. |
| **Retirement** | A superseded resource remains protected until its final readers and submitted work are finished. A logical eviction can precede physical release. |
| **Requested / effective** | Requested records intent. Effective identifies the resolved behavior and the reason for any difference. Execution evidence shows what actually ran. |

### Geometry and image formation

| Term | Meaning |
| --- | --- |
| **Evaluated surface** | A placed section at a specified World revision and pose, including its material binding and applicable deformation. |
| **Source geometry** | The geometry a product derives from. Name the stage and revision, such as an imported mesh before simplification or a surface after deformation. Exactness refers to that named input. |
| **Proxy** | A substitute representation with a stated approximation and limits, such as a coarse mesh covering a region while finer pages load. |
| **Fallback** | An alternative used when the requested result cannot be supplied. A geometry fallback can use an exact retained mesh or an acceptable proxy. Report which was used and why. |
| **Representation** | A physical form serving a reader, such as indexed streams, cluster pages, ray acceleration input or a collision shape. |
| **Cluster / page / cut** | A cluster groups geometry for processing. A page groups data for transfer and residency. A cut selects hierarchy elements that together represent the required surface. |
| **LOD / residency / winner** | Level of detail describes a representation's fidelity. Resident alternatives are available to choose from. The winner is the representation that actually supplied a sample. |
| **Correspondence** | The mapping between a result and a named input. Object identity, section identity and a known original face are distinct claims. |
| **Exact / approximate / incomplete** | Exact names a reference and its numeric conventions. Approximate permits stated error. Incomplete means required coverage or evidence is missing. A proven miss differs from an unknown answer. |
| **Coverage / visibility / transmittance** | Coverage decides participation at a sample. Visibility asks whether a connection is blocked. Transmittance measures how much passes along it. |
| **Signal / binding / resident view** | A signal is a typed property. A binding supplies its producer and mapping. A resident texture view exposes available levels of a particular cooked product. |
| **Contribution / estimator / output** | A contribution is a physical term. An estimator computes it. An output exposes a result for viewing or measurement. |
| **Method / technique / composition** | A method is a way to obtain a result. It can use one technique or a composition of cooperating techniques. A provider implements that method. |
| **Render pipeline / pass** | A render pipeline describes the operations that produce a rendered result. A pass is a unit of work scheduled by the render graph. A graphics or compute pipeline state object configures device execution. |
| **Baseline / reference / qualified** | A baseline is a named comparison. A reference supplies an expected answer within stated limits. Qualified describes a tested claim for a specified scope. |

## Fundamental models and contracts

Two questions come before choosing an algorithm. What do we mean to
represent? What can another system rely on when it uses the result?

| Foundation | S0 · Model or assumption | S1 · Guarantee at an engine boundary |
| --- | --- | --- |
| Mathematics | Ideal quantities, discrete decisions and finite approximations | State the domain, representation and error that can change a decision. |
| Machine | Finite storage, parallel execution and asynchronous devices | State who can access which bytes, in what order and until when. |
| Physics | A chosen model of motion, contact, light or another phenomenon | Name the quantities, units, simplifications and range where the model applies. |
| Information | Identity, relationships, state and change over time | Establish which version was observed, who can replace it and what remains valid. |
| Product intent | An authoring task or research question | Identify the observable outcome, acceptable degradation and evidence needed to trust it. |

S0 and S1 describe reasoning and obligations. The [system map](#system-map)
locates the owners. The [reference hierarchy](#reference-hierarchy) tests
their claims. A physical model can be too simple even when its implementation
is mathematically exact. A correct calculation on an obsolete pose can still
give the wrong answer for this frame.

For a shared operation, make the following recoverable from its types,
contract and checks. Keep the details next to the operation that owns them.

1. **Question.** Identify the caller, quantity or decision, valid domain,
   units, coordinate frame, time and input versions.
2. **Answer.** Define the result, guarantees, uncertainty and treatment of
   invalid, missing, stale and unsupported inputs.
3. **Execution.** Identify the owner, readers, limits, publication point and
   release conditions. Describe what happens when limits are exceeded.
4. **Evidence.** Give an independent way to check the claim, an acceptance
   rule and a case that would expose a wrong result.

The numerical examples below give expected answers under stated assumptions.
Use them to design checks. A result for an engine build needs its own
[evidence](#evidence-for-a-decision).

For example, “is this doorway clear?” needs a shape or ray, endpoints,
World state and eligible blockers. A hit can prove obstruction even when
part of the segment is unloaded. A clear answer needs evidence over the
whole required segment. Finding the *nearest* hit adds a further obligation
to exclude every closer candidate.

## Core primitives

These are the low-level facilities that the rest of the engine can rely on.
Use standard, platform or library implementations where they fit. This list
does not prescribe a directory layout or require a custom implementation.

| Facility | What it provides | Where its responsibility ends |
| --- | --- | --- |
| Platform | Native windows, input and device discovery, clocks, files and OS services | The host decides which window or view receives an action. Graphics owns GPU operations. |
| Memory | Allocation, arenas, pools, alignment, usage tracking and budget enforcement | Domains define valid substitutions. Shared resource management decides which backing to retain. |
| Execution | Jobs, worker pools, task dependencies, priorities and cancellation | The submitting owner decides whether to publish a result. |
| Synchronization | Atomics, locks, events, queues and completion fences | A fence can establish completion. The reader still checks success and the relevant revision. |
| Containers | Arrays, maps, sets, sparse storage and bitsets | Storage order carries no implied simulation or drawing order. |
| Types | Numeric types, typed IDs and handles, optional values and results | Each owner defines identity scope, validity and missing-value behavior. |
| Mathematics | Vectors, matrices, transforms, bounds and intersection primitives | Callers specify coordinate frames, units and required precision. |
| Hashing | Content digests, identity hashing and cache key construction | A product owner declares every input that can change the result. |
| Strings and paths | Encoding, formatting, interning and filesystem path operations | The catalog owns virtual paths and asset identity. |
| Events | Dispatch, subscriptions, messaging and listener lifetime | Domains define event meaning and required ordering. |
| Diagnostics | Logging, assertions, error reporting and crash context | The owner explains the failure and available recovery. |
| Profiling | CPU scopes, GPU timestamps via Graphics, memory statistics and correlation IDs | A measurement needs a workload, interval and interpretation. |
| Configuration | Typed values, defaults, validation and reporting of value sources | Each settings owner defines scope, precedence and permitted overrides. |
| Serialization | Binary and structured encodings, schema representation and validation | Projects and domains own durable formats and transaction rules. |
| Reflection | Type and property metadata, registration and lookup | Components and assets define legal operations. Editors choose how to present them. |

Keep dependencies pointing toward the reusable mechanism. For example, a
scheduler can prioritize a job with a deadline without knowing what a shadow
map is. A shared property description can support the Inspector, a command
and serialization while the component still owns validation of an edit.

## Information model

### Identity and scope

Place the same lamp twice in a room. Both bulbs come from one authored
entity. The room has two distinct bulbs. Opening Play gives each bulb a
live counterpart that can change independently of the editor.

| What needs identifying | What distinguishes it |
| --- | --- |
| Asset | Its persistent ID in the project or Engine Content catalog |
| Authored entity | Its owning Scene and persistent entity ID |
| Member of a linked Scene | The containing Scene, placement and ordered path of source Scene and entity IDs through nested placements |
| Live entity | The World lifetime and the entity's current handle and generation |
| Evaluated surface | The live placement and section at a specified state and pose. A page or draw index can change while the section remains the same. |

Preserve authored identities through moves, renames, saves and reloads.
Undo can restore a removed entity. A new entity created after Undo must
never inherit the removed entity's references or overrides by reusing its
ID. Persist the target's durable identity and resolve it in the destination
World. A handle from a previous Play session expires even if the same Scene
starts again at the same tick.

### Typed references

A reusable Scene owns its internal references. Each copy of a lamp
connects its switch to its own bulb. A containing Scene owns the
connections it makes between placements, including deeply nested members.
The same rule applies whether the author picks a target in the Inspector,
drags it from the Outliner or uses a command.

For example, place a Security Panel and a Building in Campus. Drag the
Building's Door onto the panel's **Target Door** property. Check that the
Door provides the required component. Save the assignment in Campus. The
panel source remains usable in another building. **Edit Source in Context**
must keep Campus-specific connections out of that reusable source.

Let a Scene expose named properties, events and connection points. Show
the expected type, assigned target and owning Scene. When duplicating a
group, connect copied members to their counterparts in the copy. Preserve
valid references outside the copied group and flag any that need repair.

**Looking up a reference never requests a load.** Storing, inspecting or
resolving it does not activate a layer, load a cell, fetch a payload or
keep a resource resident. A reader that needs data must express that demand
separately. A reference can still be a dependency for validation and saving.

| Observation | What the caller can conclude |
| --- | --- |
| Unassigned | No target was chosen. The property determines whether this is allowed. |
| Known but unavailable | The target still exists. Its cell may be unloaded, its layer inactive or a required product pending. Preserve the reference and report the reason. |
| Unverified | Available information cannot establish existence or compatibility. Preserve the target for later resolution. |
| Missing or incompatible | The target was removed or cannot provide the required type. Show the broken assignment and allow repair. |
| Resolved | The requested target is usable in this context. Check its lifetime again after a World change. |

Returning to a cell can make the same logical Door available through a new
live handle. A different Door with the same name must never take its place
silently.

### State and versions

Distinguish the version of the data from the operation that produced it.
An edit can change working state without saving it. An asynchronous save can
advance the saved baseline while editing continues. Undo can restore
earlier content while work from the abandoned edit is still running.

| Scope | What a change tells us |
| --- | --- |
| Saved asset | Which revision the catalog publishes for that asset. Its dependencies can change separately. |
| Authoring transaction | Which documents changed together in one action. Each exposes its part of the shared history and its changes since the saved baseline. |
| Evaluated World | Which inputs, overrides, poses and simulation state were observed together in this World lifetime. |
| Derived product | Which inputs and interpretation the producing domain used. Its content can remain valid across several publications. |
| Experiment run | Which inputs and results the run recorded. Later edits to the Experiment leave that evidence intact. |
| Reader's change history | Which changes this reader can account for since its last observation. Different readers can have different histories. |
| Publication and frame | Which data a reader accepted and which execution used it. Publishing identical data twice can produce two distinct observations. |

For a Lab comparison, identify the shared World snapshot and record each
view's camera, overrides and actual inputs. Matching revision numbers from
two renderers cannot establish that both saw the same World state.

For example, edit a white material to red, undo, then edit it to blue. If
both branches report revision 2, the number alone cannot authorize a late
red result to replace blue. The owner must establish which inputs produced
the result and whether the current request still accepts them.

Undo can reuse a cooked white material when its inputs still match. A late
red cook can enter the cache under its own validated key even after its
request expires. Publishing either result to a live reader requires a fresh
check against that reader's request. Across sessions, a stable key can
identify a cached product. Reproducing it after eviction requires recoverable
inputs. Process-local handles expire.

### Dependencies and invalidation

The catalog tracks authored dependencies. Each World tracks live relationships
and evaluation. Materials track signal inputs, the renderer tracks frame
products and history, and streaming tracks demand. Each domain owns its graph.
Use common identities, scoped versions and reasons for changes so a tool can
follow a dependency across those boundaries.

| Relationship | Example | Consequence |
| --- | --- | --- |
| References | A panel names a Door | Validate the assignment. Loading requires separate demand. |
| Owns | A World owns a live entity | The World controls its lifetime and accepts changes to it. |
| Derives from | A coverage mip uses alpha and a cutoff | Recheck the product when either input changes. |
| Requires | A shadow query needs caster coverage | Report incomplete coverage if a required input is unavailable. |
| Observes | A viewport reads a World snapshot | Identify the exact publication seen and protect it through use. |
| Invalidates | A changed mask makes a cached shadow suspect | Withdraw the affected validity claim until checked or replaced. |

Trace in both directions. From a shadow, show the caster, mask and revisions
used. From the mask, show [which results can change](#what-changes-invalidate).
Renaming the image updates the browser. Editing its alpha can affect camera
coverage, shadows and ray hits while leaving vertex positions intact.

Explain why a product was invalidated, rebuilt, reused, retained or retired,
including the triggering change and remaining readers. Invalidation can be
immediate while rebuilding waits for demand. Narrow the affected set when
the dependencies establish it. If a reader missed changes, conservatively
recheck the affected scope.

## Shared contracts

### Arithmetic and error

Choose the comparison from the consequence of an error. A small position
error can be acceptable for display and still reverse a visibility decision.

| Kind of result | Required behavior |
| --- | --- |
| Discrete | Compare IDs, generations, counts, flags and topology exactly within their stated domain. Define tie handling where order affects the answer. |
| Measured quantity | State units, a valid range and an absolute or relative error limit. Include a rule near zero. |
| Conservative decision | State which mistake is forbidden. A broad phase may admit extra work. It must retain every possible hit in the supported domain. |
| Estimate | State the target, sampling distribution, possible bias and uncertainty. One plausible sample cannot establish accuracy. |

For finite scalars, one useful acceptance rule is
`abs(actual − reference) ≤ absoluteLimit + relativeLimit × abs(reference)`.
The absolute term carries the units of the quantity. Pick both limits
before comparing methods. For directions, compare angles after separately
checking length and validity. For rotations, compare their action on a
basis or account for the equivalent quaternion signs. A universal epsilon
cannot describe all these cases.

- Check ranges **before** size arithmetic, indexing, narrowing or allocation.
  Prove the entire byte interval fits, including stride, alignment and the
  final element. Define zero-length behavior. Reserve wrapping arithmetic
  for operations whose specified result uses it. Counter exhaustion must
  never make an expired handle valid again.
- State storage and evaluation precision separately. Account for input
  conversion, rounding, quantization, accumulation and final encoding.
  Specify rounding, clipping, signed ranges and endpoint mapping for each
  packed format. Round conservative limits outward through decode as well.
- Validate finite inputs and outputs where required. A zero direction,
  singular basis, undefined derivative or failed solve needs a defined
  outcome. Keep diagnostic evidence of the original failure. A repaired
  normal or clamped value is a substitution that can change the claim.
- Near a decision boundary, use a justified error bound, refine the test
  or return an uncertain result. An uncertain cull keeps the candidate.
  An uncertain contact requires further testing before applying an impulse.
  A solver reports its stopping criterion, residual and iteration limit.
  A small residual alone can hide a large error in an ill-conditioned problem.

**Precision check.** At 100,000 metres, adjacent binary32 positions are
7.8125 mm apart. Adding a 1 mm offset there can lose the entire edit.
Subtracting a camera origin later cannot recover it. Check the smallest
meaningful separation after every lossy handoff, including save and reload.

### Coordinates, numbers and physical meaning

Use metres, seconds, kilograms and dimensionless scale. Name angle units at
every boundary. Use radians in trigonometric expressions and convert degree
fields explicitly. Distinguish axes, rotation order and local or World axes
when exchanging Euler angles.

| Convention | Native meaning |
| --- | --- |
| Axes | Left-handed World and camera frames. At zero camera rotation +X is right, +Y up and +Z forward. |
| Composition | Row vectors. Apply a local transform before its parent with `local × parentWorld`. A local point reaches clip space through `point × world × view × projection`. |
| Affine quantities | A point includes translation. A displacement uses the linear part only. A unit direction must be normalized in the space where its length matters. |
| Normals | For an invertible linear part `A`, transform a row normal with `transpose(inverse(A))` and normalize. Check conditioning before inversion. |
| Orientation | For a nondegenerate ordered triangle (a, b, c), `cross(b − a, c − a)` gives the oriented unit normal scaled by twice the area. Keep outward orientation, front-facing status and the shading normal distinguishable. |
| Tangent frame | Use a unit normal N and perpendicular unit tangent T for the chosen UV chart. Reconstruct the bitangent as `sign × cross(N, T)` with sign +1 or −1. |

Identify space, origin and time on both sides of a transform. Convert source
units, basis, winding, animation and tangent signs coherently at import.
Account for each reflection once. A mirrored placement changes orientation
relative to vertex order. A reflected camera image changes projected winding
without changing the object's material frame. Declare how generated surfaces,
missing attributes, degenerate triangles and two-sided sheets obtain their
orientation. Preserve the original side for medium transitions.

**Transform check.** Start at (1, 2, 0), scale X by 2 and Y by 3, then
translate by (4, 5, 0) in the parent frame. The parent sees (6, 11, 0).
If the parent maps (x, y, z) to (−y, x, z), the World sees (−11, 6, 0).
The same input treated as a displacement reaches (−6, 2, 0). Check both
through CPU evaluation, shader upload and the return path used by picking.

Composition can introduce shear even when each local transform contains
only translation, rotation and scale. Preserve the evaluated affine result.
If an edit such as reparenting cannot represent it, report the limitation
before changing the hierarchy. A collapsed axis can leave a valid position
while preventing inverse mapping or normal reconstruction.

Bounds for rejection must enclose all relevant evaluated geometry, including
deformation, displacement and representation error. A swept query must cover
the requested time interval. The union of two endpoint boxes can miss the
middle of a rotation. Preserve small local detail through hierarchy evaluation
and large-world handoffs. A view may choose a relative origin without moving
another view's World. Specify the intended extent and smallest meaningful edit,
motion and contact at distance. The numeric targets, storage precision and
origin strategy remain open.

### Projection, coverage and rays

The native camera uses forward depth. Clip in homogeneous space before the
perspective divide. For ordinary depth clipping the visible interval is
`−w ≤ x,y ≤ w` and `0 ≤ z ≤ w`. Require a valid divide at the sample.
Normalized device depth is 0 at near and 1 at finite far. An infinite
perspective far plane approaches 1. State the treatment of the far endpoint
and the clear value. Where a valid depth can equal clear, carry hit validity
separately.

- Use top-left image coordinates, +X right and +Y down. At unit pixel spacing
  the unjittered center of pixel (i, j) is (i + ½, j + ½) relative to the
  viewport origin. Declare render extent, sample pattern, crop, jitter and
  mapping to display pixels. The single-sample raster control uses top-left
  edge ownership. In the native unreflected view a front-facing triangle
  with outward winding appears clockwise. Account for orientation changes
  before using a raster face flag. Specify ties for coincident surfaces separately.
- For a perspective camera, identify the field-of-view axis and aspect.
  Orthographic rays have varying origins and parallel directions. Reconstruct
  depth in a common physical space. Device depth, view-axis distance and
  distance along a ray answer different questions.
- For `P(t) = O + tD`, t measures distance only for unit D in the stated
  metric. Transform the origin as a point and D as a vector. Renormalizing
  D requires rescaling the interval and converting hit parameters back before
  comparing instances. Specify open or closed ends and tie behavior.
- A finite visibility segment excludes its own endpoints. Account for
  reconstruction error at both ends, offset on the appropriate geometric
  side and recompute the segment after moving an endpoint. Check self-hits,
  nearby blockers, grazing angles and blockers just beyond the light.
  A collapsed segment needs an explicit result.
- Pair previous geometry, camera, projection, jitter and origin with the
  previous observation. For current-to-previous motion in top-left UV,
  `previousUV = currentUV + motion`. Account for both jitters once. Reject
  history when correspondence or a valid previous projection is missing.

**Depth check.** For near 1 m and a view-axis distance of 3 m, a finite
perspective projection with far 9 m gives device depth 3/4. An infinite
perspective projection gives 2/3. An orthographic projection with the
same finite limits gives 1/4. Use these values before depth quantization.

**Ray check.** A World ray travels along +X from the origin to a plane
at 6 m. In an instance scaled by 2 along X, the plane lies at local X = 3
and the transformed direction has length ½. The hit still occurs at t = 6.
Normalizing the local direction gives a local distance of 3. Comparing that
number directly to a World blocker at 4 m would choose the wrong surface.

**Cross-check.** Project a known point, reconstruct it and intersect the
same surface with a camera ray at that sample. Include a non-square viewport,
off-axis point, near-plane crossing and mirrored instance. Also compare
against independently calculated coordinates. A pair of mutually incorrect
forward and inverse transforms can round-trip perfectly.

### Sampling and reconstruction

Define the quantity over its domain before choosing the sampler. A center
sample, the average over a pixel and the average over a moving shutter can
all be correct answers to different questions.

| Boundary | Required statement |
| --- | --- |
| Signal | Quantity, units, parameterization, support and discontinuities. Identify discrete categories such as material IDs. |
| Footprint | How a pixel, ray, texel, time interval or other sample maps into the signal domain. Include orientation and anisotropy when they matter. |
| Filter | Kernel, normalization, edge extension, transfer conversion and treatment of missing input. Define which space is filtered. |
| Estimate | Sample positions or distribution, weights, correlation, expected bias and the rule for combining contributions. |
| Reconstruction | Which samples and history are compatible, which guides may reject them and how confidence or absence is reported. |

Use the local derivative or Jacobian only over a region where that
approximation is meaningful. A neighboring pixel can belong to another
surface. Distinguish an invalid footprint from an invalid center. Declare
what a fallback samples. Mip selection for a camera does not define the
footprint of a shadow, a reflection or a displaced surface.

For a material point on a projected triangle, reconstruct continuous
attributes with perspective-correct weights unless the attribute explicitly
uses another interpolation rule. For screen barycentrics λ and valid clip
coordinates w, normalize the three values `λᵢ / wᵢ` to sum to one. Carry
attributes through clipping. Face IDs and material slots remain discrete.
Compare derivatives on the same primitive before testing across seams.

For random sampling, identify the generator, seed, sample index and meaning
of each dimension. Specify the measure of every density. Include discrete
selection probabilities, conditional densities, change-of-variable factors
and survival probabilities where used. Keep point masses distinct from
continuous densities. The combined proposals must cover every required
contribution. State what truncation, clamping or reuse does to the estimate.

For example, a valid zero-radiance path counts toward the average. A lost
work item is missing evidence. Silently counting it as black or averaging
only the remaining paths can both bias the result. Report incomplete work
unless the sampling rule already accounts for that omission.

**Filter checks.** A normalized linear filter should preserve a constant.
Use an impulse, a ramp, an odd-sized image and a moving subpixel edge to
check phase, energy, boundaries and stability. Check discrete IDs without
averaging them. Compare filtered normals and the resulting highlight against
their respective references. Shading the mean normal generally differs from
averaging the shaded samples.

### Machine and execution model

Use the [target machine](#direction) to set the baseline. Zen 3 CPU cores,
RDNA1 GPU execution, host memory, the 8 GB device and storage have different
limits. On Windows 11 and D3D12, query capabilities and available budgets
at the point of use. Record adapter, driver, runtime, shader target and
compiler settings for claims that depend on them. Installed capacity is
not the budget available to one workload.

| Boundary | What must hold |
| --- | --- |
| CPU tasks | Declare who mutates each range and which operation makes completed writes visible. Conflicting accesses require synchronization. A priority or likely completion order gives no ordering guarantee. |
| SIMD and GPU waves | Specify required widths, active lanes and collective participation. Handle partial groups, divergence, empty input and tails. A wave operation covers its participating lanes only. |
| GPU workgroups | Define initialization, shared-memory visibility and legal barrier participation. Cross-group dependencies require a mechanism with sufficient scope. Avoid waiting for a group that may never be scheduled concurrently. |
| CPU and shader data | Agree on scalar widths, signedness, offsets, strides, alignment, matrix layout, binding type and indexing. Check actual compiled layouts and decode asymmetric known values in both directions. |
| Device queues | Establish execution order, memory visibility and required resource states for each access, including aliasing. Order producer and consumer queues explicitly. |
| Storage and I/O | Bound requests, decompression size and scratch space. Check short reads, format, identity and cancellation before exposing results. |

**Numerical execution.** A CPU calculation and a shader can differ through
contraction, reassociation, intermediate precision, subnormal handling,
transcendental approximations and reduction order. Record assumptions that
affect the claim. Compare with a more accurate or independently derived
answer. A compiler mode alone cannot establish equivalence. Exercise a
non-symmetric matrix with translation to detect a layout mismatch hidden
by identity matrices. The native CPU–Slang matrix exchange uses row-major
storage and row-vector multiplication. Check each convention separately.

**Capability selection.** Verify required format operations, feature levels,
binding limits, shader features and dispatch sizes before selecting a path.
Record why a candidate was excluded. A software adapter can exercise
correctness checks within its capabilities. Establish throughput, latency
and memory behavior on the intended hardware with the actual method active.

**Publication and completion.** A task finishing, a queue accepting work,
GPU completion and successful readback are distinct observations. Track
the allocation generation and last use on every relevant queue. Fence
values from different timelines have no common ordering without an explicit
dependency. A resource barrier and a cross-queue wait address different
parts of the handoff.

For example, the copy queue uploads a page. A graphics pass waits for that
upload and accesses the ready page. A compute reader may still be using it
when the graphics pass finishes. Protect the bytes, descriptors and mapping
until all readers finish, or establish a join that proves the same fact.
Device loss invalidates device-backed claims. Recover from valid inputs or
report failure without accepting work from the previous device lifetime.

**Capacity.** State an upper bound or a checked growth policy for queues,
indirect arguments, counters, recursion, scratch space and amplification
from one input into many outputs. Check capacity before writing. On overflow
preserve required coverage through a declared fallback, retry or report
incomplete work. Measure transfers, synchronization, storage traffic and
peak backing alongside arithmetic cost.

### Physical models

Name the physical quantity before choosing a storage format or slider.
Distinguish a measured value, a parameter of an idealized model and an
artistic control. Preserve the author's units across the Inspector, import,
animation, simulation, shaders and capture metadata. Convert once at an
identified boundary.

#### Motion and contact

| Quantity | Convention |
| --- | --- |
| Position and motion | Metres, metres per second and metres per second squared in a named frame. Express angular rates in radians per second about a stated axis. |
| Inertia | Mass in kg, center of mass in a stated frame and inertia tensor in kg·m² about a named point and basis. Keep the visual pivot independent. |
| Interaction | Force in newtons, impulse in N·s and torque in N·m. Specify point of application and duration. |
| Contact | Identify both shapes, pose times, normal direction, separation sign, tolerance and the interval tested. State the friction, restitution and combination rules in use. |

State which system drives a pose. An authored transform, animation target,
kinematic motion and simulated body can all describe the same entity.
Define the handoff of position and velocity when control changes. Recompute
or invalidate dependent mass properties and collision shapes after scale
or geometry changes. A teleport needs an explicit policy for contacts,
velocity and motion history.

Separate a broad-phase candidate from confirmed contact. A discrete overlap
at the end of a step cannot establish that a fast body never crossed a thin
wall. Declare when sweeps, substeps or continuous collision are needed.
Expose the supported speeds, sizes, step lengths and solver tolerances for
the claim. Qualify drift and penetration over time as well as a single tick.

**Control.** In free space, a 2 N·s impulse through the center of mass of
a 2 kg body changes its velocity by 1 m/s along the impulse. Apply it once.
Rendering twice between ticks must leave the result unchanged.

#### Light and color

Keep radiometric energy quantities and photometric, vision-weighted
quantities distinct. A conversion between them requires a declared spectral
or color model. Report what the RGB channels encode and how to recover
the physical quantity from any scaling or pre-exposure.

| Role | Radiometric quantity | Photometric quantity |
| --- | --- | --- |
| Total emitted power | Flux in W | Luminous flux in lm |
| Point or spot emission per solid angle | Intensity in W/sr | Luminous intensity in cd |
| Light incident per unit area | Irradiance in W/m² | Illuminance in lx |
| Directional flow per projected area and solid angle | Radiance in W/(m²·sr) | Luminance in cd/m² |

The native controls use illuminance in lux on a plane perpendicular to the
incoming direction for a directional light, intensity in candela for a point
or spot light and luminance in cd/m² for surface emission. Specify the angular profile,
emitting sides, emitting area and range falloff where applicable. A finite
range fade is an explicit modeling choice. Near a singular source, declare
the exclusion, finite emitter model or regularization used.

Use scene-linear RGB with Rec.709 primaries and D65 white as the baseline
for RGB comparisons. Identify a different working space and its conversion
when used. For linear RGB in that basis, use
`Y ≈ 0.2126 R + 0.7152 G + 0.0722 B` for relative luminance. When a physical
intensity and a tint are independent, scale a valid tint to unit Y before
applying the intensity. Handle black or invalid tint without division by zero.
An authored RGB quantity that already includes amplitude keeps that amplitude.

Decode color transfer once before linear-light filtering. Identify primaries,
white point, transfer, range, alpha association and channel meaning at
image boundaries. A normal, roughness or mask channel follows its own data
encoding. Preserve scene-linear values above display white. Make exposure,
tone mapping, gamut mapping and display encoding separately identifiable.
Read back the pre-exposure scale when comparing values from different frames.

**Lighting control.** In vacuum, an ideal 100 cd point source at 2 m gives
25 lx on a perpendicular receiver. Tilt the receiver until the direction
to the source is 60° from the normal. It now receives 12.5 lx. An ideal
diffuse reflector with reflectance 0.5 then has
luminance `0.5 × 12.5 / π ≈ 1.9894 cd/m²` from this source. Exclude ambient
light, occlusion, range fades and display processing. Check each intermediate
quantity to isolate distance, cosine and diffuse normalization errors.

#### Scattering and media

Use directions pointing from the surface toward the previous vertex and
toward the next vertex when evaluating a scattering event. Convert incoming
ray directions accordingly. State whether a returned value includes the
projected cosine, sampling weights or visibility. Compare like quantities
at the [transport boundary](#light-transport).

For a passive, non-emissive model, test energy balance across reflected,
transmitted and absorbed energy under its declared measure. Check reciprocity
where the model predicts it. For refraction, name the incident and transmitted
media, indices of refraction and transport convention. Test normal incidence,
grazing angles and total internal reflection. Distinguish an oriented interface,
a thin sheet and a closed volume. A normal map cannot move a medium boundary.

For participating media, state whether coefficients are per metre or
integrated over a segment. In a homogeneous medium with extinction σ in
inverse metres, unscattered transmittance over distance d is `exp(−σd)`.
It is one at zero distance and multiplies across adjacent segments. Treat
in-scattering and emission separately. Use these limits to check atmospheric
and volume approximations wherever that model applies.

Other physical domains declare equivalent assumptions as they become active.
For example, distinguish a dimensionless audio sample from calibrated sound
pressure. State the sampling rate, channel interpretation and gain reference
before comparing levels. Visual effects can be purely authored motion.

### Data and persistence

Follow the [information model](#information-model) across every handoff.
Resolving an ID, reading a payload, accepting a change and durably saving
it are separate operations. Each can succeed while the next remains pending.

Keep the value and its validity separate. A zero value, a proven absence
and an unknown result must remain distinguishable through a cache lookup,
GPU readback, automation response and capture. For example, an empty hit
list can be complete for the loaded cells and incomplete for the requested
World region. Report the scope actually examined.

| Boundary | Invariant |
| --- | --- |
| Schema | Identify the type and format version, field meaning, required and optional values, units, defaults and valid combinations. Distinguish absence, explicit zero and an inherited value. |
| Stored representation | Define widths, byte order, string encoding, ranges and references. Serialize defined values. Process pointers, uninitialized padding, device addresses and transient handles carry no durable meaning. |
| Source conversion | Retain source identity, content revision, import options, builder identity and known losses. Validate counts, indices, relationships and bounds independently of decode success. |
| Snapshot or delta | Bind the payload to its owner, lifetime and revision. Apply a delta only to its declared baseline. Detect gaps, duplicates and obsolete replacements. |
| Derived result | Key by all result-changing inputs, including interpretation, settings and relevant dependencies. Verify compatibility before reuse. Sharing bytes confers no shared authority to edit. |
| Durable publication | Define the commit point and recovery behavior. A reader must observe a complete previous or new transaction. Preserve the recoverable baseline on failure. |

Validate staged changes before replacing live state. Reject cycles where
the relationship requires a hierarchy. Define cycle handling for graphs
that permit them. Preserve unresolved references for repair when possible.
An incompatible schema must produce a clear diagnostic. Native formats
can evolve under the [project compatibility policy](#direction).

**Recovery check.** Interrupt a save after writing new payloads but before
publishing the catalog, then again after publication. Reopen and verify
references and contents, including shared dependencies. Evict derived data
and repeat. A recovery test must distinguish missing original data from
products the engine can regenerate.

### Time, authority and change

A saved asset revision, unsaved edit, World revision, simulation tick, render
sample, presentation and GPU completion fence answer different questions.
One tick can feed many views. A view can skip publications or redraw without a
tick. A submitted frame can outlive its view.

Use a monotonic clock for elapsed work. Name the clock and epoch for each
timestamp. Correlate devices explicitly before comparing timestamps. Define
the simulation step, time scale, pause behavior, catch-up limit and treatment
of excess elapsed time. Report discarded time or backlog. Consume an input
edge once in its assigned context. Interpolation identifies the two states
and fraction it uses. Presentation cannot advance authoritative simulation.
A restart creates a new lifetime even when its first tick is again zero.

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

Under sustained load, reserve time for input and simulation and let admitted
background work make progress. When work cannot advance, expose the waiting
dependency, budget or cancellation. A second viewport must not advance a
shared simulation twice. A slow GPU can skip intermediate presentations while
the World continues to advance.

### Resources and caches

| Decision | Owner |
| --- | --- |
| What must a request deliver? | Each reader states its required coverage, desired quality and acceptable degradation. |
| Is a product valid, and what can replace it? | The producing domain defines valid representations and which alternatives meet each reader's requirements. |
| Which requests fit together? | Shared resource management combines demand across views and domains, admits competing allocations and decides which optional detail to retain or evict. |
| How does admitted data reach its readers? | Streaming schedules reads, preparation and transfer. The domain publishes ready mappings after checking the result. |
| When can device memory be reused? | Graphics tracks submitted work and completion. Release requires both GPU completion and the end of outstanding reader claims. |

Each persistent product has one owner. Specify its key, inputs and revisions,
readers, validity domain, error allowance, invalidation triggers, byte budget,
eviction order, fallback and retirement condition. An address or descriptor
index is insufficient identity.

Protect required coverage for admitted readers before allocating memory for
optional detail. A view's local quality budget limits what that view requests.
Lowering the budget or closing the view changes only that view's demand.
For example, a distant view can request a coarser mip while a close view
still needs the finer levels. The distant view cannot evict those levels.
Under memory pressure, shared resource management decides which optional
detail to release. Report the resulting loss of detail to affected readers.
If required coverage no longer fits, report the unmet requirement.

Reuse compatible backing. A disabled method stops generating exclusive work
and releases exclusive resources after safe retirement. A retained shared
product must identify its remaining reader. Explicit spare capacity needs a
named budget and release rule.

Report requested and resident payload separately from physical allocations,
heap backing, transient staging, outstanding generations and device usage.
Count shared backing once. Include old and new allocations at replacement
peak. An eviction pending retirement can still occupy those bytes. Account for
CPU source retention, worker scratch and disk caches separately. Budget denial
must lead to a defined result, including under simultaneous demand from several
views.

For example, a Play view and two Lab views may need geometry pages, texture
levels and a shadow update while a reimport holds old and new data. Count
shared allocations once across all three views. Preserve required coverage
and report deferred refinements to the affected readers. If a measured run
requires detail that cannot be supplied, wait within its declared limits or
report the unmet condition. A cheaper fallback changes what was measured.

## System dependencies

Start with a result someone needs. To explain a missing shadow, follow the
light sample back to the receiver, eligible casters, pose and mask. To find
the impact of changing that mask, follow its readers forward through shadow
visibility, lighting and any history that used the result.

The tables below describe intended handoffs. Read a row from **inputs** to
**result** to **readers**. A reader needs the result only when the operation
uses it. For example, a thumbnail of a texture can decode its image directly.
A lit mesh thumbnail needs a camera, surfaces and lighting. Neither operation
requires starting gameplay.

| Follow this question | Start here |
| --- | --- |
| Which facilities can several systems use independently? | [Shared services](#shared-services) |
| How does a file or edit become usable content? | [Content and authoring](#content-and-authoring) |
| Which state belongs together at a particular time? | [World evaluation](#world-evaluation) and [simulation](#simulation-and-other-domains) |
| Which inputs determine a pixel? | [Rendering dependencies](#rendering-dependencies) |
| What changes when the same operation runs in another host? | [Hosts and tools](#hosts-and-tools) |
| Which work can start now, wait or survive a change? | [Feedback and ordering](#feedback-and-ordering) and [change impact](#change-impact) |

**Separate three kinds of dependency.** A code dependency gives a caller
access to an interface. A data dependency names the particular input used.
An execution dependency orders a producer and reader when their accesses
require it. A World can publish a pose to a renderer without importing the
renderer. Two readers of that immutable pose need no ordering between them.
A stored reference can require validation at save time without requesting
runtime residency.

Keep the [relationship kinds](#dependencies-and-invalidation) distinct.
The [source boundaries](ARCHITECTURE.md#system-boundaries) describe the
implementation. A row here can span libraries, use a standard facility or
describe a future capability. It imposes no requirement to create a module,
global service or intermediate buffer.

**For each handoff**, the producer declares identity, input versions,
meaning, coverage and validity. The reader declares the scope, accuracy,
freshness and readiness it requires. Record the version actually used,
including any substitution. Preserve the result through its last read.
If a prerequisite is missing, choose a declared alternative, wait within
the operation's limits or report what cannot be answered. A disabled path
can release only its own demand.

**Share at the narrowest level that answers both requests.** Two linked
lamps can share an immutable mesh while using different materials. Two
views can use one pose while choosing different detail. Two methods can
share a visibility result only if the connection, population, material
rules, time and error allowance agree. Sharing a source ID alone proves
none of those conditions.

| Scope of reuse | Examples | Check before sharing |
| --- | --- | --- |
| Across projects or sessions | Engine Content, compatible immutable cooks | Source identity, interpretation, builder and access to the matching payload |
| Within a device lifetime | Texture backing, geometry pages and pipeline objects | Device generation, layout, usage, synchronization and remaining readers |
| Within a World observation | Poses, placed bounds, light and instance data | World lifetime, placement, evaluation stage, revision and region |
| Within a view or sequence | A selected cut, projected footprint, motion and temporal history | Camera, output, actual surface, sample domain and compatible prior state |

### Shared services

The [core primitives](#core-primitives) supply values, math, containers,
paths, allocation, synchronization and diagnostics wherever needed. Keep
domain policies with the callers. In particular, Core can execute an asset
job without learning the asset schema.

| Provider | Inputs | Result | Readers |
| --- | --- | --- | --- |
| Platform | Host requests and OS events | Native windows, device events, clocks, files and I/O completions | Hosts, input routing, storage, streaming and profiling |
| Execution and memory | Owned or protected inputs, prerequisites, priority and limits | Admitted work, storage, completion, cancellation or failure | Importers, builders, simulation, renderer and tools |
| Type metadata and reflection | Domain declarations, field types, defaults and validation hooks | Inspectable schemas and permitted operations | Serialization, commands, Inspectors, scripting and graph tools |
| Configuration | Typed definitions, values by scope and allowed overrides | Requested values with provenance and validation results | Project, World, editor and frame resolvers |
| Graphics | Device request, resource descriptions, encoded work and synchronization requirements | Capabilities, allocations, submissions, readbacks and completion evidence | Resource management, renderer, UI compositor and diagnostics |
| Shader and pipeline preparation | Shader sources and dependencies, specialization, compiler options, bindings and device features | Compiled code, checked layouts, pipeline readiness or diagnostics | Rendering providers, GPU processing and UI drawing |
| Resource management | Reader demand, costs, physical usage, replacement peaks and retirement state | Admission, limits, denials and release eligibility | Streaming, domain caches and frame planning |
| Streaming | Admitted requests, storage locations, domain decoders and transfer capacity | Prepared payloads and transfer status for domain publication | World cells, geometry pages, texture levels and other streaming readers |
| Diagnostics and profiling | Owner, task, revision, view and submission identities with events and measurements | Correlated work, failures, waits and costs | Host reporting, editor diagnostics, Experiments and qualification |

Configuration supplies intent. The owner responsible for an operation
resolves it against the current content, capabilities and budget. A shared
allocator can deny a request. Only the domain and its reader can decide
whether a smaller result still answers the question.

### Content and authoring

| Provider | Inputs | Result | Readers |
| --- | --- | --- | --- |
| Project storage | Project location for reads, validated changes with expected versions and payloads for writes | Recoverable catalog generation and stable access to its referenced data | Project open, authoring, import and streaming |
| Catalog and Engine Content | Saved project inventory and read-only engine definitions | ID, path, type, dependency and provenance lookup | Documents, Content Browser, builders and runtime resolution |
| Import and reimport | Source bytes, conventions, settings, prior member identities and overrides | Staged native assets, relationships, correspondence and diagnostics | Project authoring session and import review |
| Project authoring session | Saved baseline, current documents, edit targets and validated commands | Coherent working changes, shared history, dirty state and save requests | Editors, storage, previews, Play launch and Experiments |
| Component and asset types | Field metadata, domain constraints, reference semantics and permitted edits | Validated values, dependencies, serialization and change information | Import, authoring, Scene composition and World instantiation |
| Scene composition | Root Scene, linked sources, placement paths, bindings and overrides at chosen revisions | Resolved hierarchy, stable member identities and unresolved dependencies | World instantiation, source editing, validation and inspection |
| Domain cooks | Resolved inputs, interpretation, product requirements and builder versions | Rebuildable products with compatibility keys and known losses | Derived data cache, streaming and domain readers |
| Graph authoring | Typed ports, document operations and domain rules | Validated connections and diagnostics for the domain compiler | Material, procedural or behavior tools where supported |

The editor reads the working overlay on the catalog. A saved-only process
can start from a committed generation. A [Play launch](#play-in-editor)
can capture unsaved state. A [preserved run](#runs-and-reproduction) needs
recoverable inputs. Each reader identifies its choice before resolving
dependencies. A later request for the latest asset must never silently
replace one of those pinned inputs.

Share graph editing and validation mechanisms where useful. Each domain
defines legal cycles, types and evaluation. A material graph can produce a
surface definition. The render graph orders device work. Changing a material
parameter need not rebuild either graph if the existing structure remains valid.

### World evaluation

| Provider | Inputs | Result | Readers |
| --- | --- | --- | --- |
| Runtime session | Mode, chosen starting state, settings, clock and activation requests | Independent World lifetimes, enabled systems and update contexts | World systems, hosts, previews, Simulate and Play |
| Time and update coordination | Elapsed or controlled time, step policy, pause state and ordered input | Tick intervals, evaluation times and interpolation context | Runtime systems, previews, replay checks and presentation |
| TajsECS and entity hierarchy | Resolved members, component schemas and accepted structural changes | World-scoped handles, component queries and ordered relationships | Transform evaluation, simulation, extraction and inspection |
| World membership | Logical identities, layer state, streaming sources and available regions | Active population, exclusions and missing coverage per operation | Simulation, spatial queries, extraction and tools |
| Transform and pose evaluation | Parent relationships, local values, authoritative motion and deformation | Placed transforms, evaluated poses, bounds and valid previous correspondence | Geometry, collision, cameras, lights, audio and tools |
| Camera evaluation | Selected component or navigation camera, transform, lens, viewport and origin | View and projection, ray mapping and previous-view correspondence where valid | Visibility, detail demand, picking, reconstruction and capture |
| Spatial indexing | Population, evaluated bounds, query domain and change history | Candidate sets with region and validity information | Visibility, collision, navigation, ray builds and editor queries |
| World publication | Agreed evaluation stage, member identities, poses, bindings, lights, environment and changes | Coherent observations and deltas for a known baseline | Render extraction, audio, tools, capture and downstream queries |

The [simulation systems](#simulation-and-other-domains) operate on the
World at named stages. A physics step can read starting transforms and
provide new body poses. The published pose identifies which result won.
Readers can use different subsets of the same state. A camera-visible
instance list has insufficient scope for an audio listener, navigation
agent or off-screen caster query.

### Rendering dependencies

Start from the requested outputs, including debug views and any future
refresh that needs work now. Follow inputs backward until every required
product has an available producer or an explicit failure. A [FramePlan](#rendering)
records the selected combination. The tables describe possible paths through
that combination. A single implementation may supply several results.

| Provider | Inputs | Result | Readers |
| --- | --- | --- | --- |
| Scene extraction | World observation, region and reader requirements, referenced products | Stable instance and section identities, poses, bindings, lights, media and change ranges | Planning, geometry, material and light preparation |
| TajsRenderer | View request, extracted state, intent, capabilities, valid caches and admission results | Effective settings, selected providers, required products and reader lifetimes | Render graph, diagnostics and capture |
| Render graph | Pass declarations, external inputs, resource accesses and required outputs | Ordered work, synchronization and transient lifetimes | Graphics submission and profiling |
| Texture processing and streaming | Image and binding semantics, sampler requirements, cooked products and demand | Published levels, sampling metadata and unmet detail | TajsMaterials, deformation, environment, tools and UI |
| TajsGeometry | Evaluated sections, deformation, material requirements, reader regions and resident coverage | Per-reader representations, correspondence, bounds, draw or build inputs and refinement requests | Raster, TajsBVH, shadows, GI and picking |
| TajsBVH | Eligible geometry, transforms, bounds and update history | Valid acceleration structures and traversal candidates | TajsRT and compatible spatial queries |
| TajsRT | Ray interval, population, geometry, acceleration when used and hit acceptance rules | Intersections, visibility or transmittance with completeness | Camera rays, shadows, transport, selection and comparisons with other paths |
| Primary visibility | Camera samples, eligible geometry, raster or ray provider and applicable material coverage | Winning surface identity, depth and reconstruction data or a classified miss | Shading, guides, picking and diagnostics |
| Surface reconstruction | Winning primitive, placement, matching vertex data, sample coordinates and pose | Position, geometric and shading frames, UVs and footprint information | Material evaluation, receiver queries and guides |
| TajsMaterials | Resolved bindings, texture views, procedural inputs, hit attributes and footprint as required | Coverage, displacement, surface response, emission or boundary properties | Geometry evaluation, hit tests, light preparation and shading |

**Separate the material questions.** A displacement input can change
geometry before a hit exists. A mask can reject a candidate before the
winner is known. A roughness signal may only be needed for shading. Publish
the binding requirements early enough to plan each operation. Making every
candidate depend on a fully shaded winner would create a cycle.

| Provider | Inputs | Result | Readers |
| --- | --- | --- | --- |
| Light and environment preparation | Evaluated emitters, emissive geometry, material signals, sky and sampling policy | Light samples, distributions, background and incident environment data | Direct lighting, GI and path integration |
| Direct lighting | Surface response, light samples, weights and visibility for each enabled connection | Direct diffuse and specular estimates | Lighting composition and integrators |
| TajsShadows | Receiver, light connection, eligible casters, coverage and transmission | Visibility or transmittance for that connection | Direct lighting and integrators requesting that connection |
| TajsGI | Surface response, incident lighting, available scene queries and validated reuse | Indirect diffuse and specular estimates over declared paths | Lighting composition and diagnostics |
| TajsAO | Declared ambient term, local visibility inputs and scale | Occlusion for that unresolved term | Its designated lighting consumer |
| TajsPT | Camera or initial hit, scattering, emitters, media, successive queries and sampling policy | Path estimates, sample counts and convergence information | Path Transport, Path Reference and comparison tools |
| TajsLighting | Enabled contributions, assignment of paths, visibility and estimator results | Accounted scene-linear contributions and combined lighting | Reconstruction, exposure, raw outputs and comparisons |
| Temporal guides | Current and prior surface correspondence, depth, camera, jitter and origin | Motion, projected depth and validity for matching samples | Reprojection, denoising, upscaling and diagnostics |
| Reconstruction | Requested image, compatible guides, motion, history and validity | Reconstructed image and next history for the view | Post-processing, display and diagnostic capture |
| Post-processing and presentation | Selected image, exposure and display transform, optional UI and destination | Display output or export with processing identified | Editor, Play, headless output and capture |

For example, a camera ray can use TajsRT without enabling ray-traced
shadows. A shadow map can require off-screen geometry even if no ray runs.
TajsPT can integrate an indirect path directly without invoking a separate
GI estimator. An unlit ID capture can stop at visibility if its declared
coverage is available. The [lighting rules](#composing-techniques) determine
what can be combined. An independently computed reference must disclose
any production inputs or code it shares.

### Hosts and tools

| Provider | Inputs | Result | Readers |
| --- | --- | --- | --- |
| Application | Launch mode, project location, arguments and available services | Configured host, validated operation requests and process outcomes | Editor, player, automation and command-line users |
| TajsUI | Host widget tree, layout, style, text, routed input and accessibility state | Interaction events, layout and draw commands | Editor tools, runtime interfaces, Gallery and UI compositor |
| Workspace and specialized editors | Documents, property metadata, selection, focus and UI events | Edit commands, view requests and user layout | Authoring session, viewports, previews and inspectors |
| Viewport and picking | Camera, render view, displayed publication and requested selection semantics | Image and a selection candidate tied to a World and placement | Scene Editor, Outliner, Inspector, gizmos and Lab views |
| Simulate and Play hosts | Launch snapshot, mode, controls and applicable project behavior | Session requests, observation and stop controls | Runtime, inspection, audio and presentation |
| Fixture and Experiment tools | Defined case, procedure, variants, evidence requirements and input revisions | Run request usable interactively or headlessly | Lab, ordinary project tools and automation |
| Capture and diagnostics | Requested products, execution identities, readback completion and measurement context | Images, numeric fields, work records and missing-output reasons | Debug views, comparisons and performance analysis |
| Reference and qualification | Defined claim, recoverable inputs, independent expectations, measured outputs and uncertainty | Scoped conclusions and reasons to recheck | Research, adoption decisions and regression checks |

An Inspector can request a change while a viewport is closed. A headless
import can run without a render device when its products are CPU-only.
A headless GPU comparison needs Graphics and the requested providers while
the editor workspace stays optional. A game menu can use TajsUI without
the document system. Keep these choices visible when composing a host.

**Command routing.** Resolve the target while the initiating context is
known. A widget, shortcut or automation command goes through the same
validation for the operation. Only the project authoring session commits
an authored edit. A gameplay action goes to the owning runtime session.
Focus and docking changes cannot retarget an outstanding operation.

### Feedback and ordering

Give each feedback path an explicit boundary. A dependency on the result
currently being computed needs a defined iteration with initialization,
limits and failure behavior, or a different split of the operation.

| Feedback | What can proceed now | What can change later |
| --- | --- | --- |
| GPU detail requests | Draw from a published, complete representation within the reader's allowance. | CPU admission and completed uploads can change a later mapping after revalidation. |
| Budget denial | Resolve a feasible plan or report the unmet requirement before submitting dependent work. | Another request can retry after capacity changes. Avoid repeatedly requesting the same rejected plan. |
| Animation and physics | Read a named starting pose and apply the declared drive policy. | Publish the resolved pose and pass valid contact or motion results to the next consuming stage. |
| Temporal rendering | Use compatible prior observations or initialize without history. | Make the new history available only to a compatible successor. |
| Editor preview | Display a working value under the current edit target. | Commit one transaction or cancel. A delayed preview cannot reinstate a canceled value. |
| Picking | Decode the displayed identity against the publication that produced it. | Resolve the intended target in the current document before editing. Reject an expired or ambiguous mapping. |

Keep the first usable state explicit. The first frame needs a way to
obtain initial geometry coverage and discover missing pages before feedback
exists. It can start without temporal history. A Scene can be inspected
before any gameplay tick. The [component lifecycle](#component-and-system-lifecycle)
and [machine contracts](#machine-and-execution-model) govern teardown and
in-flight work.

For example, the planner can inspect binding metadata and candidate costs
before texture payloads are resident. Admission returns what can be funded.
The resolver selects a feasible plan from those answers. Later GPU feedback
can refine the next request. Waiting for the current draw to reveal which
inputs must be bound before that same draw would deadlock this sequence.

### Change impact

Follow actual reads from the changed value to affected results. Include
the previous influence of a moved or removed input. Check [surface changes](#what-changes-invalidate)
separately. A retained input can be physically shared even when its readers
must produce different answers.

| Change | Reconsider | Preserve when still valid |
| --- | --- | --- |
| Rename or move an asset | Catalog paths, browser, search and any explicitly path-dependent inputs | ID-based references, placements and content-derived products |
| Reimport a skeleton or mesh | Member matching, clip targets, skin bindings, material slots, correspondence, collision and derived products | Unrelated working edits and previously pinned Play or capture inputs |
| Edit a linked Scene source | All placements using the changed version, local override validity, bounds and regional membership | Independent placements of other sources and unrelated overrides |
| Sculpt terrain or open a hole | Surface samples, adjacent seams, anchored objects, scatter, collision, navigation, shadows and indirect influence | Distant regions whose dependencies exclude the changed area |
| Change a layer or unload a cell | Participation, query completeness, subscriptions, retained state and remaining reader demand | Logical references, other Worlds and independently needed backing |
| Change a light, sky or emissive material | Light selection, distributions, affected visibility and radiance caches, accumulation and exposure | Geometry and acceleration inputs unaffected by the edit |
| Change the active method or output | Required providers, pipeline variants, guide demand, compatible history and effective cost | Products still required by another method or view |
| Change a shader interface or compiler target | Reflected layouts, bindings, pipeline compatibility, dependent caches and evidence | Original assets and CPU results independent of that interface |
| Close a viewport, stop Play or replace a device | Expired destinations, pending work, subscriptions, device generations and last-reader retirement | Authored state and compatible products outside the ended lifetime |
| Change a Fixture, reference or error limit | Which claims earlier runs can support and which comparisons need repeating | Original evidence with its recorded conditions |

**Example — two uses of one leaf.** A material preview and a running game
can share source pixels. The author changes the previewed material's cutoff.
The working binding now differs from the one captured at Play launch.
Recheck mask-dependent mips, camera coverage and shadows for readers of
that edit. Keep the playing game's binding and the old backing it still
needs. A mip chain independent of the cutoff can remain shared. Undo during
a rebuild changes the active request again. Check the completion against
that request before publishing it.

### Dependency checks

For a proposed dependency, verify the smallest useful workflow in both
directions. Remove the input and observe the declared failure or fallback.
Remove the last reader and verify that exclusive work stops and backing
retires safely. Include a second reader to catch premature release.

| Exercise | Trace to inspect | What would reveal a broken boundary |
| --- | --- | --- |
| Reimport a moving cutout, then inspect one shadow | Source member → binding and pose → caster coverage → light connection → direct contribution | Camera and shadow silently use incompatible poses, or a stale cook replaces an edited binding |
| Sculpt a path and start Simulate before its navigation rebuild finishes | Terrain edit → affected regions → collision and navigation readiness → query | An old route is presented as current through a new hole |
| Open a material preview, change its light and close it during a texture upload | Preview World → view demand → shared upload → last reader | The authored Scene's light changes or its texture disappears |
| Switch from a shaded view to object IDs | Requested output → effective plan → coverage reads → identity → selection | Lighting still runs without a reader, or an expired draw index selects a different entity |
| Run one Fixture in the Lab and headlessly | Input revisions → effective providers → completed observations → comparison | A workspace preference changes a supposedly matched result or a fallback is credited to the requested provider |

## Projects and assets

The Content Browser, importers, commands and editors use one inventory for
project-owned assets and the same lookup for [Engine Content](#engine-content).
Create, rename, move, delete and reference by stable identity. Folders and
filtered views show the same hierarchy. Moving an asset preserves references.
A missing startup Scene must leave the project openable for repair. Never
silently choose another startup asset.

### Asset ownership

| Operation | Authority |
| --- | --- |
| Browse and resolve | The Content Browser presents the project's catalog and working changes. Search indexes and thumbnails can be rebuilt from that inventory. |
| Import and reimport | The importer interprets source members and proposes changes with provenance. The authoring session validates and accepts the transaction. |
| Edit | The asset type defines legal values and relationships. The document holds working state. The specialized editor supplies controls. |
| Save | Project storage publishes the validated catalog changes and required payloads together. A storage location can change without changing an asset ID. |
| Cook | The product owner specifies the representation and its inputs for the intended readers. Asset processing runs the build and can reuse matching cached results. |

For example, one building file can produce a Scene, meshes and materials.
The import record relates source members to their project IDs. Moving a
material in the Content Browser changes its virtual path. Relocating the
original file changes where reimport looks. Recooking a mesh can replace
its cluster pages while leaving both paths and authored content intact.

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

### Publishing an edit

**Accept an authored change atomically.** Validate the affected assets,
references and overrides together. An edit, import or reimport either applies
as one undoable action or leaves the previous graph intact. Saving that
action and preparing its runtime products have separate completion points.

**Publish runtime products progressively.** Each consumer defines which
inputs must agree, how fresh they must be and what to do while a replacement
is pending. For example, reimport a building with a taller roof and a new
facade. The author sees one edit. Its effects reach different readers.

| Reader | What must agree |
| --- | --- |
| Surface evaluation | Mesh sections, material assignments and attributes must match. A ready building can appear while independent buildings are still preparing. |
| Shadows | The taller roof can cast a shadow across the street. Recheck affected light connections in the old and new regions of influence, including receivers on other buildings. |
| Indirect lighting | The facade can change the light reaching nearby rooms. Invalidate affected cached lighting even where the receiving geometry stayed unchanged. |

Use the smallest coherent replacement for each reader. If an interactive
view permits delayed lighting, report the stale contribution until it catches
up. A comparison requiring current lighting must wait or report incomplete
inputs. Unaffected parts of the city can remain in use.

Undo can arrive halfway through preparation. Recheck the destination and
inputs before each publication. Stop accepting superseded results and keep
already published versions safe for their [remaining readers](#resources-and-caches).

### Saving and undo

**One history per open project.** The
[project authoring session](ARCHITECTURE.md#how-edits-become-durable)
(`ProjectAuthoringSession`) records and restores whole actions. Each document
holds its working state and shows the transactions affecting it. Tabs, detached windows,
inspectors and commands all use the same session. Closing a view or saving,
including the first save, preserves history. Reopening the project starts
a fresh Undo history.

**Undo and Redo follow the active edit target.** Move a chair in Campus,
edit a material in its own editor, then return to Campus. Ctrl+Z undoes
the chair move. The material edit stays in place. During **Edit Source in Context**,
Undo follows the linked source. The author can also open project-wide history
to review, undo or redo actions across the project.

**Any affected document can request the whole action.** For example, import
a building and place it in Campus in one action. Undo from Campus or from
the imported building's document removes the placement and all assets created
by that action together. Redo restores them together. The project authoring
session records the action once, regardless of which view initiated it.

Show the proposed action and every affected document before applying it.
Undo and Redo can skip independent work. If a dependency prevents restoring
the whole transaction, explain the conflict and leave all documents intact.
If the active target has no eligible action, keep that command unavailable.
Project-wide history is an explicit choice.

| Action | Project history |
| --- | --- |
| Change a transform, property, hierarchy or project setting | One transaction per committed action. A continuous slider or gizmo drag commits once. Cancel restores the starting value. |
| Set, replace or clear the startup Scene | Record the choice as an undoable project setting. If deleting a Scene also changes the startup choice, keep both changes in the same transaction. |
| Rename or move Scenes and project content folders | Restore names, paths and affected references together. Preserve asset identities and earlier history. |
| Create, delete, rename or move assets, import or reimport | Undo the complete action with its reference changes. If one action creates a material and assigns it to a mesh, undo both changes together. |
| Select an object, navigate a viewport or open or close a tab | Changes only the editing context. |
| Change editor preferences | Keep user preferences separate from project history. |
| Save | Advance the saved baseline and preserve Undo and Redo. Undoing a saved edit changes the working state and can make the document dirty again. |
| Simulate or Play | Runtime changes stay in their own session and leave project history intact. |

**Save** publishes the target and required new dependencies. Show what will
be saved together. For a dependency already on disk, keep its saved revision
unless the author includes its edits. If the target needs an unsaved change,
offer a joint save or explain what must be saved first. **Save All** publishes
the dirty set together.

For example, change a shared lamp material and move a chair in a room. Saving
just the room preserves the chair's new position. On reopening, the lamp
uses the last saved material. If the room instead uses a brand new material,
include it in the save so the reference resolves.

Validate references and revisions together. On failure, leave the project
recoverable and the unsaved work visibly dirty. External changes that conflict
with local edits require a decision before replacement. Closing a tab releases
that presentation. Resolve outstanding changes explicitly when closing the owning
document or project.

Longer term, support named project or asset checkpoints and automatic
recovery snapshots separately from Undo. As with explicitly preserved
[Experiment runs](#runs-and-reproduction), show what each retains and allow
retention limits and cleanup. Share compatible backing while protecting
every retained version. Ordinary edits need no permanent archive. These
authoring and research records have separate lifetimes from gameplay saves.

### Engine Content

Every project can use **Engine Content** directly. Browse it in the Content
Browser and reference a built-in mesh, material or texture by ID. The editor,
Play and headless tools resolve the same IDs and dependencies. A project
saves its references while the engine supplies the built-in definitions.

An engine ID identifies a built-in asset. Its revision identifies the
definition used. Keep the ID stable for a continuing asset and never reuse
it for unrelated content. A project cannot shadow an engine ID. The engine
ships the current library and can retire earlier definitions.

When a breaking change affects TajsEngineLab, preserve what the project needs
or update the project and affected fixtures explicitly. A preserved Experiment
run retains the exact built-in inputs it needs, including dependencies, or
identifies an external requirement. Report a missing or incompatible revision
instead of substituting today's definition in a reproduction. Retaining those
inputs creates no obligation to ship old libraries or maintain legacy readers.

Choose **Duplicate into project** to make an editable asset with a new project
ID. The copy keeps its dependency references. Duplicating a mesh, for example,
leaves its default material shared. To customize that material as well,
duplicate it and assign the copy where wanted. For a few property overrides,
create a project material instance with the built-in material as its parent.
Existing users of the original continue to see it unchanged.

The [current library](ARCHITECTURE.md#what-is-saved) provides primitives and
defaults. Extend the same model to [standard research assets](#fixtures-and-experiments).

## Scenes and Worlds

An author can open a lamp Scene alone, link it twice into a room and place that
room in Campus. The same Scene may also be selected for startup. Folder, size
and root count do not determine its role. Detect cycles in Scene inclusion,
missing sources and identity collisions before publishing the hierarchy.

- **TajsECS** supplies live entities and typed components. The entity hierarchy
  owns placement. Evaluate parents before children and validate reparenting
  before changing relationships. A mesh, light and camera can share an entity.
  Use a child for independent placement. Keep geometry pivots with the asset.
  Declare which components participate in authoring, duplication, reference
  remapping, overrides and persistence. Saving a Scene must exclude transient
  runtime components and evaluated poses.
- A containing World evaluates the Scene's camera and environment choices
  and runs simulation. Nested Scenes supply content without automatically
  replacing the active camera, environment, clock or simulation. A
  [runtime session](#sessions-and-worlds) can run several Worlds independently.

### Editing linked instances

Keep the source link when customizing a placement. Show which values and
members are inherited, overridden, added locally or suppressed. Make each
local change reversible without discarding unrelated edits.

| Author's intent | Where the change belongs |
| --- | --- |
| Change a property, assign a target or hide an inherited member | Store the override on this placement. Hiding leaves the member addressable. |
| Attach a local child or add a component to an inherited member | The containing Scene owns the addition and its attachment to that member. |
| Disable or remove an inherited component here | Keep a local override. Reverting restores the component from the current source. |
| Reparent, delete or replace an inherited entity | Use **Edit Source in Context** to change the shared hierarchy, or **Detach** to restructure just this placement. |

If a source member disappears, preserve affected overrides, bindings and
local attachments for repair. Reapply them only to the same returning
identity or through explicit remapping. Detach keeps the placement identity,
gives inherited children local identities and remaps affected references
in the same transaction. Shared mesh and material assets can stay linked.

The [current resolver](ARCHITECTURE.md#registering-an-authored-component)
restricts references from linked members to their own placement. Connections
between placements and the full set of local edits above are design targets.

### World membership

Support a continuous editable world that can stay alive beyond the player's
surroundings. A train can keep its timetable while nobody nearby needs its
mesh. Answer six questions independently for each entity.

| Question | Scope and effect |
| --- | --- |
| Does it exist? | An entity can retain its logical identity while its cell is unloaded. Destruction ends that identity in the World. |
| Is it active? | Evaluate saved Data Layer choices per World. Inactive members and their descendants leave geometry, lighting, collision and navigation products. Preserve authored hierarchy and references. |
| What advances? | Each system declares when it simulates, suspends or delegates ongoing work to a World system. |
| Which representation is needed? | A camera, a shadow query and a physics step can require different products for the same object. |
| What is resident? | Check the actual backing available to each reader. Missing regional data can leave a query incomplete. |
| Is it visible? | Runtime visibility is an authored rendering choice. Viewport hiding affects only that view. An invisible object can still have collision. |

A Data Layer has a stable entity identity. Remap membership within each
linked placement. Show why a member is inactive, including inherited effects.
Keep the authored camera selection available for inspection. Specify the
region, layers and off-camera contributors each query requires.

**Preserve logical state and suspend local simulation by default when a cell
unloads.** A locked Door stays locked. Its live components can be released
and recreated with new handles. Restore the retained state before resuming.
The World owns this state for its lifetime. The project decides what goes
into a gameplay save.

Systems can declare other policies. A fountain can restart cosmetic particles.
A World system can advance the train's route and hand its current position
back to detailed simulation when needed. Make the handoff explicit so both
systems cannot advance the same train twice. Keep Data Layer deactivation
separate from distance-based unloading. The exact pause and resume rules
for layer changes, partitioning and regional LOD remain open.

### Streaming

Share I/O scheduling, memory accounting, publication and retirement. Each
domain decides what to request, when it is usable and what a reader can do
while it waits. Expose demand, budget, progress and fallback separately for
each domain so a single “loaded” flag never has to describe all of them.

| Domain | Unit of demand | What readiness means |
| --- | --- | --- |
| World streaming | A region or cell and the systems that need it | The requested entities or services are available for the specified operation. A visual terrain proxy alone cannot supply collision or gameplay. |
| Geometry streaming | Hierarchy pages and coverage for a particular reader | A valid representation covers the required surface. Report the detail actually supplied. |
| Texture streaming | Levels or tiles of a particular cooked texture product | The binding can sample the published levels with the declared interpretation. Report missing detail or unmet coverage requirements. |

Walking into a building can bring its Door into simulation before the
camera needs the finest mesh or paint texture. Moving closer can request
both without reloading the building. A second viewport can keep the paint
texture in use after the first view leaves. The panel's reference to the
Door alone keeps none of that data resident.

**Combine demand from independent streaming sources.** A player can request
nearby gameplay and collision. A moving train can request the track ahead.
Shadow and GI readers can need off-camera surfaces. Releasing one source
leaves the others' requirements in force.

A detached observer requests visual content by default. Flying away must
leave the player's physics and gameplay running. Let the author explicitly
request simulation around the observer and show when that request affects
the World. Releasing it restores the ordinary demand rules. Observation
alone must never start gameplay in a distant region.

**Operations on unavailable targets.** A Security Panel can unlock an
unloaded Door if the state owner supports that change directly. An operation
that needs the physical Door can explicitly request activation and recheck
the target when ready. Otherwise report why the operation is unavailable.
Never silently queue commands for an absent target. **Go to target** can
request a cell. Opening the Inspector only checks the reference.

### Simulation and other domains

These systems share [World evaluation](#world-evaluation). Identify the
World, region, time and dependencies of every result. A project can use a
subset. Actual update rates and the order of independent systems remain open.

| Provider | Inputs | Result | Readers |
| --- | --- | --- | --- |
| Input routing | Device events or recorded input, focus, capture and action bindings | Ordered actions for the intended context, including release on focus loss | Editor tools, UI, observer controls and gameplay |
| Behavior and scripting | Enabled behavior components, World systems, typed references, actions and events | Validated requests to the responsible World or domain owner | Simulation, spawning, camera control, UI and project logic |
| Animation and deformation | Clips, skeletons, poses, morphs, skinning, time and any physics constraints | Evaluated pose, deformed surface inputs, bounds and valid previous correspondence | Transform evaluation, raster, rays, collision where driven and authoring tools |
| Physics | Active bodies, shapes, controls, forces, constraints and step interval | Simulated poses, contacts, sweeps and overlap results | World evaluation, gameplay, animation and inspection |
| Navigation | Agent requirements, traversable surfaces, obstacles and regional coverage | Traversability, routes and incomplete-region status | Agents, project logic and authoring tools |
| Terrain | Authored surface, placement, sculpt and paint edits, holes and region membership | Versioned surface, affected regions and sampling data | Geometry, materials, collision, navigation, scatter and terrain tools |
| Foliage | Placement recipe, surface samples, overrides, wind and time | Stable placements, variation, motion and bounds | Geometry, shadows, spatial queries and editing |
| Procedural generation | Recipe, parameters, seeds, source versions and requested region | Reproducible content or fields with provenance and bounds | World composition, terrain, scatter, effects and authoring |
| Effects | Emitter state, fields, time, seeds and optional collision or pose inputs | Particles, deformation or volume data with bounds and restart conditions | Visibility, lighting, playback and preview |
| Environment | World clock, atmosphere, celestial parameters and authored overrides | Sun and moon, visible sky and separately identified illumination and reflection products | Lighting, background, materials, effects and tools |
| Audio | Listener and source poses, events, clips, session time and optional acoustic queries | Session-scoped playback and mix | Output device, project controls and preview tools |

Camera detail alone cannot change collision. Check delayed navigation
builds against intervening changes in the affected region. Treat terrain
as an editable Scene object. Its visible surface, collision, navigation
and streamed regions must agree on holes. Preserve foliage identity through
batching and identify which placements depend on a surface edit. Skinning,
morphing, cloth and particles must declare how they affect bounds and history.

An authored Directional Light contributes independently of the Environment.
Refresh only the sky and lighting products whose inputs changed. Isolate
preview and Play audio. The depth of spatialization, acoustic simulation
and audio authoring, along with water, weather and fluid models, remains open.

**Collision.** An explicit collider takes precedence. Otherwise the placement
decides whether to use the mesh's collision policy. Project import defaults
initialize that policy. Retain the author's choice on reimport. A replacement
shape must match its inputs before publication. Show when a simulation still
uses an earlier shape or needs a restart. Queries requiring the current shape
must report when it is unavailable.

**Shared surfaces.** Show the edit target before a brush stroke or property
change. Sculpting a shared terrain locally preserves the other placements.
Editing the terrain asset updates every linked use. Apply the same distinction
to material and scatter edits. Keep any local copy and its reassignment in
the same undoable action.

**Scripting direction.** Readable, diffable text owns the program. A visual
editor may edit a supported subset of that same program. Preserve unsupported
text or decline the edit with a diagnostic. Keep editor-time execution explicit.
Language, execution technology and visual coverage are open. A useful example is a
streetlamp with editable intensity and an on/off event shared by the Inspector,
text editor and Play.

## Runtime

An author can open an empty Scene and press Play. The engine can run that
World without creating a player, controller or HUD. The author can add those
pieces individually or start from an example.

| Owner | Decisions |
| --- | --- |
| Engine runtime | Create and stop sessions and Worlds, manage lifetimes, route input, advance simulation, execute behaviors and publish evaluated state. Supply reusable services such as physics, animation, UI and serialization. |
| Host | Choose the activity and starting inputs, provide windows and views where needed, route focus and expose session controls. The editor also supplies inspection and observer tools. |
| Project | Define gameplay, input actions and bindings, spawning, controllers, gameplay cameras, menus, HUDs, progression and save or checkpoint rules. |

Use **behavior components** for entity-specific logic and **World systems**
for project logic that coordinates entities. A traffic light component can
apply a signal to its lamps. A traffic system can coordinate an intersection
and continue to own the timing plan as individual lights come and go.
Expose typed inputs, references and configuration for both. The scripting
language and native project interface remain open.

Separate the [current Play demo](ARCHITECTURE.md#play-and-simulation) from
reusable services. Projects or optional tools choose movement controls,
which characters change clips, lighting experiments and sample audio.
The animation service transitions the requested characters. Physics follows
[simulation demand](#streaming) independently of a preview camera.
A project decides what survives a gameplay restore and how to reconstruct it.
A generic Play session has no built-in checkpoint slot.

### Sessions and Worlds

Start a session with an explicit mode, selected root Scene, settings and
input revisions. Instantiate the root in a fresh World, resolve placements
and bind required inputs before activating their consumers. Report missing
requirements. An optional or unloaded reference can remain unresolved.
Enable gameplay only in Play or an equivalent gameplay host.

One World usually suffices. A game can run its main World and an independent
inventory preview in the same session. Each has its own identity, entities,
clock, simulation and system instances. The preview can rotate an item while
the game is paused. Another camera on the game, a linked Scene and a loaded
cell all use the existing World.

Share immutable assets and compatible products. Exchange state between
Worlds explicitly, for example by passing an item description to the preview
and resolving it there. A live entity handle belongs to its originating World.
Closing the preview releases its demand while the game continues. Ending
the session stops every World it owns.

### Component and system lifecycle

These guarantees apply to components and systems with live work. A component
that only holds data needs no callbacks.

| Transition | Guarantee |
| --- | --- |
| Create | Assign the owner and live identity. Establish initial values before exposing the instance to other work. |
| Initialize | Bind dependencies and prepare local state. Report failure or pending requirements before activation. |
| Activate | Begin participation once required inputs are usable and the mode permits it. |
| Run | Process events or updates against declared inputs. Publish changes through the owning World. |
| Suspend and resume | Pause participation while retaining the instance. Revalidate dependencies before resuming. |
| Deactivate | End active or suspended participation. Release subscriptions and active demand. A retained instance may activate again. |
| Destroy | End the lifetime, invalidate handles and reject late results. Release remaining state after its final readers finish. |

Stop accepting new work before teardown. Deactivate consumers while the
services they need for cleanup are still available. Clean up partially
initialized instances even if they never activated. A delayed result from
the previous session cannot target a replacement at the same tick. When a
restore replaces a World, give the replacement a new lifetime.

Declare which inputs an update reads, who can write each result and when
other systems can observe it. The exact schedule for input, gameplay,
physics, animation and publication remains open, including update rates,
ordering of independent work and assignment to threads.

### Repeatable simulation checks

For a test or Experiment, record the starting state, build, ordered inputs,
time steps, seeds and observations that matter. Compare repeated runs under
the stated conditions and tolerances. Identify any omitted state. Matching
camera motion alone says little about contacts or cloth. These checks do
not require a gameplay save system or general determinism across builds
and devices.

## TajsUI

TajsUI is the engine's shared user interface framework. It powers editor
workspaces and runtime interfaces such as menus and heads-up displays (HUDs).
A game can use it without loading the editor. Each host supplies its own
content, commands, styling and interaction context.

| Responsibility | Owner |
| --- | --- |
| Widgets, layout, text, styling, focus, hit testing, input routing, accessibility and drawing | TajsUI |
| Native windows, device input and OS integration | Platform |
| GPU submission and resource lifetime for UI drawing | Graphics |
| Tabs, splits, drop previews and moving dockable content across windows | TajsUI supplies the interaction and layout mechanisms. The host chooses the contents and allowed destinations. |
| Organizing editors and panels, choosing an edit target and submitting a property edit | Editor using TajsUI controls. The project authoring session records the transaction. |
| Opening a pause menu, showing player state and dispatching a gameplay action | Project using TajsUI controls and World operations |

For example, the Inspector and a game menu can use the same slider. The
Inspector previews a change and submits one undoable edit. The menu routes
the chosen value to the live session. The slider understands value changes,
commit and cancellation. It needs no knowledge of either destination.

Keep stable item identity through filtering and multi-selection. Use common
rules for keyboard navigation, pointer capture, drag thresholds, drop
validation and cancellation across controls, popups and detached windows.
When focus changes, release held input so a gesture cannot leak from a menu
into gameplay or from a viewport into an editor command.

The TajsUI Gallery exercises production widgets, menus, popups, drag and
drop, and docking across windows. Include disabled, mixed and error states.
A reusable control should work there without an open project. Keep screen
overlays out of scene lighting, exposure measurement and path accumulation.

## Authoring and Play

- Make project discovery and opening straightforward. Show real progress for
  required startup work. Prepare everything else without blocking entry.
- Create assets and Scenes in the Content Browser. Create objects from the
  viewport or Outliner through contextual actions. Support placement previews,
  direct gizmos, configurable shortcuts and numeric dragging. Keep units visible
  while editing the number. Let terrain tools reach the relevant surface directly.
- Keep Editor and Project settings searchable with common controls. Show the
  owning scope, inherited value, override, effective result and reset behavior.
  Keep lens and scene choices with their owners. Experimental methods can be
  slow. Label their cost and limitations and make meaningful controls accessible.
- An active viewport remains responsive and reports real frame progress.
  Reusing cached work and reaching a progressive sample limit are distinct
  from pausing the viewport. A disabled overlay leaves no background behind.
- People and agents use the same validated commands, selection state and undo
  semantics. Let automation discover available controls and observe the result
  of an action. Test deterministic results headlessly and use real native input
  when focus, capture or window behavior is the subject.

### Windows and docking

The main window and detached windows share one workspace and one project
authoring session. By default, opening a new editor for a Scene or another
asset creates a separate dockable window. **Project Settings** and
**Editor Settings** open the same way. Reopening an existing editor brings
it forward. The author can explicitly open another view of the same content.

Let the author dock an editor or settings as a tab beside a panel, split a
region or move it to another editor window. The Documents area is one possible
destination. For example, dock Project Settings next to the Outliner while
keeping Campus visible. Use the same drag gesture and destination preview
for docking and detaching. Preserve the active tools, selection and unsaved
work. Avoid duplicate tab bars for the same content.

Each specialized editor maintains its own internal layout. Moving the Material
Editor as a whole keeps its preview, graph and Inspector together. Rearranging
those panels leaves the Scene Editor's layout intact. Keep shared tools such
as the Content Browser and Output Log available across editors. Layout changes
belong to the user and leave project history untouched.

### Specialized editors

| Editor | What the author works with |
| --- | --- |
| Scene Editor | One or more World viewports, Outliner, Inspector and placement tools |
| Material Editor | Preview viewport, parameters, Inspector and eventually a material graph |
| Mesh Editor | Preview viewport, geometry diagnostics, material slots and collision |
| Texture Editor | Image viewer, channels, mip levels and encoding |
| Animation Editor | Preview viewport, timeline, curves and skeleton |
| Script Editor | Source text, diagnostics and exposed properties |

These are intended uses of shared tools. A Material Editor can show a sphere
in a preview World with adjustable lighting. The viewport uses the same
renderer, geometry and material evaluation as a Scene. Changing the preview
light leaves the material and the Scene untouched. Editing the material
updates every reader of its working state. A texture viewer can inspect
texels directly without creating a World.

### Selection and focus

**All views of a Scene document share its entity selection.** Select a chair
in the perspective viewport and move it in the top view. The Outliner,
Inspector and both viewports agree on the chair. Each viewport keeps its
own camera, navigation, local visibility, debug output, rendering overrides
and history. Selecting a Camera, looking through it, aligning it to a free
view and making it active in the Scene are distinct operations.

Each specialized editor has its own Inspector and edit context. Share the
property controls, reflection, validation and transaction rules. Browsing
for a material in the Content Browser keeps the chair selected. Focusing a
numeric field routes typing to that field while the edit still targets the
chair. The [Undo scope](#saving-and-undo) follows the edit target across
panels and windows.

**Later**, allow additional Inspectors to follow the current context or
stay pinned to a particular object or asset. Show the pinned target and
report when it disappears. A pin must never redirect an edit silently.

### Editor World

The Editor World shows the Scene's working state. A breeze can move the trees while
the author places a lamp. A character stays in its authored pose until the
author previews a clip, starts Simulate or enters Play.

| Mode | What advances | Who controls the view |
| --- | --- | --- |
| Edit | Sky, animated materials, foliage and particles can run. Animation clips run only on explicit preview. Physics and gameplay stay stopped. | The author |
| Simulate | Animation and physics run alongside visual effects. Gameplay stays stopped. | The author, with inspection tools |
| Play | Gameplay, animation and physics run together with visual effects. | The player when present, or an independent observer |

Let the author start and pause each preview system and freeze all previews
at once. Let them scrub a selected clip and return to the authored pose.
An effect that needs physics or gameplay must identify that
dependency and offer a supported preview or direct the author to the
appropriate mode. Preview time, poses and particle state leave the document,
dirty flag and undo history intact.

Views of the same Editor World share its evaluated time. Each keeps its own
camera, visibility choices and render history. A frozen comparison retains
its chosen snapshot while editing continues. Use a separate preview World
when a tool needs independently advancing state. Pausing preview time still
allows navigation, redraw and progressive rendering.

### Simulate

Start an isolated simulation from the Scene's working state and its dependencies.
Keep the editor camera and inspection tools. For example, watch a piece of
cloth respond to an animated character, fly around it and inspect its
deformation without creating a player or starting gameplay. Use the same
animation and physics rules as Play. Stop discards simulation changes and
restores the editing view.

### Play in Editor

**Play Scene** starts a fresh [session](#sessions-and-worlds) in the editor
viewport each time. Use the Scene's working state, including unsaved edits, its
dependencies and relevant settings. Keep editor-only hides, navigation and
tool overlays out of gameplay. Preserve the editing view for Stop.

The editor remains available. **The Play World is read-only to editor tools.**
Gameplay and simulation can change it normally. Where selection or inspection
is available, make the observed World clear. Stop discards live state and
restores the editing view with its documents and undo history intact.

The user can detach the view, observe the running Scene with a free camera
and return to the player's view. The player remains controllable while the
observer moves independently. Detaching changes neither the player's pose nor
the authored Camera. A Scene can run without a player or gameplay controller.

The [current Play host](ARCHITECTURE.md#play-and-simulation) opens a separate
window and pauses workspace interaction. Its optional in-memory checkpoint
lasts only until Stop. Starting Play already creates a fresh session.

**Open.** Decide how to divide input devices and focus between player,
observer and tools, which viewpoint drives audio and whether authors can
also edit the original documents concurrently.

## Research and comparison

An experiment can start at any point in ordinary editing. If a leaf casts a
solid rectangle in a courtyard, inspect its mask and the shadow from the
current viewport. Save the image, try a change and compare. A dedicated
workspace becomes useful when the investigation needs several views, a
repeatable setup or a reference.

### Everyday controls

- **Project Settings** exposes all user-configurable rendering options,
  including experimental controls. Group them by result. Expand **Indirect
  Diffuse** to inspect and adjust the techniques working together to produce
  it. Show dependencies, effective values and why a control is inactive.
- **Each viewport** can show its own debug output, including intermediate
  products such as normals, coverage, page residency and individual lighting
  contributions. Looking at a diagnostic leaves other views and saved project
  intent intact.
- **Any project** can use the same inspection, capture and comparison
  operations. Let the author start from the current view without moving
  content to another project or rebuilding the Scene in a test harness.

### Lab workspace

The **Lab** is a dedicated workspace layout for comparisons in any project.
Open it on the current Scene or choose a standardized fixture. Start
with two viewports, A and B. Link their cameras and evaluated time for a
matched comparison. Allow independent navigation for inspection. Each side
can select its own settings overrides, reference or debug output.

Show what differs between the two configurations. For compatible outputs,
compute a difference automatically and let the user inspect the same pixel
on both sides. Compare IDs and coverage as discrete values, depth in common
physical units and lighting in scene-linear space. Flag mismatched cameras,
sample positions, revisions or output meanings before interpreting a
difference as an error. Two methods can disagree without either being a
qualified reference.

**TajsEngineLab** remains an ordinary authored project. Its walkable Campus
with graphics stations can showcase experiments. Opening the Lab workspace
in another project leaves that project and its content in place.

### Fixtures and experiments

**Direction.** Fixtures and Experiments are first-class assets. Create and
duplicate them in the Content Browser. Edit and save them using the same
dependency, undo and revision rules as other assets. Supply standard Fixtures,
Experiments and their meshes, materials and textures through
[Engine Content](#engine-content).
They must work in an empty project and through headless automation without
TajsEngineLab or a manual import.

A **Fixture** defines the inputs, initial state, relevant seeds and expected
observations. Give each case one versioned definition across the editor, Lab,
tests and command line. Inspect it in a normal viewport and reuse it across
Experiments. The input determines where evaluation starts.

| Input | What the Fixture identifies | What the run must exercise |
| --- | --- | --- |
| Authored Scene | Scene identity, dependencies and initial state | Resolve and evaluate that content through the ordinary World path. |
| Import source | Original bytes, format, conversion settings and expected source properties | Run the importer being tested. Replaying a previously saved Scene cannot verify import. |
| Generated case | Generator identity, version, parameters and seeds | Produce the specified workload and record what was generated, including any limits reached. |

These inputs can be combined. A generated camera route can traverse an
imported Scene. Reuse the same route definition wherever it runs. A native
generator or an independent evaluator can stay in code. Expose its inputs,
outputs and version through the same authoring tools as other cases.

An **Experiment** references a Fixture or an ordinary Scene. Choose the
systems to advance, a camera or route where relevant, timing, settings
overrides and outputs. Define a single measurement or compare variants.
Author both kinds of check below in the editor and run the same saved
definition headlessly.

| Task | What the author specifies |
| --- | --- |
| Correctness comparison | The quantity to compare, reference and its provenance, compatible inputs, metric, units and tolerance |
| Benchmark | The workload, cache conditions, warmup, measurement interval, repetitions, counters and optional performance budget |

For example, use the same cutout Fixture to check a shadow against a known
mask and to measure the cost of rendering it during a camera turn. Duplicate
the material into the project to try a different cutoff. In the Experiment,
record the original revision and the override. Recheck whether the expected
mask still applies.

### Runs and reproduction

The Fixture owns the case. The Experiment owns the comparison or measurement
procedure. The host starts a run and records what actually happened. A
capture preserves observations. Qualification attaches a conclusion to a
specific claim, with the run and its reference as evidence. Repeating a
benchmark on a new build creates new evidence for that build.

Use one run description for saved Experiments and quick comparisons. Record
the Experiment and Fixture revisions where applicable, resolved inputs,
variants, requested outputs, checks and stopping conditions. For a live
Scene include the starting World state, clock, steps, camera and seeds.
An editor run can use unsaved edits. Show the selected inputs before starting.
Saving an Experiment leaves Project Settings unchanged.

| Operation | Guarantee |
| --- | --- |
| Run with current inputs | Resolve the chosen working or saved state now. Show changes since the previous run. |
| Preserve a run | Retain its definition and recoverable inputs, including relevant unsaved edits, without saving over authored assets. Identify any external requirement that cannot be preserved. |
| Reproduce a run | Resolve the recorded versions and conditions. Report missing data or differences in build, device or execution conditions before interpreting the result. |

Record actual providers, input identities, overrides, denials, sample counts
and completed work alongside the [captures](#snapshots-and-captures) and
[measurements](#evidence-for-a-decision). These generated artifacts can be
retained and browsed alongside the Experiment. Running again preserves earlier
evidence. A saved revision number alone cannot recover discarded content.

**Keep the expected answer independent.** A Fixture can state that a sample
should be lit. Identify the calculation, measured data or qualified run that
supports that expectation, the inputs it applies to and the changes that
invalidate it. An Experiment selects the check and tolerance. A captured
image can be a baseline without establishing correctness. Report missing
or incompatible evidence separately from pass and fail.

**Separate exploration from timing.** Two live Lab views can share resources
and compete for GPU time. To measure either variant in isolation, run each
over the same route under declared cold or warm conditions. Reset or prime
the relevant histories, residency and caches consistently. Record any other
active workload. Measure simultaneous use explicitly when that is the question.

**Open.** Choose storage, retention limits and cleanup rules for preserved
inputs and run artifacts. Make the effect of deleting evidence visible.

### Snapshots and captures

**Save an image** preserves the selected view as an individual picture.
**Capture a set** runs a chosen group of outputs, such as final color, depth,
surface identity, mask coverage and shadow visibility. Allow both operations
from an ordinary viewport and from the Lab workspace.

For a set, fix the evaluated World, pose, camera and relevant settings.
Record the requested outputs, actual providers, input revisions and sampling
state alongside the results. Preserve numeric data where a display image
would lose information. Identify unavailable outputs and their reasons.
Outputs can require separate draws or convergence. Record those differences
so a set from one World snapshot can be distinguished from a single GPU frame.

For the courtyard example, compare the original and changed masks at the same
camera and time. Then isolate the leaf in a small fixture and use the same
outputs to check which stage first disagrees. The existing
[capture and comparison tools](DEVELOPMENT.md#capture-and-compare) provide
part of this workflow.

## Rendering

**TajsRenderer** coordinates one execution framework. Editor, Play, headless
runs and captures use the same evaluation and planning rules. A host declares
its World, time, camera, output and overrides. A frozen comparison and a live
streaming run can intentionally use different populations. Record that choice.

1. The World publishes a coherent snapshot with geometry, poses, materials,
   lights, media, environment and changes.
2. TajsRenderer resolves project intent, permitted view overrides, content,
   device capabilities and resource availability into an immutable effective
   configuration and **FramePlan**. Expose active, inactive, unsupported and
   fallback reasons.
   A denial requiring a different plan goes back through the resolver.
3. The FramePlan identifies the producer and readers of each product, including
   inputs required for future refreshes. The render graph schedules passes,
   barriers, queues and transient lifetimes. Graphics records and submits
   device commands. Passes must follow the resolved plan.
   A fused implementation can keep a logical product in registers.
4. TajsRenderer publishes results and diagnostics against the same frame identity.
   Distinguish planned, cached, executed, completed and displayed work. A debug
   output can itself change demand.

| Lighting approach | Guarantee |
| --- | --- |
| **Composable Lighting** | Independently controllable contributions, including direct diffuse and specular. Several techniques can cooperate within each contribution. |
| **Path Transport** | TajsPT integrates light paths with explicit sampling, termination, bounce, work and reconstruction policies. Show which contributions can actually be isolated. |

Primary visibility is independent of lighting. Rasterization writes a
visibility buffer for deferred surface shading. Ray tracing finds the primary
hit with camera rays. Both use the same surface and material definitions.

**Path Reference** uses TajsPT to produce a converging native-resolution
control. Pin the seeds, sample count, path depth and reset conditions. Bypass
interactive approximations, caches that change the estimator, upscaling and
frame generation. Optimizations that preserve the reference result can stay.
Keep the raw output available for [independent checks](#reference-hierarchy).
Selecting the reference leaves saved interactive settings intact.

**Direction.** Expose Reference as a Path Transport profile and let any
viewport request it temporarily for comparison. Both entry points use the
same reference settings. Disclose changes to primary visibility, geometry
or sampling so a difference can be attributed to the right stage.

### Settings and effective behavior

| Scope | Examples | Persistence |
| --- | --- | --- |
| Project | Rendering methods, quality and work budgets | Saved intent shared by views |
| Scene and components | Active camera, environment, authored visibility, lens and light parameters | Saved with the owning asset or placement override |
| Editor Settings | Key bindings, workspace layout and presentation preferences | User-owned, independent of authored content |
| View and capture | Free camera, diagnostic channel, temporary reference override, export sample count | Local to the request or session |
| Experiment | Named variants, method overrides, checks and stopping conditions | Saved in the Experiment when authored. Quick comparisons can stay local. |
| Device and runtime | Available features, budget denials and effective fallbacks | Report as execution conditions. Leave saved intent intact. |

For each contribution expose enablement separately from its composition.
If nothing reads the result, mark it inactive. When a requested combination
cannot work, identify the dependency and the fallback or reject the request.
Preserve paths required by other enabled contributions. A disabled shadow
method must not induce hidden ray work. A capture must not rewrite the project.

## TajsGeometry

**Direction.** TajsGeometry is the single primary geometry system. Its target
is GPU-driven virtualized geometry. It owns evaluated surface correspondence,
geometry products, hierarchy, error, geometric demand and the mapping to
resident backing. World owns placement and time. Readers declare their extent,
projection, tolerance, completeness and freshness requirements. Shared resource
management arbitrates physical capacity across domains and views.

### Geometry execution

TajsGeometry defines the rules for valid coverage, refinement and fallback.
Graphics manages device work and lifetime. TajsRenderer coordinates the
frame. The table specifies where the work runs. An execution choice leaves
those responsibilities intact.

| Operation | Execution | Required result |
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

The [current GPU detail implementation](ARCHITECTURE.md#geometry) is an
opt-in path. Production intent does not qualify today's defaults. CPU reference
selection and exact controls remain useful. Existing LOD selectors, dense
instance optimizations and special fallbacks need a named purpose and evidence
before consolidation or removal. Hierarchy topology, page encoding, proxy
algorithm and compute raster thresholds remain open.

### Spatial queries and acceleration

The caller chooses the question. A click can ask for the visible object at
a pixel, a ray can ask for the first surface along a segment and a physics
sweep can ask where a moving body will collide. State the World, time,
eligible objects, surface rules and completeness needed for that question.

| Owner | Decision |
| --- | --- |
| World | Which placements and poses exist and which regions can answer the request |
| TajsGeometry | Which surface representations meet the request and how hits map back to the evaluated surface |
| TajsBVH | How to build, refit and traverse a hierarchy to find candidates conservatively |
| TajsRT | How software rays test candidates, apply the requested hit rules and return a hit, miss or incomplete answer |
| TajsMaterials | How to evaluate the mask or transmission at the candidate surface |
| Physics | Which collision shapes, filters and motion rules apply to a collision query |

For example, a ray through a gap in a cutout can reject the nearest triangle
and continue. A solid collider on the same placement can still stop a player.
Preserve exact intersection controls. Choose acceleration layouts and CPU/GPU
build work by update, transfer, traversal, memory and whole-frame cost together.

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

### Texture and material ownership

A **texture asset** holds image content and authored interpretation defaults.
A **texture binding** says how a particular material signal uses that content.
The surface's **material binding** selects the material or material instance
for a section.
An **image** can also be generated or rendered without a persistent asset.

| Owner | Responsibility |
| --- | --- |
| Importer | Preserve source bytes and translate the source format's channel, coordinate and sampler conventions. |
| TajsMaterials | Define signal meaning, binding overrides, required filtering and how evaluated values determine coverage, emission and scattering. |
| Texture processing | Build and validate mip levels, channel layouts and encoded products for the requested interpretation. Serve non-material consumers such as UI as well. |
| Texture streaming | Translate reader demand into level or tile requests and expose ready levels under shared admission and retirement rules. |
| Visibility or ray provider | Supply the hit, coordinates and available footprint information for the sample. |
| TajsLighting | Use the evaluated material response when estimating contributions. |

For a roughness map, the texture sampler returns a filtered value. The
material defines how that value changes the scattering lobe. The lighting
method chooses which incident directions to evaluate and how to weight them.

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

## TajsLighting

**TajsLighting** defines which light contributes to a pixel and how to count
each contribution once. **TajsGI** groups the indirect contributions.
**TajsShadows** answers how much light gets through on a connection.
**TajsPT** can integrate many contributions together in one path calculation.

Keep the contribution, method and implementation visible in diagnostics.
For example, a direct light sample requires visibility. TajsShadows can
choose a composition that consults a map and refines uncertain samples with
TajsRT. Report which technique answered and what the other stage contributed.
The map lookup and ray test can share one pass or run in separate passes.

Consider a lamp beside a red wall and a glossy white floor.

| What the floor shows | How TajsLighting accounts for it |
| --- | --- |
| Light from the lamp reaching the floor directly | Direct diffuse and direct specular, including the highlight from the lamp |
| A shadow cast by a chair between the lamp and floor | TajsShadows determines how much of that direct light reaches the floor |
| A soft red tint from light bouncing off the wall | TajsGI · indirect diffuse |
| A glossy image of the lit wall | TajsGI · indirect specular |

These names describe the result independently of the method. If TajsPT
already includes the reflected wall, adding a separate reflection estimate
for those paths would count its light twice. TajsRenderer schedules the work.
TajsMaterials defines the surface response. TajsGeometry and TajsRT supply
geometry and queries.

### Composing techniques

Start with the result the user wants to study, such as indirect diffuse
lighting. Several techniques may contribute to a single estimate. One can
choose where to sample, another can trace those samples, and a third can
reuse previous work. They can all be active at once. A fallback is just one
possible relationship.

| Relationship | What the composition must explain |
| --- | --- |
| Stages | What each stage produces and how the next stage uses it |
| Shared work | Which consumers can reuse a query, sample or cache entry and when it expires |
| Partition | Which regions, directions, distances or paths each technique covers |
| Refinement | Which uncertain answers merit more work and how the refined answer replaces the old one |
| Combination | How overlapping estimates are weighted so the same light is counted once |
| Fallback | What constitutes a missing answer and what can supply it |

Define supported combinations in code and expose meaningful controls in the
editor. Let the user switch individual techniques on and off, inspect their
intermediate results and compare cost and error against the same baseline.
Show dependencies and the effective composition. If removing a stage leaves
no valid input for another, explain the consequence or reject the combination.
Preserve work still needed by another reader.

The design allows a single integrator to estimate several contributions
together. A control for inspecting one term does not require a separate pass
or a second estimate added to the image.

The [currently supported combinations](ARCHITECTURE.md#supported-rendering-combinations)
cover a narrower set of choices. The examples below describe the intended
flexibility without fixing the provider list or the number of stages.

### Light transport

Share physical definitions across rendering purposes. A surface scattering
function (BSDF) must agree with its sampling rule and probability density.
Declare the integration measure, sample domain, weighting and termination.
Count projected cosine, visibility, emission and each light path once.
Geometric orientation separates reflection and transmission. Define medium
entry, exit, extinction and transmittance for supported boundaries.

| Contribution or operation | Responsibility |
| --- | --- |
| Direct light | Evaluate enabled lobes from declared emitters with consistent units, attenuation and sampling. Keep mesh emission and sampled emitter distributions consistent with the evaluated surface. |
| [Direct shadows](#tajsshadows) | Supply visibility or transmittance for a direct light sample. |
| [Indirect light](#tajsgi) | Account for diffuse and specular indirect contributions exactly once. |
| TajsAO | Declare which unresolved ambient term is modulated. Avoid applying occlusion again to already integrated visibility. |
| Environment | Control visible background and incident illumination separately. Account for celestial lights, emissive geometry and environment sampling without duplication. |
| TajsPT | Integrate the requested path contributions for interactive or reference purposes. Preserve valid black samples and report actual work and convergence. |

**Check the final sum.** For a complete breakdown, document where visible
background, incident environment light, emission, transmission and media
appear. Reconstruct the scene-linear image from the declared contributions
before exposure and compare it with the original at matched samples. Apply
visibility factors once. Verify the check catches a deliberately duplicated
environment term. If the estimator exposes only part of the breakdown, name
the missing terms and limit the claim accordingly.

Specialize uncommon expensive paths where warranted. Measure whether enabling
a capability taxes ordinary opaque work when no surface needs it. Compare
shared traversal and shading with the cost of separate estimators.

## TajsShadows

For a point on a surface and a sample of a light, how much of the light reaches
that point? The direct lighting calculation uses that answer when evaluating
the light. A shadow is a factor on the connection. Adding a separate darkening
pass over already shadowed light would count the same occlusion twice.

The receiver supplies its position, geometric orientation and surface identity.
The light supplies the connection to test. TajsGeometry supplies eligible
casters over the required region, including objects outside the camera view.
TajsMaterials supplies coverage and the applicable transmission rules.

Light type and shadow technique are independent choices. For example, virtual
shadow maps could serve both directional and local lights with different
projections, page demand and update policies. A composition might use rays
to refine uncertain results for either type. These are candidates to measure.

- A shadow map can answer from a light-space projection. A software ray can
  test the segment directly. Expose which method answered, its supported
  surfaces, precision, coverage and fallback.
- Distinguish a known clear connection, a blocker, partial transmission and
  missing information. Disabling direct shadows deliberately uses unit
  visibility. Missing casters cannot establish a clear connection.
- Reuse a cached answer only while its dependencies remain valid. Moving a
  caster affects both the region it left and the region it entered. Changing
  a mask can change visibility without moving a single vertex.

**Design check.** Move an off-screen shutter across a lit doorway. Keep the
receiver fixed. Then hold the shutter still and change only camera detail.
Inspect the receiver position, light sample and blocker separately to explain
any change in the shadow.

## TajsGI

Use **TajsGI** as the umbrella term for indirect illumination in TajsEngine.
Under it, expose **Indirect Diffuse** and **Indirect Specular** independently
where the estimator supports it. The distinction describes how the receiving
surface scatters the arriving light. The red tint and the reflected wall in
the [floor example](#tajslighting) can share incoming radiance even though
they sample it differently.

Each contribution can use a [composition of techniques](#composing-techniques).
Let the author isolate a technique and see which others still ran. Report
the actual composition when comparing results. Selecting “TajsGI” alone
would tell the author nothing about how the light was estimated.

- A screen-space trace that leaves the image has no answer beyond the edge.
  A valid sample of a black surface can have zero radiance. Preserve that
  distinction when choosing a fallback.
- If another estimate covers the same paths, define replacement or weighting.
  Keep environment lighting, direct light and ambient occlusion from supplying
  the same contribution twice.
- State which changes to geometry, materials, lights or the environment
  invalidate stored lighting. Make the delay between an edit and an updated
  result observable. Keep raw estimates available before reconstruction.

**Design check.** Turn the camera until the red wall leaves the image but its
reflection remains visible. Change the wall color, then remove it. Compare
the diffuse tint and reflection separately against a matched reference.
Inspect coverage, stale lighting, temporal response and frame cost under motion.

**Open.** Decide which techniques to offer, how to share work between
contributions and whether reflections need a dedicated implementation.

## Reconstruction and presentation

Reconstruction estimates an image from samples and guides. Upscaling produces
a higher-resolution image. Post-processing prepares the image for display.
The host chooses where to present it and Graphics manages the output surface.
**TajsScaler** is a provisional name for scaling research. The choice of
upscaler remains open.

Reconstruction consumes compatible depth, motion, surface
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

Use the [system map](#system-map) to locate a responsibility and these levels
to test it. In the [courtyard example](#research-and-comparison), an incorrect
shadow might come from an L1 alpha conversion error or an L2 coverage error.
Two paths can agree because they share the same faulty importer, simplifier
or shader. Record shared assumptions. Test a known bad input
to show that the comparison can fail. A passing fallback cannot qualify a
provider that never executed.

### Conformance and uncertainty

Start with the smallest observable result that could disprove the claim.
For example, verify the imported corner and normal, then the selected face,
then the decoded signal and finally the lit pixel. Record the first point
of disagreement. A later stage can accidentally cancel an earlier error.

| Claim | Useful control | Failure to inject |
| --- | --- | --- |
| Exact identity or ordering | Known records with deliberately different contents, lifetimes and order | Reuse a slot or deliver an obsolete completion |
| Numeric agreement | Analytic solution or independently derived higher-precision result with an error bound | Swap axes, alter a unit or transpose a non-symmetric matrix |
| Conservative rejection | Exhaustive candidates on a bounded case, including boundaries and motion | Shrink a bound until it excludes a known hit |
| Statistical estimate | Independent batches with known sampling rules, uncertainty and convergence checks | Drop valid zero samples or omit a selection probability |
| Implementation actually used | Effective plan, executed work counters and observed result on the same input | Force fallback or skip a required pass |

**Budget for the reference.** For a scalar with a fixed absolute tolerance
T, let d be the measured absolute difference and u a defensible bound on
the reference and measurement error together. Agreement is established if
`d + u ≤ T`. Disagreement is established if `d − u > T`. Otherwise the result
is inconclusive. Refine the reference or measurement. For example, with a
1 mm tolerance and 0.2 mm uncertainty, a 0.9 mm difference is inconclusive.
Use bounds appropriate to the metric. A statistical confidence interval
requires an explicit confidence level and assumptions about sampling.
Report a probabilistic conclusion as such. Zero observed misses in a
finite sample cannot establish conservative rejection for all inputs.

**Separate variation from bias.** For stochastic results, define the
independent unit, sample count, seed policy, stopping rule and statistic.
Use paired inputs to isolate changes where useful. Use independent repeats
to estimate variation. Correlated neighboring pixels, consecutive frames
and samples reusing the same history need a dependence model before being
counted as independent observations. A stable average can still be biased.
Check multiple sample counts, known limits, outliers and structured error.

**Report the outcome per claim.** Pass and fail require valid evidence.
Distinguish inconclusive measurements, incomplete coverage, unsupported
inputs and skipped work. Keep an approximation's measured error separate
from violations of hard guarantees such as a missing required surface.
Record which assumptions or revisions changed before carrying evidence
forward. A default, a historical result and a code path sharing the same
mistake are insufficient grounds for promotion.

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
| Open Project Settings separately, dock beside the Outliner and detach again | Valid destinations outside the Documents area, preserved settings context and unchanged project state |
| Rearrange a Material Editor's preview and Inspector, dock the editor as a whole and return to Campus | Preserved internal layout, independent Scene Editor layout and one working material |
| Select a chair in one viewport, browse materials, then move it in a second viewport of the same Scene | Shared entity selection, independent asset selection, cameras and debug outputs, and one undoable move |
| Place two linked lamps, override one, edit the source, undo, save and reopen | Local versus shared changes, persistent identity and the containing Scene's camera and environment choices |
| Move a chair in Campus, edit a material elsewhere, return to Campus and undo | The chair moves back, the material stays edited and project history shows both actions |
| Drag a property through several values, save, undo, redo and reopen the project | One transaction, dirty state relative to the save, saved value on reopen and fresh Undo history |
| Create and assign a material in one action, then try Undo from each affected document in separate runs | Both routes identify the same transaction, show every affected document and preserve unrelated edits. Redo restores creation and assignment together. |
| Rename a Scene, move its folder, make it the startup Scene and save. Undo each action, then redo and reopen after saving | Reversible project settings and paths, stable Scene identity, intact references and a recoverable saved baseline |
| Connect a panel to a nested Door, duplicate both placements, then unload and return to the original cell | Correct targets in each copy, no load from lookup and rejection of expired handles |
| Add a local child, suppress an inherited component, remove the source member and undo | Preserved local edits, unresolved attachments and recovery only for the original identity |
| Edit white to red, undo, edit to blue and finish the red cook last | Repeated revision numbers cannot authorize stale publication |
| Stream a Door into physics, refine its geometry and texture separately, then move one of two cameras away | Independent readiness, retained shared backing and unchanged logical references |
| Preview wind and one clip in two views, freeze time and move a camera | One shared preview clock, independent navigation, no physics step, gameplay event or dirty document |
| Run the same Scene in Simulate and Play, then stop each | Animation and physics in both, gameplay only in Play, unchanged working state and restored editor controls |
| Hide a building in one viewport, deactivate its Data Layer, then unload its cell | Local visibility, World participation and missing query coverage |
| Compare the same fixture in an ordinary viewport and the Lab workspace, then capture several debug outputs | Equivalent inputs, intentional overrides, numerical differences and unavailable outputs |
| Duplicate an Engine Content mesh into a project, customize its material and reopen | New project IDs, unchanged built-ins, retained dependency references and explicit reassignment |
| Retire a built-in revision after preserving a run | The current Lab opens and the run uses its retained inputs or reports the missing requirement |
| Author a correctness check and a benchmark on one Fixture, edit a project variant and rerun headlessly | Unchanged standard inputs, changed dependencies, reference validity and separate run results |
| Preserve an unsaved cutout test, change the mask, rerun and reproduce the original | Current versus retained inputs, independent expected coverage and a clear failure if recorded inputs are missing |
| Import a mirrored animated cutout, change its material and reimport while older work finishes | Source conversion, posed bounds, sampler and tangent interpretation, old versus current revision |
| Play an unsaved Scene, steer the player from an observer view, open a Door, stop and play again | Independent controls, read-only editor tools, intact working state and fresh gameplay state |
| Play a Scene without a player or game rules | Working simulation and observation without an implicit controller, HUD or checkpoint menu |
| Close an inventory preview while a load is pending, then reopen it | Independent World lifetimes, rejection of late results and uninterrupted use of shared assets in the game |
| Raise a roof, change the facade and undo the reimport while products are becoming ready | One authored change, compatible bindings, affected shadows and GI across the street, and rejection of obsolete work |
| Rename a mask, then edit its alpha and follow the change to a shadow | Traceable reasons for reuse and invalidation, affected readers and unchanged positions |
| Disable one technique inside a lighting contribution in a minimal Scene and an authored world | Same controls, actual remaining stages, shared work, image change and measured cost |
| Cross a cell boundary with an off-screen caster while another view stays fixed | World membership versus camera detail, shadow validity and frozen versus live captures |
| Fly the observer away from a moving player, then request simulation at the destination | Uninterrupted player collision, visual demand alone on arrival and explicit additional simulation |
| Unload a locked Door, unlock it remotely through its state owner and return | Same logical Door, correct lock state before activation and no command delivered to a replacement |
| Deny a child page, overflow a request queue and replace a mip with a frame in flight | Required coverage, exact recovery versus actual page use, physical peak and last-reader retirement |
| Share a texture between near and far views. Lower the far view's budget, reverse update order, then apply device pressure | The near view keeps funded detail until shared admission changes. Any loss is reported, shared backing is counted once and outstanding reads remain safe. |
| Toggle a method off at startup and on → off → on during use | Requested and effective settings, exclusive work, retained shared inputs, history and release |
| Translate a known scene far from the origin with two independent cameras | Local detail, world placement, ray endpoints, collision and motion continuity |

## Open and deferred work

- **Deferred runtime extensions** — arbitrary project extensions to engine
  infrastructure, live Play editing and transferring simulation changes back
  to authored content can be considered separately.
- **Open** — large-world precision and partitioning, hierarchy and page layout,
  exact error budgets by reader, cross-view priority policy, material graph
  representation, advanced filtering, gameplay scope and the detailed simulation
  and scripting choices above. Resolve them against real consumers.
- **Research** — advanced GI compositions, compute rasterization, alternative
  acceleration and reuse strategies, learned techniques and advanced compression
  require matched controls. Perceptual shortcuts follow qualified physical baselines.
- **Deferred research vocabulary** — TajsDeltaTrace asks where refinement
  could change a hit. TajsRayProof asks when a prior exclusion remains valid
  for another ray. TajsAdaptiveBVH explores choosing traversal work from
  measured costs. The combined experiment and its TajsMaterials research
  milestone (TM5) are outside current foundation work.
- **Open tooling idea** — an Architecture Explorer could be a read-only editor
  panel. For a selected system, show its design, the dependencies reported by
  the running build and the claims tested at specific revisions. Link back to
  each source and flag missing or outdated evidence. Defer the panel if it
  would require maintaining a second description of the engine by hand.
- **Longer-term possibility** — a visual editor for custom rendering pipelines
  is deferred beyond the lighting research above. Code-defined compositions
  and their editor controls stand on their own. Material authoring graphs are
  a separate design question.

Record explicitly requested design changes here with the affected vocabulary.
Update [Architecture](ARCHITECTURE.md) when implementation boundaries change.
Keep alternatives and experiments separate until a decision is made. A reader
should be able to recover the intended behavior from this repository alone.
