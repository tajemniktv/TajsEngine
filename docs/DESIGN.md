# TajsEngine design

Taj's Engine is a personal engine and editor for building, exploring and
studying interactive worlds. The aim is to make that enjoyable, from
placing the first object to walking through a world of your own. Research
belongs in the editor. It should be easy to try an idea, see what changed
and find out why.

**This page defines the intended behavior and vocabulary of TajsEngine.**
Start with the [direction](#direction) or go straight to the
[system map](#system-map). For a change, find the [owner](#architectural-references),
trace the [affected readers](#system-dependencies) and decide
[what should change](#what-should-change).

## Direction

The systems come together in a 3D world. A material editor, a physics
experiment and a running game should each be able to use just the services
they need.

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
- **Design for the whole operation.** Follow an action from its owner to
  the result someone can use. Check each system's answer against
  the needs of its reader, then check what the systems produce
  [together](#working-across-systems).
- **Keep the target concrete.** Design for Windows 11 x64, C++23, Direct3D 12
  with the Agility SDK, Slang, a Ryzen 7 5800X (Zen 3) and an 8 GB RX 5700 XT
  (RDNA1). Use capability checks. The baseline must work without dedicated
  ray hardware or mesh shaders. Other devices, APIs and engines can inform
  research. They carry no general compatibility promise.
- **Keep native data evolvable.** Native formats may break. Preserve project
  data and transaction safety. When a format change would strand TajsEngineLab,
  upgrade that project explicitly and update checked-in fixtures. Avoid a
  general chain of legacy readers.

### How to use this design

A **contract** is a guarantee an implementation must preserve. A **direction**
sets a goal while leaving the means open. **Open** marks a decision still
to make. **Research** marks a hypothesis. Examples and checks illustrate
the intended result. They establish neither availability nor a default.

[Architecture](ARCHITECTURE.md) describes current implementation and limits.
[Development](DEVELOPMENT.md) explains how to exercise it. Code tells us
what a revision does. [Evidence](#evidence-for-a-decision) establishes
which claims hold for a workload. Earlier discussions, TajsGodot experiments
and closed issues give context.

When these disagree, identify the affected guarantee and the gap. A passing
test can preserve a workaround. A design change takes an explicit decision.
Update the owning section here with the reason, scope and observable result.
Reconcile [terms](#vocabulary), [handoffs](#architectural-references) and
affected checks with that decision. Keep other sections linked to the rule
and reassess which earlier measurements still answer the question.

## System map

**Follow one lamp through the engine.** Import a lamp as a reusable
[Scene](#scenes-and-worlds). Place it twice in a room and change one
bulb's color through a placement override. The [authoring session](#saving-and-undo)
owns the edit. The lamp source and the second placement keep their values,
even though reflected light can change the appearance of both lamps.

Press [Play](#play-in-editor) before saving. [Runtime](#runtime) starts
from the working room. A switch in Play acts on the live bulb in that
[World](#sessions-and-worlds). A view can show the change and a listener
can hear the click. Turning the camera away can release drawing work
while the switch, sound and light still matter. Stop discards the live
switch state. Save the room and reopen it to recover the authored override.

To investigate a missing result, trace the reader back to its inputs.
For a changed input, [follow the consequences](#working-across-systems)
forward. The chapters group responsibilities. Their order imposes no
startup sequence, frame schedule or library dependency.

| Responsibility | Where to look |
|---|---|
| Ownership and language | [Engine and hosts](#engine-and-hosts) · [Vocabulary](#vocabulary) · [Named systems](#named-systems) · [Scene and World terminology](#authored-and-live-state) |
| [Foundations](#foundations) | [Models](#fundamental-models-and-contracts) · [Core primitives](#core-primitives) · [Information model](#information-model) · [Typed references](#typed-references) · [State and versions](#state-and-versions) · [Invalidation](#dependencies-and-invalidation) |
| [Shared contracts](#shared-contracts) | [Numbers](#arithmetic-and-error) · [Space](#coordinates-numbers-and-physical-meaning) · [Projection and rays](#projection-coverage-and-rays) · [Sampling](#sampling-and-reconstruction) · [Machine](#machine-and-execution-model) · [Physics and light](#physical-models) |
| Data and lifetime | [Settings](#settings-and-effective-behavior) · [Persistence](#data-and-persistence) · [Time and publication](#time-authority-and-change) · [Resources and caches](#resources-and-caches) · [Failure and recovery](#failure-and-recovery) |
| [Execution and memory](#execution-and-memory) | [Blocking and progress](#tasks-progress-and-blocking) · [Graphics](#graphics) · [Shaders](#shaders-and-pipelines) · [Render graph](#render-graph-and-transient-storage) · [Retirement](#recording-submission-and-retirement) · [Device recovery](#presentation-and-device-recovery) |
| [System dependencies](#system-dependencies) | [Services](#shared-services) · [Content](#content-and-authoring) · [World](#world-evaluation) · [Simulation](#simulation-and-other-domains) · [Rendering](#rendering-dependencies) · [Hosts](#hosts-and-tools) |
| [Working across systems](#working-across-systems) | [Architectural references](#architectural-references) · [Feedback](#feedback-and-ordering) · [Change impact](#change-impact) · [Dependency checks](#dependency-checks) |
| [Projects and assets](#projects-and-assets) | [Ownership](#asset-ownership) · [Native import](#native-import-and-reimport) · [Asset processing](#incremental-asset-processing) · [Publishing an edit](#publishing-an-edit) · [Saving and undo](#saving-and-undo) · [Engine Content](#engine-content) |
| [Scenes and Worlds](#scenes-and-worlds) | [Linked instances](#editing-linked-instances) · [World membership](#world-membership) · [Partition](#world-partition-and-level-streaming) · [Streaming](#streaming) · [Asset streaming](#asset-streaming) |
| [Authored and live state](#projects-scenes-and-live-state) | [TajsECS](#tajsecs) · [Slow readers](#world-publications-and-slow-readers) · [Runtime](#runtime) · [Sessions and Worlds](#sessions-and-worlds) · [Component and system lifecycle](#component-and-system-lifecycle) |
| Landscapes | [Terrain](#terrain) · [Foliage and scatter](#foliage-and-scatter) · [Grass and wind](#grass-wind-and-coverage) · [Water](#water) · [Procedural generation and effects](#procedural-generation-and-effects) |
| [Environment](#environment) | [Celestial lights](#time-of-day-and-celestial-lights) · [Sky](#sky-and-incident-illumination) · [Atmosphere](#atmosphere-and-aerial-perspective) · [Fog and clouds](#fog-haze-and-clouds) |
| [Simulation and environment](#simulation-and-environment) | [Physics](#physics-and-collision) · [Navigation](#navigation) · [Animation](#animation-and-deformation) · [Audio](#audio) · [Input and scripting](#input-behavior-and-scripting) |
| [Interfaces and tools](#interfaces-and-tools) | [TajsUI](#tajsui) · [Widget lifetime](#widget-lifetime-and-layout) · [Editor terminology](#editor-terminology) · [Windows and docking](#windows-and-docking) · [Specialized editors](#specialized-editors) · [Selection and focus](#selection-and-focus) |
| [Authoring and Play](#authoring-and-play) | [Editor World](#editor-world) · [Simulate](#simulate) · [Play in Editor](#play-in-editor) |
| [Research and comparison](#research-and-comparison) | [Everyday controls](#everyday-controls) · [Lab workspace](#lab-workspace) · [Fixtures and experiments](#fixtures-and-experiments) · [Runs](#runs-and-reproduction) · [Captures](#snapshots-and-captures) |
| [Surfaces and image formation](#surfaces-and-image-formation) | [TajsRenderer](#rendering) · [View choices](#what-a-view-requests) · [From a change to a frame](#from-a-change-to-a-frame) · [Output and debug views](#output-and-debug-views) · [Profiling](#profiling) |
| [TajsGeometry](#tajsgeometry) | [Surface identity](#surface-identity-across-readers) · [Canonical geometry](#canonical-geometry) · [Execution](#geometry-execution) · [Readers](#one-surface-several-readers) · [Material requirements](#material-requirements-for-geometry) |
| [TajsRT](#tajsrt) | [Spatial queries](#spatial-queries-and-acceleration) · [Streamed rays](#streamed-ray-queries) · [TajsBVH](#acceleration-and-ray-cost) |
| [TajsMaterials](#tajsmaterials) | [Create a material](#creating-a-native-material) · [Shared contract](#shared-material-contract) · [Properties](#native-properties) · [Coverage](#coverage-before-shading) · [Scattering](#scattering-and-transport-boundary) · [Decals](#decals) |
| [Textures](#texture-processing) | [Ownership](#texture-and-material-ownership) · [Streaming](#texture-streaming) · [Virtual texturing](#streaming-virtual-texturing) · [Sampling](#addressing-and-reconstruction) · [Replacement](#a-material-changes-twice) · [Invalidation](#what-changes-invalidate) |
| [TajsLighting](#tajslighting) | [Composition](#composing-techniques) · [Light transport and TajsPT](#light-transport) · [TajsShadows](#tajsshadows) · [Virtual shadow maps](#virtual-shadow-maps) · [TajsGI and TajsAO](#tajsgi) |
| Final image | [Reconstruction and presentation](#reconstruction-and-presentation) · [Temporal history](#history-acceptance-and-publication) · [Expected differences](#expected-visual-differences) |
| [Qualification](#qualification) | [Reference hierarchy](#reference-hierarchy) · [Conformance](#conformance-and-uncertainty) · [Surface exercises](#exercising-surface-contracts) · [Material checks](#material-qualification-and-open-choices) · [Texture checks](#texture-qualification) |
| Design decisions | [Evidence](#evidence-for-a-decision) · [Design checks](#design-checks) · [Open and deferred work](#open-and-deferred-work) |

### Engine and hosts

The **Engine** supplies operations that work without editor or capture state.
A **host** chooses what to run and where results go. Several hosts can use
the same engine services in one process.

| Owner       | Responsibility                                                                                                          |
|-------------|-------------------------------------------------------------------------------------------------------------------------|
| Core        | Reusable mechanisms and value types. Each domain defines which inputs and substitutions are valid.                      |
| Platform    | Native window lifetime, device input and OS integration. The host chooses which windows to open.                        |
| Graphics    | Device resources, queues, submission, synchronization and presentation to a surface.                                    |
| Runtime     | The engine services that run Worlds. Projects supply gameplay.                                                          |
| Application | Process entry, mode selection, service composition and translation of command-line requests into engine operations.     |
| Editor      | Authoring interactions, windows, tools and workspace layout. The project authoring session validates and commits edits. |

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

| Name                                           | What it refers to                                                                                                                |
|------------------------------------------------|----------------------------------------------------------------------------------------------------------------------------------|
| [Graphics](#graphics)                          | The shared device foundation for resources, binding, execution, synchronization, instrumentation and presentation.               |
| [TajsECS](#tajsecs)                            | Live entities, components, relationships, queries and controlled access within a World.                                          |
| [TajsUI](#tajsui)                              | The UI framework shared by editor and runtime hosts.                                                                             |
| [TajsRenderer](#rendering)                     | The renderer that plans and executes work for a view.                                                                            |
| [TajsGeometry](#tajsgeometry)                  | The primary geometry system, including virtualized detail and reader-specific representations.                                   |
| [TajsMaterials](#tajsmaterials)                | Material definitions, signal interpretation and surface evaluation.                                                              |
| [TajsRT](#tajsrt)                              | Software ray queries, including hit and visibility results over a declared population.                                           |
| [TajsBVH](#acceleration-and-ray-cost)          | Bounding volume hierarchies and the algorithms that build, update and traverse them.                                             |
| [TajsLighting](#tajslighting)                  | The common lighting framework. It defines what each contribution means and how methods combine to produce illumination.          |
| [TajsShadows](#tajsshadows)                    | Visibility and transmittance along lighting connections, including shadows from directional and local lights.                    |
| [TajsGI](#tajsgi)                              | The branch of TajsLighting covering indirect diffuse and indirect specular illumination.                                         |
| [TajsAO](#tajsgi)                              | Ambient occlusion for an unresolved ambient diffuse term.                                                                        |
| [TajsPT](#light-transport)                     | Path integration shared by interactive rendering and Path Reference. One integrator can estimate several lighting contributions. |
| [TajsScaler](#reconstruction-and-presentation) | Provisional name for scaling research. Identify the actual reconstruction technique in results.                                  |

### Authored and live state

| Term                                                                      | Meaning                                                                                                                                                                                        |
|---------------------------------------------------------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Project**                                                               | The authoring boundary for content roots, catalog, project settings and optional startup Scene.                                                                                                |
| **Catalog**                                                               | The authoritative inventory of saved assets, paths, references, revisions and dependencies in a project. The authoring session overlays unsaved changes for editor tools.                      |
| **Asset**                                                                 | A persistently identified item. A virtual path locates it in a content library. A rename or move preserves its identity.                                                                       |
| **Source file / imported asset / native asset**                           | A source file supplies input to an importer. Imported describes how an asset originated. Native describes its TajsEngine representation. An imported mesh can be a native asset.               |
| **Engine Content**                                                        | The engine's read-only asset library. Projects can reference its assets directly or duplicate them into editable project content.                                                              |
| **Scene**                                                                 | One reusable authored hierarchy. Startup, independently openable and linked are roles of the same asset. Level, Composition, prefab and Blueprint do not name separate native hierarchy types. |
| **Project authoring session**                                             | The authority for edits, transactions, saved baselines and Undo and Redo across the open project.                                                                                              |
| **Document**                                                              | The editable state of an asset or settings in the authoring session. Opening another editor on it shares the same document.                                                                    |
| **Saved state / working state**                                           | The last successfully saved contents and the current editable contents. A new document can have working state before its first save.                                                           |
| **Edit target / transaction**                                             | The edit target is the document or project content the author is changing. A transaction groups all changes from one action, including changes to other documents.                             |
| **Undo scope**                                                            | The context used to choose a transaction from the shared history. Any affected document can request Undo or Redo of the whole action.                                                          |
| **Entity / component**                                                    | An entity is an object in a hierarchy. Components give it data and capabilities. An object in the UI refers to an entity, with no second actor hierarchy.                                      |
| **Placement / linked instance**                                           | A placement locates a use of an asset. A linked Scene instance is a placement with a source Scene and local overrides. Two uses of one source remain distinct.                                 |
| **Material instance**                                                     | An asset that inherits a material or another material instance and overrides selected properties. Its inheritance chain is independent of Scene placement.                                     |
| **Runtime**                                                               | The part of the engine that runs Worlds and executes project behavior.                                                                                                                         |
| **Runtime session**                                                       | One run of an activity such as Play or Simulate. It owns the lifetime of one or more Worlds.                                                                                                   |
| **World**                                                                 | An independent set of live entities, systems, time and simulation state. Nested Scenes and loaded cells participate in their containing World.                                                 |
| **Behavior component / World system**                                     | A behavior component acts on behalf of an entity. A World system coordinates work across the World and can outlive individual entities.                                                        |
| **Editor World**                                                          | The Scene's working state evaluated for editing. Selected systems can advance in preview while ordinary animation playback, physics and gameplay remain stopped.                               |
| **Simulate**                                                              | Run animation and physics in an isolated session with the editor camera and inspection tools. Gameplay stays off.                                                                              |
| **Play / PIE**                                                            | Play in Editor starts a fresh session in the editor window from the chosen Scene's working state, including unsaved edits. Gameplay, animation and physics run in isolation from authoring.    |
| **Player / observer**                                                     | The player remains controllable in gameplay. An observer can inspect the same World through an independent camera. A Play session can have an observer without a player.                       |
| **Cell**                                                                  | A spatial unit for streaming parts of a World. An author need not split a Scene along cell boundaries.                                                                                         |
| [World partition / level streaming](#world-partition-and-level-streaming) | Partition organizes spatial membership. Level streaming requests or releases a region or Scene placement within the World.                                                                     |
| [Scatter / foliage / grass](#foliage-and-scatter)                         | Scatter places repeated objects. Foliage applies that to vegetation. Grass describes dense ground cover that can be edited in patches.                                                         |
| [Effect](#procedural-generation-and-effects)                              | A Scene process that produces a visual result over time, such as a particle emitter.                                                                                                           |
| [Environment](#environment)                                               | The World's outdoor conditions, including time of day, celestial sources, sky and atmosphere.                                                                                                  |
| **Streaming source**                                                      | A requester that specifies the region and services it needs, such as a player needing collision or a camera needing visible surfaces.                                                          |
| **Data Layer**                                                            | A named group whose activation controls participation in a World independently of where its members are placed.                                                                                |
| **TajsEngineLab / Lab workspace**                                         | TajsEngineLab is an authored project. The Lab workspace is a layout for comparison tools in any project.                                                                                       |
| **Fixture**                                                               | An asset defining a repeatable test case, its inputs, conditions and expected observations.                                                                                                    |
| **Experiment**                                                            | An asset defining what to run, measure and compare on a Fixture or Scene. A benchmark is an Experiment configured to measure performance.                                                      |
| **Run**                                                                   | One execution of an Experiment or an unsaved setup, with its actual inputs, measurements and results.                                                                                          |
| **Viewport snapshot / capture set**                                       | A viewport snapshot saves one image. A capture set records several requested outputs and the conditions used to produce them.                                                                  |

### Editor terminology

| Term                              | Meaning                                                                                                                                                            |
|-----------------------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Workspace / layout**            | The workspace is the author's working environment across all editor windows. Its layout describes where editors, panels and tabs sit.                              |
| **Native window / editor window** | A native window is an OS window managed through Platform. An editor window hosts part of the workspace in a native window.                                         |
| **Widget / panel / tab**          | A widget is a TajsUI element. A panel groups tools for a task. A tab brings a panel or editor to the front of a group.                                             |
| **Specialized editor**            | The tools and layout for working on a particular kind of content, such as a Scene or material. Closing its tab can leave the document open.                        |
| **Inspector**                     | A panel for inspecting and editing the properties of the current target in its editor.                                                                             |
| **Viewport / camera**             | A viewport presents an interactive rendered view of a World. Its navigation camera can be independent of an authored Camera component.                             |
| **Selection / focus**             | Selection identifies the items being inspected or manipulated. Focus determines which control receives keyboard input. Neither by itself changes authored content. |

Use the content name on the tab and the editor name for the tool. Opening **BrushedMetal** opens the **Material Editor**. A document view is an
internal term for one presentation of the document, including its local UI
state. The preview viewport is one part of that presentation.

### Data and execution

| Term                                                   | Meaning                                                                                                                                                                                             |
|--------------------------------------------------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Identity / version / revision**                      | Identity says which thing. A version identifies a particular state. A revision tracks change within an owner's history. Its number has meaning only in that scope.                                  |
| **Reference / resolution**                             | A reference names a target and the type expected there. Resolution checks what the target means in a specified context and whether it is available.                                                 |
| **Scene binding**                                      | An authored assignment connecting a declared input to a target. The Scene that makes the assignment owns it.                                                                                        |
| **Owner**                                              | The authority that can accept a change and publish the result. A worker or device performing computation does not thereby acquire that authority.                                                   |
| **Handle / generation**                                | A handle locates a live object in a particular owner. A generation distinguishes successive lifetimes of an owner or slot. Persist durable IDs and resolve them in the destination.                 |
| **Source / provenance**                                | Name the source boundary, such as a file, imported primitive or evaluated mesh. Provenance records the derivation and any lost correspondence.                                                      |
| **Product / cook / derived data cache (DDC)**          | A product is a named result with dependencies, from a cooked texture to a frame's depth buffer. Cooking builds a usable representation from source data. The DDC stores regenerable build products. |
| **Resource / backing**                                 | A resource is a usable allocation or object such as a GPU texture. Backing is the storage that supports it. Several readers or logical products can share backing.                                  |
| **Snapshot / publication**                             | A snapshot is a coherent, immutable observation of state. Publication makes a complete version available to its readers. A delta requires a known baseline.                                         |
| **Render view / frame**                                | A render view identifies one observation and its history across frames. A frame is one rendering of that view. A headless run can render without a viewport or window.                              |
| **FramePlan / render graph**                           | The plan identifies required products and effective providers for a frame. The render graph orders the work and manages execution dependencies.                                                     |
| **Consumer / reader / provider**                       | A consumer asks for a result. A reader uses a particular product. A provider implements the method that produces it. One system can play several roles.                                             |
| [Execution domain](#execution-and-memory)              | The authority and access rules for a set of mutable state. A thread or worker is one way to carry out that work.                                                                                    |
| [Borrow](#queries-and-borrowing)                       | Temporary permission to access a value or range within a defined scope.                                                                                                                             |
| [Lifetime claim](#recording-submission-and-retirement) | An outstanding use that prevents release or unsafe reuse of the named generation.                                                                                                                   |
| [Operation and result status](#failure-and-recovery)   | What happened to the work and what a particular reader can still use are separate observations.                                                                                                     |
| **Demand / admission / residency**                     | Demand states what readers want. Admission decides what can be funded. Residency describes the backing available for use. A request or pending upload proves neither availability nor use.          |
| **Streaming**                                          | Bringing data into use and releasing it as demand changes. World, asset, geometry and texture streaming have different units of work and criteria for readiness.                                    |
| [Output / debug view](#output-and-debug-views)         | An output has a defined numeric or categorical meaning. A debug view makes a result or diagnostic visible.                                                                                          |
| **Retirement**                                         | A superseded resource remains protected until its final readers and submitted work are finished. A logical eviction can precede physical release.                                                   |
| **Requested / effective**                              | Requested records intent. Effective identifies the resolved behavior and the reason for any difference. Execution evidence shows what actually ran.                                                 |

### Geometry and image formation

| Term                                             | Meaning                                                                                                                                                                                                                        |
|--------------------------------------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Evaluated surface**                            | A placed section at a specified World revision and pose, including its material binding and applicable deformation.                                                                                                            |
| **Source geometry**                              | The geometry a product derives from. Name the stage and revision, such as an imported mesh before simplification or a surface after deformation. Exactness refers to that named input.                                         |
| **Proxy**                                        | A substitute representation with a stated approximation and limits, such as a coarse mesh covering a region while finer pages load.                                                                                            |
| [Native mesh](#canonical-geometry)               | The editable definition of supported topology, attributes, assignments and deformation inputs. A raster vertex or cluster represents one use of that definition.                                                               |
| **Canonical geometry**                           | The geometry a producer owns as its authoritative definition. For a native mesh this includes point and corner identity. For terrain it can be an editable recipe.                                                             |
| **Bind pose / morph target**                     | The bind pose relates undeformed mesh points to their joints. A morph target supplies attribute changes relative to a named base. A pose specifies the joint transforms and morph weights to evaluate.                         |
| **Fallback**                                     | An alternative used when the requested result cannot be supplied. A geometry fallback can use an exact retained mesh or an acceptable proxy. Report which was used and why.                                                    |
| **Representation**                               | A physical form serving a reader, such as indexed streams, cluster pages, ray acceleration input or a collision shape.                                                                                                         |
| **Cluster / page / cut**                         | A cluster groups geometry for processing. A page groups data for transfer and residency. A cut selects hierarchy elements that together represent the required surface.                                                        |
| **LOD / residency / winner**                     | Level of detail describes a representation's fidelity. Residency supplies backing. A reader also needs a valid mapping and compatible inputs. The winner is the representation that actually supplied a sample.                                                   |
| **Correspondence**                               | The mapping between a result and a named input. Object identity, section identity and a known original face are distinct claims.                                                                                               |
| **Source triangle / source face**                | A source triangle belongs to a named section before reordering or simplification. A source face is the boundary supplied by the producer. Two triangles can come from one quad. Recover the face through the recorded mapping. |
| **Exact / approximate / incomplete**             | Exact names a reference and its numeric conventions. Approximate permits stated error. Incomplete means required coverage or evidence is missing. A proven miss differs from an unknown answer.                                |
| **Coverage / visibility / transmittance**        | Coverage decides participation at a sample. Visibility asks whether a connection is blocked. Transmittance measures how much passes along it.                                                                                  |
| **Signal / binding / resident view**             | A signal is a typed property. A binding supplies its producer and mapping. A resident texture view exposes available levels of a particular cooked product.                                                                    |
| [Decal](#decals)                                 | A material layer applied to selected receivers by projection or an authored overlay.                                                                                                                                           |
| [Mip / tile / SVT](#streaming-virtual-texturing) | A mip is a resolution level. A tile covers part of a level. Streaming virtual texturing retrieves tiles of cooked content on demand.                                                                                           |
| [Virtual shadow map (VSM)](#virtual-shadow-maps) | A paged light-space representation generated from casters for shadow queries. Here VSM always means virtual shadow map.                                                                                                        |
| **Contribution / estimator / output**            | A contribution is a physical term. An estimator computes it. An output exposes a result for viewing or measurement.                                                                                                            |
| **Method / technique / composition**             | A method is a way to obtain a result. It can use one technique or a composition of cooperating techniques. A provider implements that method.                                                                                  |
| **Render pipeline / pass**                       | A render pipeline describes the operations that produce a rendered result. A pass is a unit of work scheduled by the render graph. A graphics or compute pipeline state object configures device execution.                    |
| **Baseline / reference / qualified**             | A baseline is a named comparison. A reference supplies an expected answer within stated limits. Qualified describes a tested claim for a specified scope.                                                                      |

## Foundations

A shared guarantee starts with the question a caller needs answered.
Follow it from the meaning of the data through its representation, use,
failure and release. See [system dependencies](#system-dependencies) for
the readers that rely on each answer.

### Fundamental models and contracts

Two questions come before choosing an algorithm. What do we mean to
represent? What can another system rely on when it uses the result?

| Foundation     | S0 · Model or assumption                                       | S1 · Guarantee at an engine boundary                                                     |
|----------------|----------------------------------------------------------------|------------------------------------------------------------------------------------------|
| Mathematics    | Ideal quantities, discrete decisions and finite approximations | State the domain, representation and error that can change a decision.                   |
| Machine        | Finite storage, parallel execution and asynchronous devices    | State who can access which bytes, in what order and until when.                          |
| Physics        | A chosen model of motion, contact, light or another phenomenon | Name the quantities, units, simplifications and range where the model applies.           |
| Information    | Identity, relationships, state and change over time            | Establish which version was observed, who can replace it and what remains valid.         |
| Product intent | An authoring task or research question                         | Identify the observable outcome, acceptable degradation and evidence needed to trust it. |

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

### Core primitives

These are the low-level facilities that the rest of the engine can rely on.
Use standard, platform or library implementations where they fit. This list
does not prescribe a directory layout or require a custom implementation.

| Facility          | What it provides                                                               | Where its responsibility ends                                                                   |
|-------------------|--------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------------|
| Platform          | Native windows, input and device discovery, clocks, files and OS services      | The host decides which window or view receives an action. Graphics owns GPU operations.         |
| Memory            | Allocation, arenas, pools, alignment, usage tracking and budget enforcement    | Domains define valid substitutions. Shared resource management decides which backing to retain. |
| Execution         | Jobs, worker pools, task dependencies, priorities and cancellation             | The submitting owner decides whether to publish a result.                                       |
| Synchronization   | Atomics, locks, events, queues and completion fences                           | A fence can establish completion. The reader still checks success and the relevant revision.    |
| Containers        | Arrays, maps, sets, sparse storage and bitsets                                 | Storage order carries no implied simulation or drawing order.                                   |
| Types             | Numeric types, typed IDs and handles, optional values and results              | Each owner defines identity scope, validity and missing-value behavior.                         |
| Mathematics       | Vectors, matrices, transforms, bounds and intersection primitives              | Callers specify coordinate frames, units and required precision.                                |
| Hashing           | Content digests, identity hashing and cache key construction                   | A product owner declares every input that can change the result.                                |
| Strings and paths | Encoding, formatting, interning and filesystem path operations                 | The catalog owns virtual paths and asset identity.                                              |
| Events            | Dispatch, subscriptions, messaging and listener lifetime                       | Domains define event meaning and required ordering.                                             |
| Diagnostics       | Logging, assertions, error reporting and crash context                         | The owner explains the failure and available recovery.                                          |
| Profiling         | CPU scopes, GPU timestamps via Graphics, memory statistics and correlation IDs | A measurement needs a workload, interval and interpretation.                                    |
| Configuration     | Typed values, defaults, validation and reporting of value sources              | Each settings owner defines scope, precedence and permitted overrides.                          |
| Serialization     | Binary and structured encodings, schema representation and validation          | Projects and domains own durable formats and transaction rules.                                 |
| Reflection        | Type and property metadata, registration and lookup                            | Components and assets define legal operations. Editors choose how to present them.              |

Keep dependencies pointing toward the reusable mechanism. For example, a
scheduler can prioritize a job with a deadline without knowing what a shadow
map is. A shared property description can support the Inspector, a command
and serialization while the component still owns validation of an edit.

### Information model

#### Identity and scope

Place the same lamp twice in a room. Both bulbs come from one authored
entity. The room has two distinct bulbs. Opening Play gives each bulb a
live counterpart that can change independently of the editor.

| What needs identifying   | What distinguishes it                                                                                                             |
|--------------------------|-----------------------------------------------------------------------------------------------------------------------------------|
| Asset                    | Its persistent ID in the project or Engine Content catalog                                                                        |
| Authored entity          | Its owning Scene and persistent entity ID                                                                                         |
| Member of a linked Scene | The containing Scene, placement and ordered path of source Scene and entity IDs through nested placements                         |
| Live entity              | The World lifetime and the entity's current handle and generation                                                                 |
| Evaluated surface        | The live placement and section at a specified state and pose. A page or draw index can change while the section remains the same. |

Preserve authored identities through moves, renames, saves and reloads.
Undo can restore a removed entity. A new entity created after Undo must
never inherit the removed entity's references or overrides by reusing its
ID. Persist the target's durable identity and resolve it in the destination
World. A handle from a previous Play session expires even if the same Scene
starts again at the same tick.

#### Typed references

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

| Observation             | What the caller can conclude                                                                                                                       |
|-------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------|
| Unassigned              | No target was chosen. The property determines whether this is allowed.                                                                             |
| Known but unavailable   | The target still exists. Its cell may be unloaded, its layer inactive or a required product pending. Preserve the reference and report the reason. |
| Unverified              | Available information cannot establish existence or compatibility. Preserve the target for later resolution.                                       |
| Missing or incompatible | The target was removed or cannot provide the required type. Show the broken assignment and allow repair.                                           |
| Resolved                | The requested target is usable in this context. Check its lifetime again after a World change.                                                     |

Returning to a cell can make the same logical Door available through a new
live handle. A different Door with the same name must never take its place
silently.

Resolution answers the requested question. Two components may refer to one
another and bind by identity before either starts. A service that needs
another service to be running must declare that separately. If both require
the other to start first, diagnose the cycle and keep them inactive.

#### State and versions

Distinguish the version of the data from the operation that produced it.
An edit can change working state without saving it. An asynchronous save can
advance the saved baseline while editing continues. Undo can restore
earlier content while work from the abandoned edit is still running.

| Scope                   | What a change tells us                                                                                                                |
|-------------------------|---------------------------------------------------------------------------------------------------------------------------------------|
| Saved asset             | Which revision the catalog publishes for that asset. Its dependencies can change separately.                                          |
| Authoring transaction   | Which documents changed together in one action. Each exposes its part of the shared history and its changes since the saved baseline. |
| Evaluated World         | Which inputs, overrides, poses and simulation state were observed together in this World lifetime.                                    |
| Derived product         | Which inputs and interpretation the producing domain used. Its content can remain valid across several publications.                  |
| Experiment run          | Which inputs and results the run recorded. Later edits to the Experiment leave that evidence intact.                                  |
| Reader's change history | Which changes this reader can account for since its last observation. Different readers can have different histories.                 |
| Publication and frame   | Which data a reader accepted and which execution used it. Publishing identical data twice can produce two distinct observations.      |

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

#### Dependencies and invalidation

The catalog tracks authored dependencies. Each World tracks live relationships
and evaluation. Materials track signal inputs, the renderer tracks frame
products and history, and streaming tracks demand. Each domain owns its graph.
Use common identities, scoped versions and reasons for changes so a tool can
follow a dependency across those boundaries.

| Relationship | Example                                          | Consequence                                                                               |
|--------------|--------------------------------------------------|-------------------------------------------------------------------------------------------|
| References   | A panel names a Door                             | Validate the assignment. Loading requires separate demand.                                |
| Owns         | A World owns a live entity                       | The World controls its lifetime and accepts changes to it.                                |
| Derives from | A coverage mip uses alpha and a cutoff           | Recheck the product when either input changes.                                            |
| Requires     | A shadow query needs caster coverage             | Report incomplete coverage if a required input is unavailable.                            |
| Observes     | A viewport reads a World snapshot                | Identify the exact publication seen and protect it through use.                           |
| Invalidates  | A changed mask makes a cached shadow suspect     | Withdraw the affected validity claim until checked or replaced.                           |
| Implements   | A renderer pass supplies a declared shadow query | Link the actual provider, supported cases and build revision.                             |
| Qualifies    | An independent cutout fixture checks visibility  | Attach the reference, conditions, measured error and remaining limitations to that claim. |

Trace in both directions. From a shadow, show the caster, mask and revisions
used. From the mask, show [which results can change](#what-changes-invalidate).
Renaming the image updates the browser. Editing its alpha can affect camera
coverage, shadows and ray hits while leaving vertex positions intact.

Explain why a product was invalidated, rebuilt, reused, retained or retired,
including the triggering change and remaining readers. Invalidation can be
immediate while rebuilding waits for demand. Narrow the affected set when
the dependencies establish it. If a reader missed changes, conservatively
recheck the affected scope.

### Shared contracts

#### Arithmetic and error

Choose the comparison from the consequence of an error. A small position
error can be acceptable for display and still reverse a visibility decision.

| Kind of result        | Required behavior                                                                                                                            |
|-----------------------|----------------------------------------------------------------------------------------------------------------------------------------------|
| Discrete              | Compare IDs, generations, counts, flags and topology exactly within their stated domain. Define tie handling where order affects the answer. |
| Measured quantity     | State units, a valid range and an absolute or relative error limit. Include a rule near zero.                                                |
| Conservative decision | State which mistake is forbidden. A broad phase may admit extra work. It must retain every possible hit in the supported domain.             |
| Estimate              | State the target, sampling distribution, possible bias and uncertainty. One plausible sample cannot establish accuracy.                      |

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

#### Coordinates, numbers and physical meaning

Use metres, seconds, kilograms and dimensionless scale. Name angle units at
every boundary. Use radians in trigonometric expressions and convert degree
fields explicitly. Distinguish axes, rotation order and local or World axes
when exchanging Euler angles.

| Convention        | Native meaning                                                                                                                                                                                                       |
|-------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Axes              | Left-handed World and camera frames. At zero camera rotation +X is right, +Y up and +Z forward.                                                                                                                      |
| Composition       | Row vectors. Apply a local transform before its parent with `local × parentWorld`. A local point reaches clip space through `point × world × view × projection`.                                                     |
| Affine quantities | A point includes translation. A displacement uses the linear part only. A unit direction must be normalized in the space where its length matters.                                                                   |
| Normals           | For an invertible linear part `A`, transform a row normal with `transpose(inverse(A))` and normalize. Check conditioning before inversion.                                                                           |
| Orientation       | For a nondegenerate ordered triangle (a, b, c), `cross(b − a, c − a)` gives the oriented unit normal scaled by twice the area. Keep outward orientation, front-facing status and the shading normal distinguishable. |
| Tangent frame     | Use a unit normal N and perpendicular unit tangent T for the chosen UV chart. Reconstruct the bitangent as `sign × cross(N, T)` with sign +1 or −1.                                                                  |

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

#### Projection, coverage and rays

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

#### Sampling and reconstruction

Define the quantity over its domain before choosing the sampler. A center
sample, the average over a pixel and the average over a moving shutter can
all be correct answers to different questions.

| Boundary       | Required statement                                                                                                                       |
|----------------|------------------------------------------------------------------------------------------------------------------------------------------|
| Signal         | Quantity, units, parameterization, support and discontinuities. Identify discrete categories such as material IDs.                       |
| Footprint      | How a pixel, ray, texel, time interval or other sample maps into the signal domain. Include orientation and anisotropy when they matter. |
| Filter         | Kernel, normalization, edge extension, transfer conversion and treatment of missing input. Define which space is filtered.               |
| Estimate       | Sample positions or distribution, weights, correlation, expected bias and the rule for combining contributions.                          |
| Reconstruction | Which samples and history are compatible, which guides may reject them and how confidence or absence is reported.                        |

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

#### Machine and execution model

Use the [target machine](#direction) to set the baseline. Zen 3 CPU cores,
RDNA1 GPU execution, host memory, the 8 GB device and storage have different
limits. On Windows 11 and D3D12, query capabilities and available budgets
at the point of use. Record adapter, driver, runtime, shader target and
compiler settings for claims that depend on them. Installed capacity is
not the budget available to one workload.

| Boundary            | What must hold                                                                                                                                                                                                           |
|---------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| CPU tasks           | Declare who mutates each range and which operation makes completed writes visible. Conflicting accesses require synchronization. A priority or likely completion order gives no ordering guarantee.                      |
| SIMD and GPU waves  | Specify required widths, active lanes and collective participation. Handle partial groups, divergence, empty input and tails. A wave operation covers its participating lanes only.                                      |
| GPU workgroups      | Define initialization, shared-memory visibility and legal barrier participation. Cross-group dependencies require a mechanism with sufficient scope. Avoid waiting for a group that may never be scheduled concurrently. |
| CPU and shader data | Agree on scalar widths, signedness, offsets, strides, alignment, matrix layout, binding type and indexing. Check actual compiled layouts and decode asymmetric known values in both directions.                          |
| Device queues       | Establish execution order, memory visibility and required resource states for each access, including aliasing. Order producer and consumer queues explicitly.                                                            |
| Storage and I/O     | Bound requests, decompression size and scratch space. Check short reads, format, identity and cancellation before exposing results.                                                                                      |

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

#### Physical models

Name the physical quantity before choosing a storage format or slider.
Distinguish a measured value, a parameter of an idealized model and an
artistic control. Preserve the author's units across the Inspector, import,
animation, simulation, shaders and capture metadata. Convert once at an
identified boundary.

##### Motion and contact

| Quantity            | Convention                                                                                                                                                            |
|---------------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Position and motion | Metres, metres per second and metres per second squared in a named frame. Express angular rates in radians per second about a stated axis.                            |
| Inertia             | Mass in kg, center of mass in a stated frame and inertia tensor in kg·m² about a named point and basis. Keep the visual pivot independent.                            |
| Interaction         | Force in newtons, impulse in N·s and torque in N·m. Specify point of application and duration.                                                                        |
| Contact             | Identify both shapes, pose times, normal direction, separation sign, tolerance and the interval tested. State the friction, restitution and combination rules in use. |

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

##### Light and color

Keep radiometric energy quantities and photometric, vision-weighted
quantities distinct. A conversion between them requires a declared spectral
or color model. Report what the RGB channels encode and how to recover
the physical quantity from any scaling or pre-exposure.

| Role                                                | Radiometric quantity  | Photometric quantity     |
|-----------------------------------------------------|-----------------------|--------------------------|
| Total emitted power                                 | Flux in W             | Luminous flux in lm      |
| Point or spot emission per solid angle              | Intensity in W/sr     | Luminous intensity in cd |
| Light incident per unit area                        | Irradiance in W/m²    | Illuminance in lx        |
| Directional flow per projected area and solid angle | Radiance in W/(m²·sr) | Luminance in cd/m²       |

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

##### Scattering and media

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

#### Data and persistence

Follow the [information model](#information-model) across every handoff.
Resolving an ID, reading a payload, accepting a change and durably saving
it are separate operations. Each can succeed while the next remains pending.

Keep the value and its validity separate. A zero value, a proven absence
and an unknown result must remain distinguishable through a cache lookup,
GPU readback, automation response and capture. For example, an empty hit
list can be complete for the loaded cells and incomplete for the requested
World region. Report the scope actually examined.

| Boundary              | Invariant                                                                                                                                                                                              |
|-----------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Schema                | Identify the type and format version, field meaning, required and optional values, units, defaults and valid combinations. Distinguish absence, explicit zero and an inherited value.                  |
| Stored representation | Define widths, byte order, string encoding, ranges and references. Serialize defined values. Process pointers, uninitialized padding, device addresses and transient handles carry no durable meaning. |
| Source conversion     | Retain source identity, content revision, import options, builder identity and known losses. Validate counts, indices, relationships and bounds independently of decode success.                       |
| Snapshot or delta     | Bind the payload to its owner, lifetime and revision. Apply a delta only to its declared baseline. Detect gaps, duplicates and obsolete replacements.                                                  |
| Derived result        | Key by all result-changing inputs, including interpretation, settings and relevant dependencies. Verify compatibility before reuse. Sharing bytes confers no shared authority to edit.                 |
| Durable publication   | Define the commit point and recovery behavior. A reader must observe a complete previous or new transaction. Preserve the recoverable baseline on failure.                                             |

Validate staged changes before replacing live state. Reject cycles where
the relationship requires a hierarchy. Define cycle handling for graphs
that permit them. Preserve unresolved references for repair when possible.
An incompatible schema must produce a clear diagnostic. Native formats
can evolve under the [project compatibility policy](#direction).

**Recovery check.** Interrupt a save before and after catalog publication.
Reopen and verify references and contents, including shared dependencies.
Evict derived data and repeat. Distinguish missing originals from products
the engine can regenerate.

An ordinary file move can outlive a failed [catalog update](ARCHITECTURE.md#project-storage).
Interrupt a move between the two. Reopen the saved native assets, report
the unresolved source location and offer repair. To repair only the
location, verify the identities of all required files against their
recorded fingerprints. Changed inputs require [reimport review](#reconciliation-and-repair).

#### Time, authority and change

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
3. Publish a coherent replacement together with the revisions and change
   information needed to judge reuse. Invalidate using old and new influence,
   including removals. A reader must establish validity against the new
   inputs before calling a cached answer current. Rebuilding can follow later.
4. If a reader missed a revision or cannot establish what changed, rebuild or
   reset conservatively. Keep the prior usable version where allowed.
   Preserve unrelated work. Identify any permitted
   stale result and its version, or report pending, degraded or unavailable.
   A failed operation leaves unrelated edits intact.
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

#### Resources and caches

| Decision                                     | Owner                                                                                                                                                   |
|----------------------------------------------|---------------------------------------------------------------------------------------------------------------------------------------------------------|
| What must a request deliver?                 | Each reader states its required coverage, desired quality and acceptable degradation.                                                                   |
| Is a product valid, and what can replace it? | The producing domain defines valid representations and which alternatives meet each reader's requirements.                                              |
| Which requests fit together?                 | Shared resource management combines demand across views and domains, admits competing allocations and decides which optional detail to retain or evict. |
| How does admitted data reach its readers?    | Streaming schedules reads, preparation and transfer. The domain publishes ready mappings after checking the result.                                     |
| When can device memory be reused?            | Graphics tracks submitted work and completion. Release requires both GPU completion and the end of outstanding reader claims.                           |

Each persistent product has one owner. Specify its key, inputs and revisions,
readers, validity domain, error allowance, invalidation triggers, byte budget,
eviction order, fallback and retirement condition. An address or descriptor
index is insufficient identity.

Protect required coverage for admitted readers before allocating memory for
optional detail. A view's budget limits the optional detail it can fund.
Keep its desired quality visible even when the budget falls short. It can
use compatible detail funded by another view. Under pressure, shared resource
management decides what to release and reports lost detail or unmet
requirements.

**Contract.** A view submits, changes or withdraws its own demand. For each
shared product, streaming reconciles all admitted claims before starting
or canceling a transfer. The producer rechecks them before publication.
Closing the view that started a copy cannot cancel another reader's funded
work. If the last claim goes away, discard obsolete results and
[retire submitted work](#recording-submission-and-retirement) safely.
A descriptor can protect an old version without requesting more detail.
Remaining readers must make progress without waiting for a paused view
to poll. Views need no common frame boundary.

**Direction.** Assess a new reader against the peak during the transition.
Try approved reductions in optional detail first. If a new Lab comparison
still cannot fit beside Play, keep Play usable and offer to queue the run,
lower its requirements explicitly or cancel. If capacity shrinks under
existing readers, suspend affected operations that lack a safe substitute.
Never silently drop required collision, present an incomplete reference as
converged or reuse storage still in flight. Priority among otherwise
equivalent requests remains open.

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

#### Settings and effective behavior

| Scope                | Examples                                                                           | Persistence                                                              |
|----------------------|------------------------------------------------------------------------------------|--------------------------------------------------------------------------|
| Project              | Rendering methods, quality and work budgets                                        | Saved intent shared by views                                             |
| Scene and components | Active camera, environment, authored visibility, lens and light parameters         | Saved with the owning asset or placement override                        |
| Editor Settings      | Key bindings, workspace layout and presentation preferences                        | User-owned, independent of authored content                              |
| View and capture     | Free camera, diagnostic channel, temporary reference override, export sample count | Local to the request or session                                          |
| Experiment           | Named variants, method overrides, checks and stopping conditions                   | Saved in the Experiment when authored. Quick comparisons can stay local. |
| Device and runtime   | Available features, budget denials and effective fallbacks                         | Report as execution conditions. Leave saved intent intact.               |

The owner of a setting defines its meaning, units, default, validation
and allowed overrides. Editors, scripts and headless tools submit choices
to that owner. Show where a value came from, what was requested, what the
operation could use and what ran. A host should be able to explain a choice
without implementing the selection rules itself.

For a project setting, start with the saved or working version selected
by the operation or the documented default. Apply permitted view overrides,
then explicit run or capture overrides for that request. A named Experiment
uses its recorded inputs and inherits local overrides only by explicit
choice. Reject conflicts within one scope.
A free camera leaves the authored Camera intact. A device fallback
cannot rewrite a project preference.

Keep enablement separate from a chosen method and its quality settings.
For example, disable a contribution, change its quality, save and reopen.
It stays disabled. Work needed exclusively by that contribution stops.
A second view can still require the same data. Re-enable the contribution
and resolve the retained choices against the new conditions. If a method
cannot run, identify the [reason and outcome](#failure-and-recovery).

### Failure and recovery

**Report the operation and the answer separately.** A replacement can fail
while two readers keep using the previous version. The author needs to
know what failed, what each reader still has and what to do next. Use
the following meanings wherever they apply. Domains can keep their own
result types.

| Question                     | Meaning                                                                                                                                                                                                                                                                                    |
|------------------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Can this request be served?  | **Unsupported** means no allowed provider can supply the requested contract. **Denied** means admission refused this attempt, for example because the replacement peak would exceed capacity.                                                                                              |
| What happened to the work?   | **Pending** covers queued, waiting or running work. **Succeeded** means the named operation met its postcondition. **Failed** records an attempted operation that could not do so. **Canceled** withdraws this request's authority to publish. A newer request can supersede an older one. |
| Can the reader use a result? | **Ready** establishes the guarantees of the effective request. **Unavailable** means this reader has no acceptable result now. Identify any pending replacement separately.                                                                                                                |
| How close is it?             | **Exact** and **approximate** refer to a named control and error policy. **Degraded** means an allowed relaxation from the original request was used. A planned approximation can deliver the requested quality in full.                                                                   |
| Is it current?               | **Current** means valid for the specified inputs. **Stale** means an older result is being identified as such. **Unverified** means the relationship cannot be established.                                                                                                                |
| What can be concluded?       | **Complete** covers the required domain of the question. **Incomplete** identifies missing evidence that could change the answer. A complete search can return a miss.                                                                                                                     |
| Who can still read it?       | **Retiring** closes a version to new claims while existing claims drain. **Retired** ends its usable lifetime. Physical capacity can remain in a pool under a separate budget.                                                                                                             |

For example, after a texture edit the old mip range can be ready for a
live view under a declared stale allowance. It is still current for a
capture pinned to the old revision. A new exact capture must wait or
report unavailable. If the cook fails, report that failure even when
both existing readers can continue.

#### Recovery boundaries

1. Identify the operation, owner, input and destination versions, failed
   stage, affected readers and last usable result. Preserve the underlying
   cause through higher-level diagnostics.
2. Keep incomplete changes private. A failed stage either restores its
   previous valid boundary or isolates the affected state until it can be
   rebuilt. Never continue from a partially applied mutation as if it
   succeeded. Distinguish an unknown commit outcome from a rejected write.
3. Retry transient work within a stated limit and recheck authority first.
   Reconcile uncertain durable writes or submissions before repeating
   effects. Wait for a changed input, capability or budget when an identical
   attempt would fail again. Keep recovery and cancellation responsive.
4. Tell the user what remains usable, which actions can recover it and
   whether a retry, repair, reset or restart is required. A fallback keeps
   its own identity in captures, profiling and qualification.

**Cancellation has a boundary.** Withdraw the request, suppress its late
delivery and release its claims safely. Other readers can keep shared
work alive. Once a durable edit commits, reversal follows the applicable
Undo or repair operation. Once a queue accepts work, its resources remain
protected even if the request disappears.

### Execution and memory

An **execution domain** identifies who can change a particular state and
where changes become visible. It can use several workers. A single thread
can service several domains. The following ownership applies even when a
small run executes everything serially.

| Domain                   | Mutable state and handoff                                                                                                                                                                                            |
|--------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Native event loop and UI | The window's owning thread services native events. The UI context serializes widget changes and dispatch. It sends validated intents with explicit targets.                                                          |
| Authoring                | One project authoring session orders transactions, document changes and saved baselines. Workers receive snapshots. Only the session accepts a proposed edit.                                                        |
| World evaluation         | Each World orders its structural changes and grants scoped access to component values. Independent Worlds can progress concurrently. Readers acquire [published observations](#world-publications-and-slow-readers). |
| Preparation              | Workers own private scratch and exclusive output ranges. A completed build supplies a candidate to its product owner.                                                                                                |
| Rendering                | Each view owns its plan inputs and history. Shared products have separate owners. Workers can prepare independent passes against a fixed plan.                                                                       |
| Graphics                 | Each recording context has one writer at a time. Graphics orders submission on each queue, tracks completion and releases physical claims.                                                                           |
| Completion               | An I/O, task or device callback records an outcome for the proper owner. The owner checks the request and lifetime before changing visible state.                                                                    |

Start with serial mutation within an owner. Parallelize independent owners,
immutable reads, disjoint writes and explicit reductions. Include shared
metadata, caches and change tracking in the access declaration. A worker
holding an exclusive grant returns it before readers observe its output.
Respect platform thread affinity when moving execution between threads.

#### Tasks, progress and blocking

A job declares prerequisites, owned input lifetime, output destination,
resource needs, priority, cancellation and completion behavior. The
scheduler admits work against queue space, memory and the capacity to
finish it. Bound the number and bytes of waiting inputs, results awaiting
publication and superseded work awaiting disposal.

| Operation               | Caller guarantee                                                                                                                                                |
|-------------------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Try, enqueue or poll    | Return acceptance, current status or refusal without waiting for the work. Queue saturation cannot turn a large import into inline UI work.                     |
| Scoped parallel call    | The caller can participate and joins before its borrowed ranges expire. Bound the work on a latency-sensitive caller.                                           |
| Asynchronous dependency | Suspend the dependent work and release scarce execution capacity. Resume only after prerequisite success or an explicit failure decision.                       |
| Blocking wait           | Name what is awaited, who can advance it and the timeout or shutdown policy. Use it at explicit boundaries such as a synchronous export or controlled teardown. |

Normal input dispatch, painting and frame planning must not wait for disk
reads, shader compilation, full-device idle or an unrelated World. Defer
the dependent operation or reuse an allowed result. Keep the event loop
serviced during long operations. Never wait while holding the last worker,
lock, queue slot or owner access the producer needs. Detect dependency
cycles across workers and owners. Treat recursive callbacks as new work
at a safe boundary.

**Progress under pressure.** Coalesce obsolete requests before admission.
When the queue fills, reject, defer or reduce optional work with a reason.
An admitted, continuously runnable background job must receive execution
time under sustained interactive demand. Protect dispatch opportunities
and actual worker capacity. A prerequisite blocking urgent work inherits
enough service to release it. Split long CPU work at bounded cancellation
and scheduling points. Isolate blocking I/O from the workers needed to
serve its completions.

Declare the maximum service interval for the workload, its assumed work
slice and the limits on input and simulation delay. Track oldest runnable
age, time blocked by dependency or budget, work started and progress made.
A queue draining after the user stops interacting cannot establish this
guarantee. Worker counts, priority aging and reserved shares remain open.

#### Memory and synchronization

| Lifetime                             | Allocation and reuse rule                                                                                                                                                                         |
|--------------------------------------|---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Task or evaluation scratch           | Prefer local contiguous working sets. Reset a range only after all borrowed work joins. Promote escaping results into independently owned storage.                                                |
| Document, World or published version | Keep stable logical identity through relocation. Share unchanged immutable ranges. Charge old versions held by history, views and readers.                                                        |
| Staged or mapped bulk                | Check span, offset, alignment and size arithmetic. Track retained extents, committed memory, resident working set and temporary disk separately. A tiny surviving slice can hold an entire block. |
| Device and transfer                  | Charge physical backing once, including alignment, heap slack and replacement overlap. Reuse requires the [last reader's completion](#recording-submission-and-retirement).                       |

Measure requested size, live payload, reserved address range, committed
backing and reusable capacity separately. Report fragmentation when
enough total space exists but no suitable aligned extent can be allocated.
Permit compaction only through relocation-safe references or a replacement
generation. Profile locality and contention before prescribing a container,
arena or pool for every domain.

**Publishing writes.** Pair each handoff with a synchronization operation
that establishes visibility, such as a lock release and subsequent acquire,
a synchronized queue transfer or a completed join. Observing a counter
value without synchronization cannot establish visibility of the associated
writes. Keep borrowed pointers within the grant. Pin an immutable version
or re-resolve the handle for delayed work.
Declare a consistent lock order and release internal locks before invoking
external callbacks. Device access also needs the applicable queue and
resource dependencies.

**Shutdown.** Stop new admissions from the closing owner, cancel exclusive
requests, drain or transfer outstanding claims, then destroy dependent
state before its services. Keep completion processing available during
the drain. A timeout reports outstanding work and retains unsafe storage.
Closing one view must never require tearing down a shared scheduler.

**Check.** Keep an import runnable while continuously submitting short
interactive jobs. Saturate the queue, cancel a second import and close a
view holding an earlier result. Verify dispatch age, real progress, input
delay, bounded memory and safe shutdown in both normal and reversed order.

### Graphics

Graphics is the device foundation for rendering, TajsUI, compute, transfers
and measurement. A headless image processor can use it without a World.
TajsRenderer chooses the meaning of a view and the providers in its
[FramePlan](#rendering). A graph orders declared work. Graphics owns the
device operations that execute it.

#### Device, backing and bindings

| Responsibility          | What Graphics establishes                                                                                                                                                                                 |
|-------------------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Device and capabilities | One device lifetime identifies the adapter, supported operations and limits, shader targets, queue facilities and current budgets. Recheck requirements when that lifetime changes.                       |
| Allocation              | Bind resources to compatible committed, pooled, placed or sparse backing. Track ranges, alignment, aliases, mappings and sharing. Report costs and failures to [shared admission](#resources-and-caches). |
| Resource identity       | A resource generation identifies a device object and its declared shape, usage and subresources. A new mapping or interpretation can invalidate a binding even if an address repeats.                     |
| Views and descriptors   | A view selects a format, range and access. A descriptor makes a particular view accessible to a shader. Protect the descriptor contents, table or heap, resource and relevant backing together.           |
| Transfer                | Validate ranges, row pitches, formats, alignment and ownership. Track source and destination separately through copy, consumer access and readback.                                                       |
| Presentation            | Maintain a surface generation per host target with its output format, color encoding, buffers and pacing. A surface can change independently of the device.                                               |

A descriptor index can be reused only when earlier readers cannot resolve
it to new contents. For a live replacement, prepare a new binding version
or prove that all previous uses have ended. A sparse tile remap also needs
ordering against work using the previous mapping. Keep resource identity,
heap capacity and the texels actually initialized distinct in diagnostics.

#### Shaders and pipelines

Separate three questions when deciding whether work can be shared.

| Product                 | Identity and validation                                                                                                                               |
|-------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------|
| Compiled shader         | Transitive source contents, entry point and stage, defines and specialization, compiler and target versions, precision, layout and relevant options   |
| Binding interface (ABI) | Resource types and ranges, indexing, access, constants, offsets, strides, matrix conventions, stage interfaces and the device binding layout          |
| Pipeline                | Compatible shaders and binding layout, fixed state, formats, sample configuration and any device or driver constraints on reuse of compiled artifacts |

Reflect the compiled interface and check it against the supplying code.
Exercise asymmetric values through actual CPU and shader reads. A pipeline
cache hit cannot certify an incompatible binding. Ordinary parameter edits
reuse a compatible variant. Specialize only on declared inputs, bound
variant growth and expose compilation, queueing and cache costs.

**Hot reload.** Build a replacement privately. If the interface changes,
prepare the affected layouts, pipelines and bindings as a compatible set.
Publish to new plans after validation. Previously recorded work retains
its original set. Report the failing stage and source diagnostics. A failed
optional warmup leaves unrelated views usable. A required variant without
a valid substitute leaves the dependent method unavailable.

#### Render graph and transient storage

A pass declares the logical products and versions it reads and writes,
access type, subresource ranges, queue eligibility, side effects and any
external dependencies. Imported resources supply initial state and readiness.
Exports declare final requirements and who retains them. The graph must:

1. Validate producers, initialized ranges, write order and cycles. Keep
   side effects such as feedback, queries and readback when removing
   unused work. A history read names a previous publication.
2. Establish dependencies for conflicting accesses. Select legal queues
   and communicate ordering, visibility, transitions and aliasing needs to
   Graphics. A cross-queue wait alone cannot repair an incorrect state.
3. Reuse transient bytes only when the last use of one occupant precedes
   the first use of the next on every possible queue schedule. Pass numbers
   alone cannot prove this across queues. Initialize the new occupant.
4. Reserve required backing before dependent recording. A change to a
   provider or its guarantees returns to the resolver for a new plan.
   Record the actual schedule and any serialization introduced to fit.

A capture exporting a transient texture extends its lifetime or copies it
before reuse. A graph may overlap independent work where measured benefit
justifies the synchronization and memory cost. Exact queue assignment,
barrier grouping and allocation strategy remain open.

#### Recording, submission and retirement

Every recording can hold **multiple independent lifetime claims**. A
culling measurement and a lighting cache can both retain storage on one
command list. The set includes indirect inputs, command allocators, upload
ranges, descriptor generations, pipeline objects and query slots needed by
the recorded work. Deduplicating a shared claim must preserve its full scope.

| Boundary                 | Ownership and allowed reuse                                                                                                                                                                                            |
|--------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Record                   | Capture the exact generations and protect them before commands can outlive the caller. Keep speculative state local to the recording.                                                                                  |
| Discard before execution | Withdraw speculative transitions, outputs and history. Release only this recording's claims. Earlier submissions retain theirs.                                                                                        |
| Submit                   | Transfer claims to the submission and its queue timeline. A consumer can depend on a scheduled producer without a CPU wait when success and visibility are covered by the execution protocol.                          |
| Complete                 | Establish completion on each relevant timeline or an explicit join. Release each range after the final access and any outstanding host readers.                                                                        |
| Unknown outcome          | If execution may have begun but completion tracking failed, quarantine affected backing. A timeout, failed signal or failed presentation cannot authorize reuse. Resolve completion or end the device lifetime safely. |

**Upload and readback.** CPU preparation fills an owned upload range and
hands it to the copy operation. Keep it immutable through the copy's last
read. The destination can outlive that staging range by many frames.
Publish a ready mapping for the intended reader only with the necessary
dependencies. A readback reverses the handoff. Wait for successful execution
and CPU visibility, check its generation and retain the span until host
processing ends. Validate pitches and valid extents in both directions.

**Instrumentation.** Tie GPU queries to the actual queue, submission and
operation. Protect query and resolve ranges through collection. Report
canceled, missing or invalid observations separately from a zero duration.
Use the same identities in the [profiler](#profiling).

#### Presentation and device recovery

A viewport can render offscreen into a window shared with other views.
The host owns the layout. Graphics manages acquisition, presentation,
resize and replacement of the swapchain. Suspend presentation on an
unusable surface. Drain its outstanding buffer users before replacement.
Keep unrelated windows and compatible offscreen work alive. Distinguish
render completion, a present request, acceptance and evidence of display.

**On confirmed device loss**, preserve the editing session and attempt
bounded recovery.

1. Stop submitting to that device. Close its generation to new work and
   reject late callbacks as evidence for any replacement. Mark affected
   captures and measurements incomplete. Collect diagnostics where safe.
2. Isolate uncertain device work and abandon its resources through the
   device teardown path. Preserve documents, unsaved edits, history,
   source data and valid CPU products. Pause operations that require the
   lost device. Never reconstruct authoritative changes from a lost buffer.
3. Within a declared time and retry budget, recreate the device, recheck
   capabilities and admission, rebuild required bindings and surfaces,
   reset incompatible histories and resume only validated operations.
   Let optional detail return progressively.
4. If recovery fails, offer a device-independent route to save recoverable
   work and restart. Identify any missing data or failed save explicitly.
   Never assume a GPU-only editor can display its own recovery prompt.

#### A material changes twice

Three views use material A. Edit B needs a texture upload and shader
variant. Before the copy completes, edit C supersedes B and one view closes.

| Owner                                   | Decision                                                                                                                                                                                                    |
|-----------------------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Authoring session                       | Commit B and C as distinct edits. Closing a view leaves the working material at C.                                                                                                                          |
| Asset processing and shader preparation | Release unneeded requests. Finish work still shared by other readers. A validated immutable B product may remain cacheable even though B cannot replace C.                                                  |
| TajsMaterials and resource management   | Resolve C's actual requirements and remaining readers. Budget all overlapping generations. Keep A for pinned readers or as a disclosed temporary substitute where allowed.                                  |
| Graphics                                | Protect B's submitted copy through completion and A's older bindings through their last reads. Cancel only exclusive unsubmitted work. Reuse compatible shader or texture products after checking identity. |
| TajsRenderer                            | Adopt C in a new plan only with the right World input, variant, descriptors, upload dependencies and device lifetime. A third view closing cannot release either remaining view's claims.                   |

Repeat with a failed compile, a canceled command list, a late fence and
device loss after execution. Check the surviving document, displayed
version, memory peak and final release independently.

## System dependencies

Start with a result someone needs. To explain a missing shadow, follow the
light sample back to the receiver, eligible casters, pose and mask. To find
the impact of changing that mask, follow its readers forward through shadow
visibility, lighting and any history that used the result.

Read each handoff from **inputs** to **result** to **readers**. A reader
needs the result only when the operation uses it. For example, a texture
thumbnail can decode its image directly. A lit mesh thumbnail needs a
camera, surfaces and lighting. Neither operation requires starting gameplay.

| Follow this question                                       | Start here                                                                            |
|------------------------------------------------------------|---------------------------------------------------------------------------------------|
| Which facilities can several systems use independently?    | [Shared services](#shared-services)                                                   |
| How does a file or edit become usable content?             | [Content and authoring](#content-and-authoring)                                       |
| Which state belongs together at a particular time?         | [World evaluation](#world-evaluation) and [simulation](#simulation-and-other-domains) |
| Which inputs determine a pixel?                            | [Rendering dependencies](#rendering-dependencies)                                     |
| What changes when the same operation runs in another host? | [Hosts and tools](#hosts-and-tools)                                                   |
| Which work can start now, wait or survive a change?        | [Feedback and ordering](#feedback-and-ordering) and [change impact](#change-impact)   |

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

| Scope of reuse              | Examples                                                         | Check before sharing                                                        |
|-----------------------------|------------------------------------------------------------------|-----------------------------------------------------------------------------|
| Across projects or sessions | Engine Content, compatible immutable cooks                       | Source identity, interpretation, builder and access to the matching payload |
| Within a device lifetime    | Texture backing, geometry pages and pipeline objects             | Device generation, layout, usage, synchronization and remaining readers     |
| Within a World observation  | Poses, placed bounds, light and instance data                    | World lifetime, placement, evaluation stage, revision and region            |
| Within a view or sequence   | A selected cut, projected footprint, motion and temporal history | Camera, output, actual surface, sample domain and compatible prior state    |

### Working across systems

**Contract.** Start with a user action and a result. Trace requirements
back from that result, then trace changes forward from the authority that
accepted the action. Use the same questions for an import, simulation
step, frame, tool or experiment. The answers belong with the existing
[owners](#system-map). They need no universal graph or global update lock.

1. **Name the observation.** State which document or World, time, region
   and revision the reader means. Separate what must agree exactly from
   what can vary in accuracy, age or cost. A preview, an edit applied
   through that preview and a saved asset can have different requirements.
2. **Check the combination.** Match each producer's actual guarantees
   against its readers. Check coordinates, units, pose, ordering, coverage
   and lifetime where results join. Two individually acceptable substitutes
   may be incompatible together. A route with 20 mm of spare width cannot
   rely on two walls each allowed to encroach by 15 mm. Check the combined
   clearance or refine the walls.
3. **Choose the smallest coherent update.** Publish together the inputs
   that must agree for a given answer. Independent readers can advance
   separately. Reuse an older result when still valid, or identify its age
   and enforce an explicit stale allowance. Otherwise choose a permitted
   substitute, wait within the operation's limits or report the affected
   result [unavailable](#failure-and-recovery). Propagate that status to
   callers that depend on it.
4. **Follow consequences.** Recheck [old and new influence](#change-impact),
   including conditional reads, exclusions and pending work. A different
   result can change the next query, its resource demand and later state.
   Give [feedback](#feedback-and-ordering) a safe initial answer or a
   defined wait. Revalidate late completions against their destination.
5. **Exercise the sequence.** Check the first response, transition and
   settled result against a known expectation. Delay one producer, change
   a dependent input and repeat with an unrelated edit. Check cancellation
   or Undo where supported. Verify which work ran, stopped or stayed valid
   and the total cost to the user. If only a substitute ran, qualify it
   separately.

**When two systems cannot work together**, identify the first unmet
requirement. Separate a real conflict in meaning from a missing conversion,
a current provider restriction or a temporary shortage. The producer
describes supported data and conversions. The reader decides which losses
it can tolerate. The [resource owner](#resources-and-caches) decides what
fits. Resolve the cause at that boundary. Avoid a special implementation
for every pair of callers or a global quality switch for one reader's limit.

For example, a thumbnailer and the editor can both read a compiled
material. A camera-dependent expression needs an explicit preview camera,
a missing UV set needs a compatible surface or a reported limitation, and
an evicted mip needs a resource request. Treating all three as a failed
texture load would retry work that cannot solve the first two problems.

**Example — cut a trench across a path.** In a session supporting
[concurrent Edit and Play](#play-in-editor), sculpt across a terrain seam
in Edit. The author sees one [transaction](#publishing-an-edit).
The brush and Inspector must resolve the intended placement even while
tiles change. Update the terrain samples and holes together across the
seam. Recheck anchored objects and scatter. Their movement can affect
collision, shadows and queries beyond the stroke. The running Play World
retains its starting content and continues its own simulation.

Stop Play and start Simulate from the edit while preparation is pending.
A preview can show the trench before a new collider is ready. Protect
[motion](#physics-and-collision) through the swept region. Recheck a
route across the trench with a [navigation query](#navigation). Treat
the crossing as unknown until the new surface supports a decision. A
route entirely outside the affected area can remain valid. Collision
can become usable before a route does.

Stop Simulate and undo in Edit with a rebuild still pending. A late tile
cannot replace the restored state. Protect any remaining in-flight reads.
Save and reopen, then check the authored seam, references and the route
after preparation. Repeat with a paint stroke used only for color. It can
change reflected light while the collision and route stay valid.

Follow the same decisions [through a frame](#from-a-change-to-a-frame).

### Architectural references

Use a section link for a discussion and a stable provider anchor for an
individual handoff in the seven provider tables. For example,
[Graphics](#provider-graphics) and [TajsMaterials](#provider-tajsmaterials)
identify responsibilities even if a paragraph moves or a display name
changes. Keep the assigned anchor with the responsibility. If it splits,
retain the earlier link at the explanation of the split. Never reuse an
identifier for an unrelated job.

Follow the [relationship kinds](#dependencies-and-invalidation) in either
direction. A new mask threshold illustrates how to move between sources.

| Question                    | Where to follow it                                                                                                                                                                                            |
|-----------------------------|---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Who decides acceptance?     | [TajsMaterials](#provider-tajsmaterials) defines the cutoff and footprint. [Primary visibility](#provider-primary-visibility), [ray queries](#provider-tajsrt) and [shadows](#provider-tajsshadows) apply it. |
| What could change?          | Trace [affected readers](#what-changes-invalidate), including cached exclusions, while preserving unchanged geometry.                                                                                         |
| What implements this today? | Follow [material handling](ARCHITECTURE.md#materials-and-curves) and the [current rendering paths](ARCHITECTURE.md#supported-rendering-combinations) to the executing implementation.                         |
| How can it be exercised?    | Use [capture and comparison](DEVELOPMENT.md#capture-and-compare) for matched inputs and [qualification](#qualification) for the claim, independent control and limits.                                        |
| What did a past run prove?  | Resolve its design revision, producer, build, fixture, reference and retained evidence. A link to today's implementation cannot establish what ran then.                                                      |

Use revision-pinned sources for historical claims alongside living design
links. Check the identity of the linked provider as well as the existence
of the destination. An explorer can derive a view from these relationships
and attach observations from a build. Keep each decision and each piece of
evidence with its owner.

### Shared services

The [core primitives](#core-primitives) supply values, math, containers,
paths, allocation, synchronization and diagnostics wherever needed. Keep
domain policies with the callers. In particular, Core can execute an asset
job without learning the asset schema.

| Provider                                                                               | Inputs                                                                                          | Result                                                                    | Readers                                                                 |
|----------------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------------|---------------------------------------------------------------------------|-------------------------------------------------------------------------|
| <a name="provider-platform"></a>Platform                                               | Host requests and OS events                                                                     | Native windows, device events, clocks, files and I/O completions          | Hosts, input routing, storage, streaming and profiling                  |
| <a name="provider-execution-and-memory"></a>Execution and memory                       | Owned or protected inputs, prerequisites, priority and limits                                   | Admitted work, storage, completion, cancellation or failure               | Importers, builders, simulation, renderer and tools                     |
| <a name="provider-type-metadata-and-reflection"></a>Type metadata and reflection       | Domain declarations, field types, defaults and validation hooks                                 | Inspectable schemas and permitted operations                              | Serialization, commands, Inspectors, scripting and graph tools          |
| <a name="provider-configuration"></a>Configuration                                     | Typed definitions, values by scope and allowed overrides                                        | Requested values with provenance and validation results                   | Project, World, editor and frame resolvers                              |
| <a name="provider-graphics"></a>Graphics                                               | Device request, resource descriptions, encoded work and synchronization requirements            | Capabilities, allocations, submissions, readbacks and completion evidence | Resource management, renderer, UI compositor and diagnostics            |
| <a name="provider-shader-and-pipeline-preparation"></a>Shader and pipeline preparation | Shader sources and dependencies, specialization, compiler options, bindings and device features | Compiled code, checked layouts, pipeline readiness or diagnostics         | Rendering providers, GPU processing and UI drawing                      |
| <a name="provider-resource-management"></a>Resource management                         | Reader demand, costs, physical usage, replacement peaks and retirement state                    | Admission, limits, denials and release eligibility                        | Streaming, domain caches and frame planning                             |
| <a name="provider-streaming"></a>Streaming                                             | Admitted requests, storage locations, domain decoders and transfer capacity                     | Prepared payloads and transfer status for domain publication              | World cells, geometry pages, texture levels and other streaming readers |
| <a name="provider-diagnostics-and-profiling"></a>Diagnostics and profiling             | Owner, task, revision, view and submission identities with events and measurements              | Correlated work, failures, waits and costs                                | Host reporting, editor diagnostics, Experiments and qualification       |

[Configuration](#settings-and-effective-behavior) supplies intent. Each owner
resolves it against the current content, capabilities and budget. A shared
allocator can deny a request. Only the domain and its reader can decide
whether a smaller result still answers the question.

### Content and authoring

| Provider                                                                     | Inputs                                                                                       | Result                                                                   | Readers                                                        |
|------------------------------------------------------------------------------|----------------------------------------------------------------------------------------------|--------------------------------------------------------------------------|----------------------------------------------------------------|
| <a name="provider-project-storage"></a>Project storage                       | Project location for reads, validated changes with expected versions and payloads for writes | Recoverable catalog generation and stable access to its referenced data  | Project open, authoring, import and streaming                  |
| <a name="provider-catalog-and-engine-content"></a>Catalog and Engine Content | Saved project inventory and read-only engine definitions                                     | ID, path, type, dependency and provenance lookup                         | Documents, Content Browser, builders and runtime resolution    |
| <a name="provider-import-and-reimport"></a>Import and reimport               | Source bytes, conventions, settings, prior member identities and overrides                   | Staged native assets, relationships, correspondence and diagnostics      | Project authoring session and import review                    |
| <a name="provider-project-authoring-session"></a>Project authoring session   | Saved baseline, current documents, edit targets and validated commands                       | Coherent working changes, shared history, dirty state and save requests  | Editors, storage, previews, Play launch and Experiments        |
| <a name="provider-component-and-asset-types"></a>Component and asset types   | Field metadata, domain constraints, reference semantics and permitted edits                  | Validated values, dependencies, serialization and change information     | Import, authoring, Scene composition and World instantiation   |
| <a name="provider-scene-composition"></a>Scene composition                   | Root Scene, linked sources, placement paths, bindings and overrides at chosen revisions      | Resolved hierarchy, stable member identities and unresolved dependencies | World instantiation, source editing, validation and inspection |
| <a name="provider-domain-cooks"></a>Domain cooks                             | Resolved inputs, interpretation, product requirements and builder versions                   | Rebuildable products with compatibility keys and known losses            | Derived data cache, streaming and domain readers               |
| <a name="provider-graph-authoring"></a>Graph authoring                       | Typed ports, document operations and domain rules                                            | Validated connections and diagnostics for the domain compiler            | Material, procedural or behavior tools where supported         |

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

| Provider                                                                           | Inputs                                                                                       | Result                                                                        | Readers                                                          |
|------------------------------------------------------------------------------------|----------------------------------------------------------------------------------------------|-------------------------------------------------------------------------------|------------------------------------------------------------------|
| <a name="provider-runtime-session"></a>Runtime session                             | Mode, chosen starting state, settings, clock and activation requests                         | Independent World lifetimes, enabled systems and update contexts              | World systems, hosts, previews, Simulate and Play                |
| <a name="provider-time-and-update-coordination"></a>Time and update coordination   | Elapsed or controlled time, step policy, pause state and ordered input                       | Tick intervals, evaluation times and interpolation context                    | Runtime systems, previews, replay checks and presentation        |
| <a name="provider-tajsecs-and-entity-hierarchy"></a>TajsECS and entity hierarchy   | Resolved members, component schemas and accepted structural changes                          | World-scoped handles, component queries and ordered relationships             | Transform evaluation, simulation, extraction and inspection      |
| <a name="provider-world-membership"></a>World membership                           | Logical identities, layer state, streaming sources and available regions                     | Active population, exclusions and missing coverage per operation              | Simulation, spatial queries, extraction and tools                |
| <a name="provider-transform-and-pose-evaluation"></a>Transform and pose evaluation | Parent relationships, local values, authoritative motion and deformation                     | Placed transforms, evaluated poses, bounds and valid previous correspondence  | Geometry, collision, cameras, lights, audio and tools            |
| <a name="provider-camera-evaluation"></a>Camera evaluation                         | Selected component or navigation camera, transform, lens, viewport and origin                | View and projection, ray mapping and previous-view correspondence where valid | Visibility, detail demand, picking, reconstruction and capture   |
| <a name="provider-spatial-indexing"></a>Spatial indexing                           | Population, evaluated bounds, query domain and change history                                | Candidate sets with region and validity information                           | Visibility, collision, navigation, ray builds and editor queries |
| <a name="provider-world-publication"></a>World publication                         | Agreed evaluation stage, member identities, poses, bindings, lights, environment and changes | Coherent observations and deltas for a known baseline                         | Render extraction, audio, tools, capture and downstream queries  |

The [simulation systems](#simulation-and-other-domains) operate on the
World at named stages. A physics step can read starting transforms and
provide new body poses. The published pose identifies which result won.
Readers can use different subsets of the same state. A camera-visible
instance list has insufficient scope for an audio listener, navigation
agent or off-screen caster query.

### Simulation and other domains

These systems share [World evaluation](#world-evaluation). Identify the
World, region, time and dependencies of every result. A project can use a
subset. Actual update rates and the order of independent systems remain open.

| Provider                                                                   | Inputs                                                                               | Result                                                                                   | Readers                                                                        |
|----------------------------------------------------------------------------|--------------------------------------------------------------------------------------|------------------------------------------------------------------------------------------|--------------------------------------------------------------------------------|
| <a name="provider-input-routing"></a>Input routing                         | Device events or recorded input, focus, capture and action bindings                  | Ordered actions for the intended context, including release on focus loss                | Editor tools, UI, observer controls and gameplay                               |
| <a name="provider-behavior-and-scripting"></a>Behavior and scripting       | Enabled behavior components, World systems, typed references, actions and events     | Validated requests to the responsible World or domain owner                              | Simulation, spawning, camera control, UI and project logic                     |
| <a name="provider-animation-and-deformation"></a>Animation and deformation | Clips, skeletons, poses, morphs, skinning, time and any physics constraints          | Evaluated pose, deformed surface inputs, bounds and valid previous correspondence        | Transform evaluation, raster, rays, collision where driven and authoring tools |
| <a name="provider-physics"></a>Physics                                     | Active bodies, shapes, controls, forces, constraints and step interval               | Simulated poses, contacts, sweeps and overlap results                                    | World evaluation, gameplay, animation and inspection                           |
| <a name="provider-navigation"></a>Navigation                               | Agent requirements, traversable surfaces, obstacles and regional coverage            | Traversability, routes and incomplete-region status                                      | Agents, project logic and authoring tools                                      |
| <a name="provider-terrain"></a>Terrain                                     | Authored surface, placement, sculpt and paint edits, holes and region membership     | Versioned surface, affected regions and sampling data                                    | Geometry, materials, collision, navigation, scatter and terrain tools          |
| <a name="provider-foliage"></a>Foliage                                     | Placement recipe, surface samples, overrides, wind and time                          | Stable placements, variation, motion and bounds                                          | Geometry, shadows, spatial queries and editing                                 |
| <a name="provider-procedural-generation"></a>Procedural generation         | Recipe, parameters, seeds, source versions and requested region                      | Reproducible content or fields with provenance and bounds                                | World composition, terrain, scatter, effects and authoring                     |
| <a name="provider-effects"></a>Effects                                     | Emitter state, fields, time, seeds and optional collision or pose inputs             | Particles, deformation or volume data with bounds and restart conditions                 | Visibility, lighting, playback and preview                                     |
| <a name="provider-environment"></a>Environment                             | World clock, atmosphere, celestial parameters and authored overrides                 | Sun and moon, visible sky and separately identified illumination and reflection products | Lighting, background, materials, effects and tools                             |
| <a name="provider-audio"></a>Audio                                         | Listener and source poses, events, clips, session time and optional acoustic queries | Session-scoped playback and mix                                                          | Output device, project controls and preview tools                              |

The [Editor World](#editor-world) describes which systems advance in Edit,
Simulate and Play. [Runtime](#runtime) coordinates their lifetimes.

### Rendering dependencies

Start from the requested outputs, including debug views and any future
refresh that needs work now. Follow inputs backward until every required
product has an available producer or an explicit failure. A [FramePlan](#rendering)
records the selected combination. The tables describe possible paths through
that combination. A single implementation may supply several results.

| Provider                                                                                 | Inputs                                                                                           | Result                                                                                           | Readers                                                                     |
|------------------------------------------------------------------------------------------|--------------------------------------------------------------------------------------------------|--------------------------------------------------------------------------------------------------|-----------------------------------------------------------------------------|
| <a name="provider-scene-extraction"></a>Scene extraction                                 | World observation, region and reader requirements, referenced products                           | Stable instance and section identities, poses, bindings, lights, media and change ranges         | Planning, geometry, material and light preparation                          |
| <a name="provider-tajsrenderer"></a>TajsRenderer                                         | View request, extracted state, intent, capabilities, valid caches and admission results          | Effective settings, selected providers, required products and reader lifetimes                   | Render graph, diagnostics and capture                                       |
| <a name="provider-render-graph"></a>Render graph                                         | Pass declarations, external inputs, resource accesses and required outputs                       | Ordered work, synchronization and transient lifetimes                                            | Graphics submission and profiling                                           |
| <a name="provider-texture-processing-and-streaming"></a>Texture processing and streaming | Image and binding semantics, sampler requirements, cooked products and demand                    | Published levels, sampling metadata and unmet detail                                             | TajsMaterials, deformation, environment, tools and UI                       |
| <a name="provider-tajsgeometry"></a>TajsGeometry                                         | Evaluated sections, deformation, material requirements, reader regions and resident coverage     | Per-reader representations, correspondence, bounds, draw or build inputs and refinement requests | Raster, TajsBVH, shadows, GI and picking                                    |
| <a name="provider-tajsbvh"></a>TajsBVH                                                   | Eligible geometry, transforms, bounds and update history                                         | Valid acceleration structures and traversal candidates                                           | TajsRT and compatible spatial queries                                       |
| <a name="provider-tajsrt"></a>TajsRT                                                     | Ray interval, population, geometry, acceleration when used and hit acceptance rules              | Intersections, visibility or transmittance with completeness                                     | Camera rays, shadows, transport, selection and comparisons with other paths |
| <a name="provider-primary-visibility"></a>Primary visibility                             | Camera samples, eligible geometry, raster or ray provider and applicable material coverage       | Winning surface identity, depth and reconstruction data or a classified miss                     | Shading, guides, picking and diagnostics                                    |
| <a name="provider-decal-evaluation"></a>Decal evaluation                                 | Receiver attributes, projector or mesh mapping, eligibility, ordered layers and material signals | Changes to the declared receiver properties with layer provenance                                | Surface evaluation, lighting, ray hits and inspection                       |
| <a name="provider-surface-reconstruction"></a>Surface reconstruction                     | Winning primitive, placement, matching vertex data, sample coordinates and pose                  | Position, geometric and shading frames, UVs and footprint information                            | Material evaluation, receiver queries and guides                            |
| <a name="provider-tajsmaterials"></a>TajsMaterials                                       | Resolved bindings, texture views, procedural inputs, hit attributes and footprint as required    | Coverage, displacement, surface response, emission or boundary properties                        | Geometry evaluation, hit tests, light preparation and shading               |

**Separate the material questions.** A displacement input can change
geometry before a hit exists. A mask can reject a candidate before the
winner is known. A roughness signal may only be needed for shading. Publish
the binding requirements early enough to plan each operation. Making every
candidate depend on a fully shaded winner would create a cycle.

| Provider                                                                                   | Inputs                                                                                            | Result                                                                 | Readers                                                     |
|--------------------------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------|------------------------------------------------------------------------|-------------------------------------------------------------|
| <a name="provider-light-and-environment-preparation"></a>Light and environment preparation | Evaluated emitters, emissive geometry, material signals, sky and sampling policy                  | Light samples, distributions, background and incident environment data | Direct lighting, GI and path integration                    |
| <a name="provider-direct-lighting"></a>Direct lighting                                     | Surface response, light samples, weights and visibility for each enabled connection               | Direct diffuse and specular estimates                                  | Lighting composition and integrators                        |
| <a name="provider-medium-evaluation"></a>Medium evaluation                                 | Ray segment, occupied media, density, optical properties, incident light and visibility as needed | Segment transmittance and, when requested, emitted and scattered light | Sky, fog, cloud and water evaluation, shadows and transport |
| <a name="provider-tajsshadows"></a>TajsShadows                                             | Receiver, light connection, eligible casters, coverage and transmission                           | Visibility or transmittance for that connection                        | Direct lighting and integrators requesting that connection  |
| <a name="provider-tajsgi"></a>TajsGI                                                       | Surface response, incident lighting, available scene queries and validated reuse                  | Indirect diffuse and specular estimates over declared paths            | Lighting composition and diagnostics                        |
| <a name="provider-tajsao"></a>TajsAO                                                       | Declared ambient term, local visibility inputs and scale                                          | Occlusion for that unresolved term                                     | Its designated lighting consumer                            |
| <a name="provider-tajspt"></a>TajsPT                                                       | Requested terms, camera or initial hit, scattering, emitters, media, queries and sampling policy  | Path estimates, sample counts and convergence information              | TajsLighting, Path Transport, Path Reference and comparisons |
| <a name="provider-tajslighting"></a>TajsLighting                                           | Enabled contributions, assignment of paths, visibility and estimator results                      | Accounted scene-linear contributions and combined lighting             | Reconstruction, exposure, raw outputs and comparisons       |
| <a name="provider-temporal-guides"></a>Temporal guides                                     | Current and prior surface correspondence, depth, camera, jitter and origin                        | Motion, projected depth and validity for matching samples              | Reprojection, denoising, upscaling and diagnostics          |
| <a name="provider-reconstruction"></a>Reconstruction                                       | Requested image, compatible guides, motion, history and validity                                  | Reconstructed image and next history for the view                      | Post-processing, display and diagnostic capture             |
| <a name="provider-post-processing-and-presentation"></a>Post-processing and presentation   | Selected image, exposure and display transform, optional UI and destination                       | Display output or export with processing identified                    | Editor, Play, headless output and capture                   |

For example, a camera ray can use TajsRT without enabling ray-traced
shadows. A shadow map can require off-screen geometry even if no ray runs.
TajsPT can integrate an indirect path directly without invoking a separate
GI estimator. An unlit ID capture can stop at visibility if its declared
coverage is available. The [lighting rules](#composing-techniques) determine
what can be combined. An independently computed reference must disclose
any production inputs or code it shares.

### Hosts and tools

| Provider                                                                                   | Inputs                                                                                        | Result                                                             | Readers                                                     |
|--------------------------------------------------------------------------------------------|-----------------------------------------------------------------------------------------------|--------------------------------------------------------------------|-------------------------------------------------------------|
| <a name="provider-application"></a>Application                                             | Launch mode, project location, arguments and available services                               | Configured host, validated operation requests and process outcomes | Editor, player, automation and command-line users           |
| <a name="provider-tajsui"></a>TajsUI                                                       | Host widget tree, layout, style, text, routed input and accessibility state                   | Interaction events, layout and draw commands                       | Editor tools, runtime interfaces, Gallery and UI compositor |
| <a name="provider-workspace-and-specialized-editors"></a>Workspace and specialized editors | Documents, property metadata, selection, focus and UI events                                  | Edit commands, view requests and user layout                       | Authoring session, viewports, previews and inspectors       |
| <a name="provider-viewport-and-picking"></a>Viewport and picking                           | Camera, render view, displayed publication and requested selection semantics                  | Image and a selection candidate tied to a World and placement      | Scene Editor, Outliner, Inspector, gizmos and Lab views     |
| <a name="provider-simulate-and-play-hosts"></a>Simulate and Play hosts                     | Launch snapshot, mode, controls and applicable project behavior                               | Session requests, observation and stop controls                    | Runtime, inspection, audio and presentation                 |
| <a name="provider-fixture-and-experiment-tools"></a>Fixture and Experiment tools           | Defined case, procedure, variants, evidence requirements and input revisions                  | Run request usable interactively or headlessly                     | Lab, ordinary project tools and automation                  |
| <a name="provider-capture-and-diagnostics"></a>Capture and diagnostics                     | Requested products, execution identities, readback completion and measurement context         | Images, numeric fields, work records and missing-output reasons    | Debug views, comparisons and performance analysis           |
| <a name="provider-reference-and-qualification"></a>Reference and qualification             | Defined claim, recoverable inputs, independent expectations, measured outputs and uncertainty | Scoped conclusions and reasons to recheck                          | Research, adoption decisions and regression checks          |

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

| Feedback              | What can proceed now                                                                      | What can change later                                                                                       |
|-----------------------|-------------------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------------------------|
| GPU detail requests   | Draw from a published, complete representation within the reader's allowance.             | CPU admission and completed uploads can change a later mapping after revalidation.                          |
| Budget denial         | Resolve a feasible plan or report the unmet requirement before submitting dependent work. | Another request can retry after capacity changes. Avoid repeatedly requesting the same rejected plan.       |
| Animation and physics | Read a named starting pose and apply the declared drive policy.                           | Publish the resolved pose and pass valid contact or motion results to the next consuming stage.             |
| Temporal rendering    | Use compatible prior observations or initialize without history.                          | Make the new history available only to a compatible successor.                                              |
| Editor preview        | Display a working value under the current edit target.                                    | Commit one transaction or cancel. A delayed preview cannot reinstate a canceled value.                      |
| Picking               | Resolve the display sample and layer against the retained [rendered observation](#one-surface-several-readers).                   | Resolve the intended target in the current document before editing. Reject an expired or ambiguous mapping. |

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

Follow actual dependencies from the changed value to affected results. Include
the previous influence of a moved or removed input. Check [surface changes](#what-changes-invalidate)
separately. A retained input can be physically shared even when its readers
must produce different answers.

Follow the effect until the next consumer can establish that its inputs
remain equivalent for its question. Include dependencies on absence. A
cached miss depends on the region searched, the candidates rejected and
the rules that rejected them. A new object or a newly opaque texel can
invalidate a result that never recorded a hit on either.

If the affected region is unknown, invalidate conservatively within the
dependent operation. Record the reason and cost. A whole-view reset can
be necessary for a changed light transport target. It gives no reason to
rebuild an unchanged mesh. See [the frame example](#from-a-change-to-a-frame).

| Change                                          | Reconsider                                                                                                        | Preserve when still valid                                            |
|-------------------------------------------------|-------------------------------------------------------------------------------------------------------------------|----------------------------------------------------------------------|
| Rename or move an asset                         | Catalog paths, browser, search and any explicitly path-dependent inputs                                           | ID-based references, placements and content-derived products         |
| Reimport a skeleton or mesh                     | Member matching, clip targets, skin bindings, material slots, correspondence, collision and derived products      | Unrelated working edits and previously pinned Play or capture inputs |
| Edit a linked Scene source                      | All placements using the changed version, local override validity, bounds and regional membership                 | Independent placements of other sources and unrelated overrides      |
| Sculpt terrain or open a hole                   | Surface samples, adjacent seams, anchored objects, scatter, collision, navigation, shadows and indirect influence | Distant regions whose dependencies exclude the changed area          |
| Change a layer or unload a cell                 | Participation, query completeness, subscriptions, retained state and remaining reader demand                      | Logical references, other Worlds and independently needed backing    |
| Change a light, sky or emissive material        | Light selection, distributions, affected visibility and radiance caches, accumulation and exposure                | Geometry and acceleration inputs unaffected by the edit              |
| Change the active method or output              | Required providers, pipeline variants, guide demand, compatible history and effective cost                        | Products still required by another method or view                    |
| Change a shader interface or compiler target    | Reflected layouts, bindings, pipeline compatibility, dependent caches and evidence                                | Original assets and CPU results independent of that interface        |
| Close a viewport, stop Play or replace a device | Expired destinations, pending work, subscriptions, device generations and last-reader retirement                  | Authored state and compatible products outside the ended lifetime    |
| Change a Fixture, reference or error limit      | Which claims earlier runs can support and which comparisons need repeating                                        | Original evidence with its recorded conditions                       |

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

| Exercise                                                                       | Trace to inspect                                                                            | What would reveal a broken boundary                                                                            |
|--------------------------------------------------------------------------------|---------------------------------------------------------------------------------------------|----------------------------------------------------------------------------------------------------------------|
| Reimport a moving cutout, then inspect one shadow                              | Source member → binding and pose → caster coverage → light connection → direct contribution | Camera and shadow silently use incompatible poses, or a stale cook replaces an edited binding                  |
| [Sculpt a path](#working-across-systems) and start Simulate before its navigation rebuild finishes        | Terrain edit → affected regions → collision and navigation readiness → query                | An old route is presented as current through a new hole                                                        |
| Open a material preview, change its light and close it during a texture upload | Preview World → view demand → shared upload → last reader                                   | The authored Scene's light changes or its texture disappears                                                   |
| Switch from a shaded view to object IDs                                        | Requested output → effective plan → coverage reads → identity → selection                   | Lighting still runs without a reader, or an expired draw index selects a different entity                      |
| Run one Fixture in the Lab and headlessly                                      | Input revisions → effective providers → completed observations → comparison                 | A workspace preference changes a supposedly matched result or a fallback is credited to the requested provider |

## Projects, Scenes and live state

A project can have unsaved edits, two views of a Scene and a running
Play session. For the [lamp](#system-map), the catalog tells us what
would reopen from storage. The authoring session tells us what the author
is editing. The World determines which live bulb the switch can change.

### Projects and assets

The Content Browser, importers, commands and editors use one inventory for
project-owned assets and the same lookup for [Engine Content](#engine-content).
Create, rename, move, delete and reference by stable identity. Folders and
filtered views show the same hierarchy. Moving an asset preserves references.
A missing startup Scene must leave the project openable for repair. Never
silently choose another startup asset.

#### Asset ownership

| Operation           | Authority                                                                                                                                                      |
|---------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Browse and resolve  | The Content Browser presents the project's catalog and working changes. Search indexes and thumbnails can be rebuilt from that inventory.                      |
| Import and reimport | The importer interprets source members and proposes changes with provenance. The authoring session validates and accepts the transaction.                      |
| Edit                | The asset type defines legal values and relationships. The document holds working state. The specialized editor supplies controls.                             |
| Save                | Project storage publishes the validated catalog changes and required payloads together. A storage location can change without changing an asset ID.            |
| Cook                | The product owner specifies the representation and its inputs for the intended readers. Asset processing runs the build and can reuse matching cached results. |

For example, one building file can produce a Scene, meshes and materials.
The import record relates source members to their project IDs. Moving a
material in the Content Browser changes its virtual path. Accepting **Reimport from File…**
updates the recorded upstream location. Recooking a mesh can replace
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

#### Native import and reimport

**Create native assets on import.** An imported building should open in
the same Scene, Mesh, Material and Texture editors as content made there.
A native asset has a project identity, a typed editable definition and
references to any required payloads. Storage can pack many assets together.
A new file per asset or a new image codec is unnecessary. See
[project storage](ARCHITECTURE.md#project-storage) and
[import ownership](ARCHITECTURE.md#import-ownership-and-persistence)
for current formats and limitations.

| Stage           | What the author can expect                                                                                                                                                                                                                                                 |
|-----------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Inspect         | See the proposed hierarchy, member identities, dependencies, units, material slots and unsupported data before accepting a consequential conversion. Identify missing external images and ambiguous mappings.                                                              |
| Convert         | Translate supported members into native definitions. Keep shared uses linked, distinct editable members distinct and the mapping back to their origins. Preserve the source data needed to rebuild supported content, including embedded and externally referenced images. |
| Accept and save | Accept the staged graph as one action. Save the definitions, references, import settings and required native payloads together. A saved project can reopen and rebuild its products without the original workstation's paths.                                              |
| Prepare         | Build device and workload products as needed. Allow an early preview with its limitations visible. Losing the derived cache can cost preparation time. It cannot erase an authored material or image.                                                                      |
| Reimport        | Compare the previously imported values, new source and local edits. Update untouched values, preserve explicit overrides and surface incompatible changes for repair. Report added, removed and unmatched members before destructive replacement.                          |

**Review the whole source group.** Keep interdependent members in one action.
Independent sources selected in one batch can succeed or fail separately.
At [acceptance](#publishing-an-edit) recheck source bytes, settings,
intended writes and the inputs used to reach the decision. A material
chosen from the project still matters to the merge baseline even when
a local override hides it. If that material changed, renew the review.
An unrelated chair move must survive acceptance.

For two brick materials using one image, keep the image reusable
even if one brick needs different tiling. Identical bytes can share storage.
Two images with independent reimport histories must remain independently
editable. An import can also bind to an existing project asset by explicit
choice. Reimport of the building cannot take ownership of that asset.

Preserve named slots, UV sets, vertex colors, pivots, instances, skin and
morph relationships, cameras, lights, collision helpers and animation clips
where supported. Report what was baked, approximated, skipped or left for
repair per member. A transparent plane might be glass, grass or a label.
Use explicit source semantics or a mapping chosen by the author before
converting it to a [decal](#decals). Show unavailable required content
before publishing a supposedly complete result.

**Check.** Import a model with a shared embedded mask and an external
normal map. Override a material, move the original folder, clear the DDC
and reopen. Then reconnect the source and reimport with reordered slots
and a missing image. Inspect the proposed changes, cancel and retry. Both
the last good version and the author's work must remain recoverable.

**Large imports.** Estimate peak storage for staged members, prior versions,
scratch, pending uploads and Undo before accepting a replacement. Stream
preparation in bounded batches. Make progress and cancellation available
through staging. Once commit begins, report the transaction outcome and
use Undo for a committed change. Keep payloads needed by retained history
recoverable independently of disposable caches. If the operation cannot
fit safely, report the limiting resource and leave the project intact.

##### Source retention and refresh

The native asset is the editable project content. Source files are optional
for opening, editing, rendering and rebuilding saved assets, including
rebuilding geometry products and BVHs after clearing the cache. Import
stores the native definitions and payloads those operations require. A
native texture may use the original encoded image as its payload.

Remember the upstream location, input fingerprints, import recipe, member
mapping and merge baseline. By default, leave original files in place and
store no extra copy of the interchange document or its dependencies. The
author decides which originals to keep. Never move or delete an external
original as a side effect of importing, saving or cleaning a project.
Preserve previously saved source archives.

**Reimport** reads the current source and its dependencies into a proposal.
If the original is unavailable, offer **Reimport from File…**. Choosing a
replacement goes through the same review. Keep the current asset and its
locator unchanged until acceptance. Publish the new locator, recipe and
merge baseline with the accepted group on save. Cancellation, failed reads
and failed saves leave the last saved version intact. A retained archive
is never an automatic substitute for a missing upstream file.

##### Reconciliation and repair

Compare typed incoming values with the last accepted source values and
the current working definitions. A saved local edit is still a local edit.
Merge independent material parameters, binding fields and slot assignments.
Validate coupled changes such as a new image and its required UV chart
together. Preserve local names, paths, texture settings, collision and weld
choices. Require confirmation when correspondence is ambiguous, including
a reordered primitive that previously matched by ordinal.

| Evidence                                         | Decision                                                                                                  |
|--------------------------------------------------|-----------------------------------------------------------------------------------------------------------|
| Only the source changed                          | Update the untouched field.                                                                               |
| Local edit or explicit pin with unchanged source | Keep the local value, including an explicit clear or a pin equal to the old source.                       |
| Changes converge                                 | Keep the common value and any explicit override intent.                                                   |
| Changes conflict                                 | Show previous, local and incoming values. Require **Keep local** or **Use source**.                       |
| Unknown previous value or omitted input          | Require a decision before overwriting or filling the field. A missing image cannot clear a saved binding. |

Advance the baseline to each accepted incoming value even when an override
wins. Leave unavailable values unresolved. Reset restores the accepted
source value and removes the pin. Undo restores values, mappings and
override intent together. Keep removed assets available to existing users.
Review a changed hierarchy as one decision. Preserve keeps the current
entities. Replace gives the incoming entities fresh identities and leaves
old overrides dormant.

See [review and repair](DEVELOPMENT.md#inspect-a-model-or-image-import)
and [independent import fixtures](DEVELOPMENT.md#independent-import-fixtures).

##### Conversion contract

Translate supported source materials into editable [native materials](#tajsmaterials)
and [texture bindings](#texture-and-material-ownership).

- Record the source member, material slot, dependency and interpretation for
  each binding. Keep encoded dependencies available for reimport alongside any
  adapter-generated bake. Retain source identity through storage and product changes.
- Resolve each binding's role, transfer, channel, factor, UV set, transform
  and sampler from the file or a declared adapter rule. Decode RGB before
  multiplying by linear factors. Treat alpha and numeric channels as data once
  the source encoding has been resolved. The same bytes may feed multiple uses.
- Apply source factors and conversions in their specified order. A bake or
  repack must preserve each input's meaning, mapping and dependencies. Keep
  distinct mappings independent where expressible. Declare resampling, bake
  precision and scope, and report a mapping that cannot be represented.
- Use declared source coverage separately from transmission and other optical
  properties. Identify the adapter rule when a format is ambiguous. Report
  missing, generated, baked, approximated and unsupported inputs by source member.
- Keep reimport conflicts and authored overrides visible. Publish the result
  against the revision that requested it. Where an adapter supports missing
  image recovery, report the omitted binding and its repair route. Treat corrupt
  images, invalid values and ambiguous dependencies as distinct outcomes.

##### Source mapping

The table describes current adapter paths. An approximation can preserve selected values while changing how the material behaves in the source renderer.

| Source                                        | Color, data and roughness                                                                                                                                                                                                                                                                                                                                                                    | Coverage and optical inputs                                                                                                                                                                                                                                                                                                   |
|-----------------------------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| [glTF and GLB](../engine/assets/gltf.cpp)     | Base color and emission use sRGB RGB and linear factors. Roughness is G and metallic is B, both linear and multiplied by their factors. Occlusion is R with separate strength. Normal RGB is linear with separate XY scale.                                                                                                                                                                  | `OPAQUE`, `MASK` with cutoff and `BLEND` determine coverage. Base alpha combines the linear factor, texture alpha and vertex alpha where used. Preserve `doubleSided`. Transmission, thickness and attenuation are separate.                                                                                                  |
| [Blender](../tools/import/blender_shading.py) | At the saved frame, supported Principled inputs become native color, roughness, metallic, emission and normal bindings. The bridge packs roughness into G and metallic into B. It directly passes through compatible images and evaluates or bakes other supported inputs.                                                                                                                   | Supported Alpha inputs become base alpha. Linked or fractional Principled alpha selects native blend. The bridge maps backface culling, selected transparent mixes and selected optical inputs. It does not generally reproduce the source node tree or coverage method.                                                      |
| [FBX](../engine/assets/fbx.cpp)               | Interpret the shader family and map roles supplied by ufbx. PBR roughness and metalness maps ordinarily take R, with G/B for a recognized glTF-family shader. Glossiness is inverted when used for roughness. Legacy Lambert/Phong uses a native shading approximation, with specular exponent `n` mapped to roughness `sqrt(2/(n+2))`.                                                      | Explicit opacity can be packed with base color. Shared image alpha or separate opacity luminance participates according to the adapter rule. Legacy transparency is inverted to opacity. Physical transmission is mapped separately for supported PBR inputs. Transmission depth has no unambiguous native thickness mapping. |
| [OBJ and MTL](../engine/assets/obj.cpp)       | `Kd`, `Ks`, `Ke` and their color maps supply base, specular and emission. `Pr` and `Pm` supply explicit roughness and metallic. `map_Pr` takes precedence over `map_Ns`. `Ns` and `map_Ns` use the Phong approximation above, with the sampled `map_Ns` scaling the exponent. Scalar maps use the selected linear channel or the adapter's weighted RGB default and supported gain and bias. | `d` is opacity and `Tr` is its complement. `map_d` combines with any diffuse alpha using a common mapping. The adapter uses blending for dissolve. `Ni` supplies IOR. Legacy `illum` reflection and refraction and `Tf` filtering lack equivalent transport in this adapter.                                                  |
| [PBRT v4](../engine/assets/pbrt.cpp)          | Convert supported diffuse, conductor, dielectric, coated, diffuse-transmission and hair inputs to native parameters. Image maps take linear or sRGB encoding. The adapter defaults PNG to sRGB and other formats to linear. It supports a subset of UV texture expressions.                                                                                                                  | Shape `alpha` becomes native opacity or packed base alpha using native coverage behavior. The shape owns coverage even when several shapes share one named BSDF. Dielectric interfaces and supported media map separately.                                                                                                    |
| Standalone images and PBRT `plymesh`          | A standalone image supplies pixels. The selected asset interpretation and material binding supply the role. PLY in this import path supplies geometry attributes.                                                                                                                                                                                                                            | The enclosing PBRT shape supplies material and alpha for `plymesh`.                                                                                                                                                                                                                                                           |

Core channel semantics follow the [glTF 2.0 material specification](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#materials).
The current [glTF extension dispatch](../engine/assets/gltf.cpp) applies factors
through the following [native bindings](../engine/renderer/materials/material-layers.slang).

| Extension input             | Native texture interpretation                                                                                                                                           |
|-----------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Specular, coat and sheen    | Specular strength A and sRGB color RGB. Coat weight R, roughness G and linear normal RGB with its own scale. Sheen color sRGB RGB and roughness A.                      |
| Transmission and volume     | Specular transmission R and thickness G. Diffuse transmission strength A and sRGB color RGB. Attenuation properties, IOR and dispersion are scalar or color parameters. |
| Iridescence and anisotropy  | Film weight R and normalized thickness G mapped between the supplied bounds in nm. Decode anisotropy direction from RG into `[-1, 1]` and read strength from B.         |
| Retroreflection and scatter | Retroreflection R, scatter strength A and sRGB multiscatter color RGB.                                                                                                  |
| Legacy specular-glossiness  | sRGB specular RGB with linear glossiness A. Apply the glossiness factor before taking the complement for roughness.                                                     |

Unlit and emissive strength also have native translations. A required unknown
extension fails import. An optional unknown `KHR_materials_*` extension warns
and uses the supported inputs. [Materials](#tajsmaterials) defines evaluation.

For PBRT isotropic input `r`, native perceptual roughness is `r^(1/4)` with
`remaproughness` enabled and `sqrt(r)` with it disabled. This matches the GGX
width because native roughness is squared. The adapter reduces U and V to
their geometric mean before conversion, losing anisotropy. Coated materials
use native clearcoat and spectral values generally reduce to native RGB.
Measured, mixed and subsurface BSDFs are unsupported. PBRT material
`displacement` becomes metric bump. Shape displacement needs baked geometry.
See the [PBRT v4 input format](https://pbrt.org/fileformat-v4#materials) and
[microfacet implementation](https://pbr-book.org/4ed/Reflection_Models/Roughness_Using_Microfacet_Theory).

##### Coordinates and normal direction

Conversion preserves the source sample location and shading direction in the
native basis. Track winding, UV origin, chart and transform, tangent sign and
signed normal components. The native bitangent is `B = tangent.w × cross(N, T)`.
With identity mapping and normal scale one, the decoded local `(x, y, z)`
points along `normalize(xT + yB + zN)`. If the basis changes, convert the
frame, the vector or both as the source requires to preserve this direction.

| Source       | Current coordinates and normal conversion                                                                                                                                                                                                                                                                    | Boundary to check                                                                                                                                                                                                                                          |
|--------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| glTF and GLB | UVs already use an upper-left origin. `KHR_texture_transform` supplies scale, rotation, offset and an optional UV-set override. Authored tangent XYZ is reflected with the basis and W changes sign. Missing tangent frames are generated with MikkTSpace, using the base normal map's UV set where present. | Preserve sampler addressing and filtering, texture lookup and world-space tilt on UV0 and UV1. Check authored and generated tangents, separate coat charts, negative scale and differing address modes.                                                    |
| Blender      | The stream flips V and supplies evaluated corner normals and up to two UV charts. The shared decoder generates tangents. Reflect tangent Y once for direct maps and tangent-space bakes.                                                                                                                     | The Normal Map node specifies the frame. The image vector specifies lookup coordinates. Check both against [Cycles and analytic directions](../tools/validation/blender_normals.py). Projected textures and shared bakes need their own checks.            |
| FBX          | Apply supported named UV sets and two-dimensional affine maps before V inversion. Generate tangents from the selected native UV chart and invert green on authored normal maps. Height fallback uses texture-space finite differences.                                                                       | At most two distinct mappings per material. A missing named UV can use the only available set. Ambiguous mappings can omit the affected bindings. The adapter rejects base and coat normal maps on different native charts and unsupported 3D projections. |
| OBJ and MTL  | Apply supported map offset and scale before V inversion, with clamp or repeat addressing. Generate tangents and invert green for `norm`. `bump` and its aliases become a normal map using finite differences.                                                                                                | At most two distinct transforms per material. Packed maps need a common transform and addressing. A material that declares both `norm` and `bump` is rejected. Verify emitted normal direction for mirrored charts and texture scales.                     |
| PBRT v4      | Convert V and keep supported UV scale and offset in the binding. The adapter derives tangents from mesh UVs and binds `normalmap` directly as linear data.                                                                                                                                                   | PBRT evaluates `normalmap` in a frame built from its source U tangent and shading normal. The native mesh frame derives its sign from the converted UV chart. Validate both a regular and a mirrored chart before claiming green-axis equivalence.         |

For glTF, apply scale, rotation and offset in that order before addressing.
For PBRT source mapping `v' = sv × v + dv`, the corresponding native lookup
on `v_native = 1 - v` is `sv × v_native + 1 - sv - dv`. Verify lookup and
shading direction independently.
[KHR_texture_transform](https://raw.githubusercontent.com/KhronosGroup/glTF/main/extensions/2.0/Khronos/KHR_texture_transform/README.md) ·
[Blender Normal Map node](https://docs.blender.org/manual/en/5.2/render/shader_nodes/displacement/normal_map.html) ·
[PBRT source normal-frame evaluation](https://github.com/mmp/pbrt-v4/blob/master/src/pbrt/materials.h)

For a Blender tangent map, reversing V reverses the bitangent relative to
the converted source frame. To preserve the direction, express the same
normal as `(x, −y, z)` in that frame. In linear RGBA8 the native green code
is `255 − G`. Preserve R, signed Z and alpha. Leave external source files
unchanged. A mirrored chart already determines the original frame sign.
Applying another correction for that mirror would reverse the tilt again.

A Blender image transform can move a lookup while leaving the Normal Map
frame fixed. Native transformed normal bindings can also rotate the frame.
When the two operations differ, evaluate the source normal and re-express
it in the bake chart. Likewise, halfway between a flat surface and a unit
direction `(0,0.6,0.8)`, a Cycles strength of 0.5 produces a direction
parallel to `(0,0.3,0.9)`. Native XY scale 0.5 gives `(0,0.3,0.8)`.
Bake the former with unit native scale. Report the scope of any bake and
any omission. These conversions apply specifically to the Blender bridge.

##### Inexact and unsupported conversion

- A Blender bake applies to the recorded frame, geometry or reference plane,
  coordinate domain, resolution and image encoding. Ray-dependent closures
  may select a branch. Procedural, animated and per-instance parity remain open.
- PBRT procedural expressions, filter or anisotropy requests and shape coverage
  can reduce to native sampling and coverage. Shape alpha is independent of
  base image alpha. Independent U and V roughness, spectral transport and exact
  coated transport require separate representation decisions.
- FBX layered or procedural outputs, maps from unrecognized shader inputs and
  exporter-specific normal conventions require explicit translation, a bake or
  a reported unsupported result. Legacy MTL and FBX use shading approximations.
- Converting between cutout, fractional coverage, decals and transmission
  requires source semantics or an author choice. Resolve mixed normal encodings,
  unsupported UV sets, incompatible mappings and ambiguous dependencies before
  publishing a claim of source equivalence.

#### Incremental asset processing

Keep three identities separate throughout a build.

| Identity    | Example                                                                                                                                       |
|-------------|-----------------------------------------------------------------------------------------------------------------------------------------------|
| Request     | A Material Editor wants a preview of its current working version. A separate import can request the same image.                               |
| Product key | The image contents, selected channels, interpretation, filtering, builder version and relevant target requirements determine reusable output. |
| Publication | A particular asset, preview or device binding can accept that result for a specific lifetime and input version.                               |

Build a dependency graph of the products required for the operation.
Capture immutable inputs or check that every read still belongs to the
intended source version. Record dependencies discovered during decoding,
including external files, and finalize the key against the inputs actually
used. Reject unsupported cycles before workers block on one another.
Rebuild only products whose effective inputs changed. Moving an unchanged
asset can preserve a cook while changing a sampler can invalidate one.

Coalesce matching work while tracking each reader separately. Budget
intermediate buffers, copies returned to readers and queued completions.
Publish validated immutable products into the cache independently of
whether an old request can still deliver them. Before delivery, recheck
the destination, input versions and current intent.

Validate cached format, key, lengths and content before use. Isolate a
corrupt entry and rebuild from valid source where possible. Publish a
complete entry atomically. A cache write failure can leave a usable memory
product and a diagnostic. A failed project save cannot advance the saved
baseline. Missing source data needs repair when a required build cannot
be reproduced.

**Check.** Share a cook across two requests, cancel one, change the input
and complete the older build last. Compare cold, warm, corrupt and full
caches. Check the surviving reader, actual product, retained bytes, dirty
state and behavior after reopening.

#### Publishing an edit

**Accept an authored change atomically.** Validate affected assets,
references and overrides together. An edit or [import group](#native-import-and-reimport)
applies as one undoable action or leaves the previous graph intact.
Acceptance, saving and runtime preparation can finish at different times.
If import saves its assets automatically, exclude placement and unrelated
working edits. Where a valid save would also commit prior edits to a
document, leave the group dirty for an explicit [save](#saving-and-undo).

**Publish runtime products progressively.** Each consumer defines which
inputs must agree, how fresh they must be and what to do while a replacement
is pending. For example, reimport a building with a taller roof and a new
facade. The author sees one edit. Its effects reach different readers.

| Reader             | What must agree                                                                                                                                                          |
|--------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Surface evaluation | Mesh sections, material assignments and attributes must match. A ready building can appear while independent buildings are still preparing.                              |
| Shadows            | The taller roof can cast a shadow across the street. Recheck affected light connections in the old and new regions of influence, including receivers on other buildings. |
| Indirect lighting  | The facade can change the light reaching nearby rooms. Invalidate affected cached lighting even where the receiving geometry stayed unchanged.                           |

Apply the [cross-system checks](#working-across-systems) to each replacement.
If an interactive view permits delayed lighting, report the stale
contribution until it catches up. A comparison requiring current lighting
must wait or report incomplete inputs. Unaffected parts of the city can
remain in use.

Undo can arrive halfway through preparation. Recheck the destination and
inputs before each publication. Stop accepting superseded results and keep
already published versions safe for their [remaining readers](#resources-and-caches).

#### Saving and undo

**One history per open project.** The [project authoring session](ARCHITECTURE.md#how-edits-become-durable)
records and restores whole actions. Each document holds its working state
and shows the transactions affecting it. Tabs, detached windows, Inspectors
and commands use the same session. Closing a view or saving, including the
first save, preserves history. Reopening starts a fresh project history.

A focused text field handles Undo within its draft first. Only the committed
edit enters project history. Before Save or Play takes its snapshot, resolve
the field against its original document. Commit a valid edit or make any
blocking validation error visible. Never silently lose the draft.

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

| Action                                                       | Project history                                                                                                                                   |
|--------------------------------------------------------------|---------------------------------------------------------------------------------------------------------------------------------------------------|
| Change a transform, property, hierarchy or project setting   | One transaction per committed action. A continuous slider or gizmo drag commits once. Cancel restores the starting value.                         |
| Set, replace or clear the startup Scene                      | Record the choice as an undoable project setting. If deleting a Scene also changes the startup choice, keep both changes in the same transaction. |
| Rename or move Scenes and project content folders            | Restore names, paths and affected references together. Preserve asset identities and earlier history.                                             |
| Create, delete, rename or move assets, import or reimport    | Undo the complete action with its reference changes. If one action creates a material and assigns it to a mesh, undo both changes together.       |
| Select an object, navigate a viewport or open or close a tab | Changes only the editing context.                                                                                                                 |
| Change editor preferences                                    | Keep user preferences separate from project history.                                                                                              |
| Save                                                         | Advance the saved baseline and preserve Undo and Redo. Undoing a saved edit changes the working state and can make the document dirty again.      |
| Simulate or Play                                             | Runtime changes stay in their own session and leave project history intact.                                                                       |

**Save** publishes the target and required new dependencies. Show what will
be saved together. For a dependency already on disk, keep its saved revision
unless the author includes its edits. If the target needs an unsaved change,
offer a joint save or explain what must be saved first. **Save All** publishes
the dirty set together.

For example, change a shared lamp material and move a chair in a room. Saving
just the room preserves the chair's new position. On reopening, the lamp
uses the last saved material. If the room instead uses a brand new material,
include it in the save so the reference resolves.

A save transaction includes everything required for a valid durable state.
Deleting the startup Scene requires saving its replacement selection or
clearing that selection in the same commit. Independent edits can stay
unsaved even when they share an Undo action. If separating them would break
an invariant, explain the required group before saving. Commit against the
expected saved versions. A late save cannot overwrite a newer commit or
clear edits made after its snapshot. Recheck the working state against the
baseline that actually reached storage.

**Check queued saves.** Change a lamp override in the room from white to
red and save the room. Before that save completes, undo to white, request
Save All, then move a chair. The room can look clean when Save All is
requested. Once red commits, saving the frozen white revision requires
another write. Verify the chair move stays dirty. The saved room must
contain the white lamp and the old chair position. Reject a save whose
expected predecessor failed and a receipt from a prior opening of the project.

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

#### Engine Content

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

### Scenes and Worlds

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

#### Editing linked instances

Keep the source link when customizing a placement. Show which values and
members are inherited, overridden, added locally or suppressed. Make each
local change reversible without discarding unrelated edits.

| Author's intent                                                | Where the change belongs                                                                                         |
|----------------------------------------------------------------|------------------------------------------------------------------------------------------------------------------|
| Change a property, assign a target or hide an inherited member | Store the override on this placement. Hiding leaves the member addressable.                                      |
| Attach a local child or add a component to an inherited member | The containing Scene owns the addition and its attachment to that member.                                        |
| Disable or remove an inherited component here                  | Keep a local override. Reverting restores the component from the current source.                                 |
| Reparent, delete or replace an inherited entity                | Use **Edit Source in Context** to change the shared hierarchy, or **Detach** to restructure just this placement. |

If a source member disappears, preserve affected overrides, bindings and
local attachments for repair. Reapply them only to the same returning
identity or through explicit remapping. Detach keeps the placement identity,
gives inherited children local identities and remaps affected references
in the same transaction. Shared mesh and material assets can stay linked.

Check incoming references from containing Scenes as well as local links.
Preserve links into other placements. If a required remap cannot be verified
or its owner cannot participate, explain the conflict before Detach and
leave the connected documents unchanged.

The [current editor](ARCHITECTURE.md#identity-and-placement) supports local
children, component suppression and restoration, and bindings between
placements. **Repair missing edits** lets the author remap or discard a
dormant edit. When Detach rewrites paths in containing Scenes, the editor
keeps those changes together through Undo, Redo and Save.

#### World membership

Support a continuous editable world that can stay alive beyond the player's
surroundings. A train can keep its timetable while nobody nearby needs its
mesh. Answer six questions independently for each entity.

| Question                        | Scope and effect                                                                                                                                                                             |
|---------------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Does it exist?                  | An entity can retain its logical identity while its cell is unloaded. Destruction ends that identity in the World.                                                                           |
| Is it active?                   | Evaluate saved Data Layer choices per World. Inactive members and their descendants leave geometry, lighting, collision and navigation products. Preserve authored hierarchy and references. |
| What advances?                  | Each system declares when it simulates, suspends or delegates ongoing work to a World system.                                                                                                |
| Which representation is needed? | A camera, a shadow query and a physics step can require different products for the same object.                                                                                              |
| What is resident?               | Check the actual backing available to each reader. Missing regional data can leave a query incomplete.                                                                                       |
| Is it visible?                  | Runtime visibility is an authored rendering choice. Viewport hiding affects only that view. An invisible object can still have collision.                                                    |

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

#### World partition and level streaming

**World partition** organizes spatial membership so a continuous World can
be edited and used in parts. **Level streaming** is the author-facing
operation of bringing a named area or placed Scene into use and releasing
it again. Use the same World membership rules for both. One building may
span cells, and a cell may contain parts of several linked Scenes. A small
Scene can remain fully active without a partition grid.

| Author's choice          | Meaning                                                                                                                                            |
|--------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------|
| Place a Scene            | Give this use an identity, transform and overrides. Its source can appear elsewhere too.                                                           |
| Keep a service available | Give a World system or an explicitly persistent member a lifetime independent of nearby cells.                                                     |
| Stream an area           | Use a region, trigger or explicit request to ask for a stated set of services. Preload can prepare assets before activation.                       |
| Change a Data Layer      | Change which members participate, even where payloads are already available.                                                                       |
| Pin a region for editing | Keep the requested editing data available while working. Release the pin without discarding unsaved changes or evicting data another reader needs. |

**Direction.** Let the author see bounds, participating layers, streaming
sources, pinned areas, missing services and cost on a World overview.
Select an area, inspect its contents and preview loading from a player or
camera route. Explain why a distant region remains active. A teleport can
request readiness at its destination before moving the player.

Use evaluated bounds for members spanning a boundary. Make them discoverable
from each relevant region and evaluate the same live member once. Moving a
vehicle between cells preserves its identity and contacts. Release the old
region's claim after handing off the member. Cell size, index structure,
predictive distances and regional proxy construction remain open.

**One writer through a handoff.** When a Door suspends, transfer its latest
logical state to the World before releasing the live instance. A supported
remote unlock updates that state. Activation must acquire the current
version and authority before exposing the new instance. Retry or reject an
activation that raced the unlock. A late unload cannot write the old lock
state over it. Destroying the Door ends both claims.

#### Streaming

Share I/O scheduling, memory accounting, publication and retirement. Each
domain decides what to request, when it is usable and what a reader can do
while it waits. Expose demand, budget, progress and fallback separately for
each domain so a single “loaded” flag never has to describe all of them.

| Domain             | Unit of demand                                             | What readiness means                                                                                                                            |
|--------------------|------------------------------------------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------|
| World streaming    | A region or cell and the systems that need it              | The requested entities or services are available for the specified operation. A visual terrain proxy alone cannot supply collision or gameplay. |
| Asset streaming    | A named asset revision and the payloads needed by a reader | Its requested data and necessary dependencies can be used. The asset can have further optional detail to stream.                                |
| Geometry streaming | Hierarchy pages and coverage for a particular reader       | A valid representation covers the required surface. Report the detail actually supplied.                                                        |
| Texture streaming  | Levels or tiles of a particular cooked texture product     | The binding can sample the published levels with the declared interpretation. Report missing detail or unmet coverage requirements.             |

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

##### Asset streaming

Opening a catalog needs metadata. A thumbnail can request a small image.
A Mesh Editor can request editable topology. A distant building can request
only its cooked hierarchy and coarse appearance. Each request identifies
the consumer, version, required data, priority and lifetime. Follow the
dependencies of that operation. A link to an asset grants no blanket
permission to load its entire reference graph.

Merge compatible reads and preparation work. Let each requester release
its interest independently. Reprioritize near-term collision and visible
work when a route changes. Bound speculative reads, decompression, staging
and publication per update. A missing pack, corrupt payload, canceled
request and budget denial need distinct diagnostics and retry behavior.
A new edit can supersede an in-flight request without breaking a reader
of the previous version.

[Texture streaming](#texture-streaming) and [geometry streaming](#geometry-execution)
handle detail inside available assets. A virtual shadow map instead creates
light-space data from the World. All three can share admission, upload
facilities where applicable, feedback handling and lifetime tracking.
Each owns its address space, validity and response to missing data.

### TajsECS

TajsECS stores live entities, components and relationships for one World.
The World defines participation and orders changes. Components declare
their state and legal operations. Systems request access for a named stage
of evaluation. These rules apply to sparse sets, archetypes and mixed
storage. Choose layouts by measuring the actual queries and moves.

#### Queries and borrowing

- A query declares required, optional and excluded components, relationship
  scope and a participation filter. Ordinary simulation queries consider
  active members. Inspection can explicitly include dormant records where
  available. Distinguish an inactive member from a missing region.
- Fix membership for the query. A value predicate uses its declared input
  stage. If earlier writes in an ordered pass should affect later tests,
  declare that order. Never let a storage move silently change the answer.
- A **borrow** grants temporary access to a component or range. Concurrent
  reads can share it. A write requires exclusive access to that data.
  Include relationship indexes, global resources and change records when
  deciding whether two jobs can overlap. End the borrow before the query
  or stage releases its storage.
- A delayed operation takes owned data or a handle to revalidate. Check
  World lifetime, entity generation and required component presence again.
  A removed and re-added component may need its own lifetime check.
- Query order is unspecified unless requested. A system needing stable
  results defines keys and tie rules. Partition independent writes, merge
  contributions by a declared reduction or order conflicting systems
  explicitly. Completion order cannot choose the winning writer.

#### Structural changes and notification

Adding or removing an entity or component, reparenting, and changing
participation can invalidate membership. Record these requests while a
pass is iterating. Each request carries its target lifetime, preconditions
and logical order. Creating and referring to a new entity in the same
batch requires a batch-local identity until the World assigns a live one.

At a declared structural boundary, end conflicting borrows, validate
targets, ownership, hierarchy and references, and resolve intents in
declared system and input order. Reject unresolved conflicts. A reparent
must state whether local or World placement is preserved. Reject cycles
and an impossible transform before publication. Update descendants,
indexes, activation and old and new spatial influence coherently.

An accepted group becomes visible to subsequent stages together. A failed
command after earlier mutations must never expose an accidental prefix
as the completed group. Stage or prevalidate the changes, restore a valid
boundary on failure or fault and isolate the affected World until rebuilt.
Runtime mutation does not create an authoring Undo action.

Report additions, changed values, removals and exits from query membership
against a known baseline. Preserve enough old identity and influence to
remove a caster after its storage disappears. A query returning only
surviving changed components cannot establish that nothing left. Notify
observers after commit. Queue new structural requests from observers for a
later boundary. Bound retained change history and signal gaps explicitly.

#### World publications and slow readers

For each update identify the starting state, ordered inputs and time,
the stages that acquire and release access, the structural boundaries
and the observation offered to readers. Independent systems may run
together. A system requiring the new pose must depend on its producer.
For example, after resolving a moving platform's pose, evaluate the child
lamp and bounds before publishing them to lighting.

A publication identifies the World lifetime, publication sequence, tick
or preview time, interpolation, relevant versions and coverage. Extract
an immutable observation for each reader. Share compatible unchanged
ranges or copy the needed subset. Private construction can be mutable.
A reader cannot observe subsequent writes through a retained pointer.
The camera's visible subset cannot define the population for every reader.

| Reader                        | Delivery under pressure                                                                                                                                                              |
|-------------------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Live viewport                 | Prefer the newest compatible publication when ready to consume. Coalesce pending redraws and report skipped updates, observation age and the reason for delay.                       |
| Simulation and ordered events | Preserve required input edges, structural order and explicitly scheduled steps. Bound catch-up and report any permitted time loss. Dropping a render update cannot discard an event. |
| Frozen comparison             | Protect the selected publication and required products for the agreed lifetime. Budget retention and fail explicitly if it cannot be maintained.                                     |
| Ordered capture or reference  | Preserve requested observations and sample sequence. Pace the producer, wait at an explicit boundary or report an incomplete run.                                                    |

Bound each live view's outstanding work and tolerated lag. Measure lag
against requested time, relevant changes and newer eligible observations.
An unchanged, paused World can remain current indefinitely. When lag
exceeds the declared limit, identify the last image as stale or suspend
the view until it can acquire a usable publication. Redrawing old data
cannot clear a backlog. A hidden view releases unnecessary holds. Keep
a frozen view distinguishable from a stalled live view.

Apply deltas only to their declared baseline. When a view skips beyond the
journal, extract a fresh compatible state and reset dependent history.
For motion, use the predecessor that supplied the retained history, even
when several simulation ticks have intervened. Another view can continue
from a different predecessor.

**Check.** Delete a building while a system enumerates its lights. Reverse
worker completion order and reuse an entity slot. The running query sees
its initial membership. The next committed observation excludes the old
lights and explains the invalidation. Stall one viewport past the history
limit while a second advances. Check recovery, event delivery and bounded
retention. Repeat with a rejected reparent halfway through a group.

### Runtime

An author can open an empty Scene and press Play. The engine can run that
World without creating a player, controller or HUD. The author can add those
pieces individually or start from an example.

| Owner          | Decisions                                                                                                                                                                                                         |
|----------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Engine runtime | Create and stop sessions and Worlds, manage lifetimes, route input, advance simulation, execute behaviors and publish evaluated state. Supply reusable services such as physics, animation, UI and serialization. |
| Host           | Choose the activity and starting inputs, provide windows and views where needed, route focus and expose session controls. The editor also supplies inspection and observer tools.                                 |
| Project        | Define gameplay, input actions and bindings, spawning, controllers, gameplay cameras, menus, HUDs, progression and save or checkpoint rules.                                                                      |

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

#### Sessions and Worlds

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

#### Component and system lifecycle

These guarantees apply to components and systems with live work. A component
that only holds data needs no callbacks.

| Transition         | Guarantee                                                                                                               |
|--------------------|-------------------------------------------------------------------------------------------------------------------------|
| Create             | Assign the owner and live identity. Establish initial values before exposing the instance to other work.                |
| Initialize         | Bind dependencies and prepare local state. Report failure or pending requirements before activation.                    |
| Activate           | Begin participation once required inputs are usable and the mode permits it.                                            |
| Run                | Process events or updates against declared inputs. Publish changes through the owning World.                            |
| Suspend and resume | Pause participation while retaining the instance. Revalidate dependencies before resuming.                              |
| Deactivate         | End active or suspended participation. Release subscriptions and active demand. A retained instance may activate again. |
| Destroy            | End the lifetime, invalidate handles and reject late results. Release remaining state after its final readers finish.   |

Stop accepting new work before teardown. Deactivate consumers while the
services they need for cleanup are still available. Clean up partially
initialized instances even if they never activated. A delayed result from
the previous session cannot target a replacement at the same tick. When a
restore replaces a World, give the replacement a new lifetime.

Declare which inputs an update reads, who can write each result and when
other systems can observe it. The exact schedule for input, gameplay,
physics, animation and publication remains open, including update rates,
ordering of independent work and assignment to threads.

#### Repeatable simulation checks

Distinguish a prescribed query from a simulation that generates its next
query. A new collider can move a body, which changes later contacts, the
attached camera, the listener and subsequent input targets. Check the first
changed contact from a known starting pose. Then advance the actual result
and check event order, constraints and the intended task. Replaying the
old poses would hide the effect. Compare independent Worlds at their own
steps even when they share assets.

For a test or Experiment, record the starting state, build, ordered inputs,
time steps, seeds and observations that matter. Compare repeated runs under
the stated conditions and tolerances. Identify any omitted state. Matching
camera motion alone says little about contacts or cloth. These checks do
not require a gameplay save system or general determinism across builds
and devices.

## Simulation and environment

Each system declares what it reads from the World and when its own
results become usable. A moving tree can affect a footpath, the light
on a wall and the sound reaching a listener. Each reader needs the
[appropriate region and time](#world-evaluation) for its own decision.

### Terrain

Create terrain as an ordinary Scene object. Start with a flat surface or
import elevation samples with explicit horizontal spacing, vertical range,
origin and orientation. Place adjoining regions, sculpt across the join,
paint a material and cut a hole for a tunnel. Save the surface for reuse
or keep it local to the Scene.

**Direction.** Begin with heightfields, painted layers and holes. Use
ordinary mesh placements for overhangs, tunnel interiors and bridges.
Keep a hole distinct from a low elevation or a transparent material.
More general volumetric terrain remains open.

**Shared surfaces.** Show the edit target before a brush stroke or property
change. Sculpting a shared terrain locally preserves the other placements.
Editing the terrain asset updates every linked use. Apply the same distinction
to material and scatter edits. Keep any local copy and its reassignment in
the same undoable action.

#### Sculpting and painting

- Hit the evaluated surface under the brush. Preview footprint, radius,
  falloff and strength in the chosen space. Support raising, lowering,
  flattening, smoothing, painting, cutting and filling holes. Show the
  sampled elevation, affected layers and editable boundary.
- A stroke crossing a seam edits both sides coherently. Include neighboring
  samples needed by smoothing, normals and filtering. Request unavailable
  neighbors or show an explicit limit before committing. Cancel restores
  the starting surface. Undo restores the whole stroke across regions.
- Bind ordinary [materials](#shared-material-contract) to named layers.
  Define weight normalization, a base when all weights vanish, mapping
  scale and the order of overlays. Keep paint weights as editable data.
  Inspect individual weights and the resulting surface on the same patch.
- An anchored prop keeps a placement, surface reference and offset.
  Re-evaluate from authored values so repeated updates cannot accumulate
  drift. If a hole removes support, show the broken anchor and let the
  author reposition, detach or remove it.

#### Surface consumers

Terrain owns the authored samples, holes, layers, spatial mapping and
changed area. TajsGeometry supplies renderable surface detail, bounds and
correspondence. Terrain can provide specialized products under that same
contract. Collision, navigation and scatter request surface data at their
own accuracy. A camera LOD switch cannot reshape a physics contact.
Every current representation must agree on holes within its declared
accuracy. Show any loss of correspondence between a brush hit and the
authored surface before applying the stroke.

Keep shared edges closed across different detail levels. A distant proxy
must state whether it preserves openings. An edit identifies the old and
new affected regions, including neighbors, anchors, casters and indirect
lighting. Rebuild dependent products progressively and show which are
pending. A player needs [safe collision](#physics-and-collision) before
entering the changed area.

**Check.** Cut a path between two streamed regions while one is unloaded.
Inspect the seam up close and at distance, query a hole, undo during a
collision rebuild, save and reopen. Check both this placement and another
use of the same original surface.

### Foliage and scatter

**Scatter** distributes repeated placements over a surface or region. **Foliage** uses those facilities for vegetation, with growth variation,
wind, surface coverage and optional interaction. Rocks and debris can
use the same placement tools. **Grass** is the dense ground-cover case.

1. Choose one or more mesh variants and their material assignments. Set
   density, spacing, scale range, orientation, seed and eligible surfaces.
   Use slope, elevation, painted layers and exclusion masks to restrict
   placement. Preview the actual footprint and count.
2. Paint or erase regions, vary density, exclude a path and place individual
   specimens deliberately. Let the author select a tree, inspect its recipe
   and support, move it or make it independent. Preserve the distinction
   between editing this placement and every use of a recipe.
3. **Direction.** Keep generated results linked to the recipe by default.
   Store manual changes and removals against stable members or explicit
   spatial masks. Show unmatched overrides when regeneration changes the
   population. Offer an explicit bake to independent placements with a
   preview of the storage and editing cost.

A tree with an override or gameplay state needs durable correspondence.
A patch of grass can retain its seed, constraints and painted exclusions
without storing an entity for every blade. Promote an individual to a
stable placement before giving it persistent edits or a gameplay reference.
Batch indices, GPU draw order and the order in which cells loaded cannot
be durable identifiers.

#### Grass, wind and coverage

Allow dense cover to reduce blade count, switch representation or fade
with distance under a declared quality budget. Inspect density, projected
coverage and shadow loss. A transition should preserve the appearance of
the patch within that budget, including under motion. A visible clump,
an interactive bush and a collidable trunk can have different requirements.

Evaluate wind and bending at the agreed World time. Include displacement
in bounds and use the matching prior pose for motion. Declare any cheaper
pose used for shadows or rays. Preserve cutout holes, sidedness and material
variation through batching. Check a backlit leaf from both sides, then
turn the tree off camera while its moving shadow remains on the path.

**Check.** Move one pine, remove another and repaint density around them.
Regenerate adjoining patches in reverse order. Verify the edits, absence
of doubled borders and behavior where a new terrain hole removes support.

### Environment

The **Environment** sets the outdoor conditions for a World. Select it in
the containing Scene. Show the effective source, time, sky, celestial lights
and participating media together. A nested Scene can supply a candidate
without taking control. A material preview can have its own Environment.

#### Time of day and celestial lights

Set a time, scrub from dawn to dusk, adjust the rate or pause. Use the
World's evaluation time and the [preview controls](#editor-world). Scrubbing
a preview leaves the authored starting time intact. Allow a deliberate edit
to that starting value. Repeated evaluation at a fixed time with the same
inputs should give the same celestial directions.

The Environment owns the sun and moon. Expose direction or trajectory,
apparent size, color, strength and shadow participation. Show which values
are derived and which are overridden. An artist can place a separate
Directional Light and aim it freely. Changing the strongest light must
never reassign the sun or move the visible moon. Astronomical accuracy,
calendar controls and the details of lunar phases remain open.

#### Sky and incident illumination

Choose a procedural sky, an environment image, a solid background or no
background. Inspect each use of the sky separately.

| Result             | What to inspect                                                                                                |
|--------------------|----------------------------------------------------------------------------------------------------------------|
| Visible sky        | Camera background, horizon, orientation, discs and cloud appearance                                            |
| Direct light       | Direction, angular extent, intensity and visibility of each celestial emitter                                  |
| Incident sky       | Radiance from a direction, diffuse illumination, specular reflections and the distribution used to sample them |
| Medium along a ray | Loss of light and light added before reaching a surface or the distant sky                                     |

Hiding a background for export can preserve its illumination. Let the
author see which controls affect both. When a bright disc is present in
an environment image, explain whether the image supplies that energy,
a separate light replaces it or the author deliberately adds another
light. Include each contribution once, including in mirrors and secondary
rays. State how any artistic separation changes a physical comparison.

**Live editing.** Changing the sun angle or atmospheric density should
produce a responsive preview without a mandatory full bake. Reuse tables,
filtered sky images and sampling distributions only over their stated
validity. Refresh products according to their actual inputs. Show pending
updates and lag between the displayed sky and illumination. A matched
reference requires a compatible sky, transport and sampling distribution.
After a time jump, reject incompatible histories and late updates.

#### Atmosphere and aerial perspective

Atmosphere describes the medium around the World. Aerial perspective is
its effect along a viewing segment. State the altitude reference, distance
units, density profile, scattering, absorption and incident light model.
Distinguish a camera lookup toward the horizon from a finite segment
ending at a hillside. If the sky already includes a stretch of atmosphere,
identify where that integration starts before adding any foreground effect.

For a segment, the outgoing result toward the viewer is the radiance
generated along the segment plus its transmittance times the radiance
arriving at its far end. For adjacent near and far segments, attenuate the
far segment's contribution through the near one. Overlapping media require
a defined combined model. Applying two full-distance fog blends in arbitrary
draw order cannot establish a physical result. Use the
[homogeneous medium check](#scattering-and-media) for a known column.

#### Fog, haze and clouds

- **Haze** describes the appearance of distant contrast loss. Identify the
  medium producing it so an atmospheric effect cannot be counted again
  under a different control.
- **Fog** can fill a height range or a bounded local volume. Let the author
  place a bank in a valley, adjust density, height falloff, color or optical
  properties and inspect the transition from outside to inside. Specify
  whether a limit is a physical boundary or a quality cutoff. Expose
  transmittance and in-scattering separately.
- **Clouds** have coverage, altitude, thickness and motion. Distinguish a
  visible cloud layer, its effect on incident sky and its spatial shadow on
  the ground. Expose which interactions a technique actually computes.
  Wind and clock changes must reach the relevant products consistently.

For each provider declare support for camera segments, sky misses,
reflections, shadow connections and other paths. A camera-only approximation
must be identifiable in a reflected hillside or a ray through fog. Record
how scene shadows affect light scattered toward the camera. The choice of
analytic profiles, volumes, integration and temporal reuse remains open.
Weather systems that drive these conditions are a separate open question.

**Check.** At sunset observe a mirror, a diffuse card and a distant hill.
Add an independent Directional Light, move a cloud across the sun and fly
through fog. Freeze time and hide only the background. Inspect direct light,
reflected discs, sky illumination, extinction and cloud shadow. In an
unlit absorbing test volume compare a known distance with two half segments.

### Water

**Future direction.** Start with an editable body of water meeting a
shoreline. Give it a boundary, surface height, material and optional motion.
A calm pond is enough to check reflection, transmission, depth-dependent
attenuation and the transition through the surface. Identify which side of
the interface a ray occupies so fog in air and attenuation in water cover
the correct distances. Respect terrain edits along the shore.

Visible waves, a query for surface height, swimming and buoyancy can need
different accuracy. State which are available before gameplay relies on
them. Ocean simulation, river flow, fluid solvers and their authoring
tools remain open.

### Procedural generation and effects

A **recipe** describes how inputs produce content. Preserve its version,
parameters, dependencies, coordinate frame, seed where relevant and the
scope of regeneration. Show the source of a generated result. A preview
can be discarded. Accepting a bake gives the author editable content in
one transaction. Identify exactly which live links the bake will sever.

An **effect** in a Scene is an authored visual process with a placement
or source, a lifetime and often a time-varying population. A fountain can
spawn droplets, emit mist into a volume and trigger ripples. The emitter
controls spawning and lifetime. Geometry, materials and media supply the
visible results. A bloom filter belongs to image processing. A gameplay
status belongs to project behavior.

Expose start, pause, restart and bounds in preview. Declare whether an
effect follows its emitter or persists in World space, how it responds to
unload and which services it needs. Keep transient particles out of the
saved Scene. Declare how particles, cloth and other moving effects change
bounds and temporal correspondence. Show when preview uses approximate
collision or lacks a required input. Bound live counts, simulation work
and overdraw. Report dropped spawns or reduced detail.

### Physics and collision

Give an object a shape, body mode, mass properties and contact rules.
Inspect the effective shape, motion, constraints and contacts in Simulate.
A static wall, an animated platform and a falling crate have different
motion authorities. Declare who supplies each pose and when the evaluated
result reaches rendering and queries. A tool can select the visible surface
even when the collider is simpler.

**Collision.** An explicit collider takes precedence. Otherwise the placement
decides whether to use the mesh's collision policy. Project import defaults
initialize that policy. Retain the author's choice on reimport. A replacement
shape must match its inputs before publication. Show when a simulation still
uses an earlier shape or needs a restart. Queries requiring the current shape
must report when it is unavailable.

**Missing collision.** Request the swept region needed by motion, including
the next step. If safe coverage cannot be established, hold the affected
motion at a known safe state or suspend the dependent simulation and report
why. Admit a substitute only if it meets the collision requirement. A late
load must never turn missing ground into a confirmed empty space.

### Navigation

Request a route for an agent with stated clearance and movement rules.
Report complete, partial, blocked and unknown regions separately. Recheck
routes after a door closes or terrain changes. Reject stale builds. The
navigation representation and crowd behavior remain open.

### Animation and deformation

Inspect a skeleton, choose a clip, scrub time, preview blending and return
to the authored pose. Import the bind relationship, joint mapping, time
units, interpolation and supported morph channels. Report lost channels
and incompatible skeletons. Editing one placement's playback settings
preserves the shared clip.

Specify the order of animation, procedural controls, physics and skinning
for a pose. Apply root motion once through the chosen motion owner.
Publish the pose and its bounds to raster, rays, shadows, attachments and
any driven collision. On a seek, clip change or topology change, keep
motion history only where correspondence remains valid. Check a mirrored
animated cutout with a moving attachment in preview, Simulate and Play.

### Audio

Play a positioned sound and inspect its source, listener and gain. Route
preview and Play through independently controllable buses. Detaching an
observer leaves the gameplay listener in place by default. Allow an
explicit monitoring choice. Mixing, acoustics and authoring depth remain
open.

### Input, behavior and scripting

Map devices to named actions in the intended context. UI capture and
focused text editing consume their assigned input before viewport or
gameplay shortcuts. Give player and observer explicit bindings or device
assignments so both can operate while detached. Show conflicts and release
held actions when routing changes. A gameplay action should work with
recorded input as well as a physical device.

Bind queued commands to the action and target lifetime at input time.
Recheck permission at dispatch. For example, queue two clicks on Stop
and an Undo in a Simulate view before returning to Edit. The second Stop
cannot become Start or stop a replacement session. Undo unavailable in
that view cannot turn into a project edit when the mode changes.

**Scripting direction.** Readable, diffable text owns the program. A visual
editor may edit a supported subset of that same program. Preserve unsupported
text or decline the edit with a diagnostic. Keep editor-time execution explicit.
A useful example is a streetlamp with editable intensity and an on/off
event shared by the Inspector, text editor and Play.

For a future visual editor, change the lamp intensity visually, inspect
the text, add an unsupported expression and reopen it. Preserve that text
through any supported edit. Loading a project for inspection must leave
project scripts dormant until the author requests execution. The language,
extension mechanism, execution environment and visual coverage remain open.

## Interfaces and tools

A control can request an edit, operate a live World or set up a comparison.
Resolve the target before dispatch. The same [operation](#hosts-and-tools)
must have the same meaning when requested from another window or by a
headless tool.

### TajsUI

TajsUI is the engine's shared user interface framework. It powers editor
workspaces and runtime interfaces such as menus and heads-up displays (HUDs).
A game can use it without loading the editor. Each host supplies its own
content, commands, styling and interaction context.

| Responsibility                                                                               | Owner                                                                                                          |
|----------------------------------------------------------------------------------------------|----------------------------------------------------------------------------------------------------------------|
| Widgets, layout, text, styling, focus, hit testing, input routing, accessibility and drawing | TajsUI                                                                                                         |
| Native windows, device input and OS integration                                              | Platform                                                                                                       |
| GPU submission and resource lifetime for UI drawing                                          | Graphics                                                                                                       |
| Tabs, splits, drop previews and moving dockable content across windows                       | TajsUI supplies the interaction and layout mechanisms. The host chooses the contents and allowed destinations. |
| Organizing editors and panels, choosing an edit target and submitting a property edit        | Editor using TajsUI controls. The project authoring session records the transaction.                           |
| Opening a pause menu, showing player state and dispatching a gameplay action                 | Project using TajsUI controls and World operations                                                             |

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

#### Widget lifetime and layout

TajsUI maintains a logical widget tree for each UI context. A host binds
controls to commands and data. A widget's identity includes its context,
logical item and binding lifetime. Recycling the tenth row for a different
asset must not transfer focus, an in-progress edit or a queued action to
the new asset.

1. Dispatch input against a coherent arranged tree, accounting for
   capture, modal scope, clipping and stacking. Finish dispatch before
   applying structural replacements that could invalidate the route.
2. On rebuild, preserve focus, text selection and gestures only for a
   compatible target. On removal or loss of authority, cancel once,
   release capture and restore a valid focus target.
3. Measure content under constraints, then arrange it in host coordinates.
   Share shaped text metrics, scale, scroll transforms, clipping and hit
   regions across drawing, pointer routing, caret placement and accessibility.
   Re-evaluate the affected layout when a detached window changes DPI.
4. Publish semantic state for assistive tools and automation. Revalidate
   queued actions against the current host, logical target, binding and
   permission before execution. Return a stale-target diagnostic when
   the original Inspector has switched documents.

#### Invalidation and drawing

A size or font change can require measurement and layout. Hover can need
only paint. A new accessible name can need only a semantic update. Carry
each invalidation to its dependent ancestors or children and reuse results
only while their inputs still match. A popup over a frozen Scene should
redraw without advancing the World or recomputing scene lighting.

Choose typography by role, such as a label, heading or code sample. Keep
text scale, spacing density and each window's DPI independent. Changing density
can move controls without shrinking text. When a compatible field survives
a style change, preserve its draft, selection, Undo and ongoing input method
composition. Redrawing the field must emit no preview, commit or cancel.

In the editor, preview appearance changes locally. A failed Apply keeps
the draft available and leaves all windows on their previous settings.
A successful Apply updates the main and detached windows. Check caret
placement and hit testing on both after a scale change.

Produce ordered draw data with explicit clips, transforms, blend meaning
and versioned image, glyph atlas and viewport bindings. Batch compatible
draws without changing stacking or compositing. Graphics protects those
versions through the final reader, including a detached window closing
during an atlas upload. Platform retains native window and input ownership.

**Check.** Begin a numeric drag, rebuild the Inspector and then remove its
target. Move a clipped popup between windows with different scales. Deliver
a previously queued accessibility action after the row is rebound. Check
the edited identity, cancellation count, caret, focus, hit and final pixels.

#### Accessible controls and agent interaction

Expose the role, accessible name, value, enabled state, available actions,
focus and validation errors of an interactive control. Make keyboard
navigation, focus restoration and cancellation observable. Exercise a
popup, a mixed selection and a dock destination in the Gallery using a
keyboard and a screen reader.

An agent should be able to inspect the available controls, choose an
action, observe the updated widget state and inspect a screenshot of the
result. For example, assign a material to the selected slot, verify the
assignment and its appearance, then undo and inspect both again. Keep
the same validation and history as human interaction. Use native input
to test pointer capture, focus and cross-window behavior. A semantic
command alone cannot demonstrate that the gesture works.

### Authoring and Play

- Make project discovery and opening straightforward. Show real progress for
  required startup work. Prepare everything else without blocking entry.
- Create assets and Scenes in the Content Browser. Create objects from the
  viewport or Outliner through contextual actions. Support placement previews,
  direct gizmos, configurable shortcuts and numeric dragging. Keep units visible
  while editing the number. Let terrain tools reach the relevant surface directly.
- Keep [Editor and Project settings](#settings-and-effective-behavior)
  searchable with common controls. Show the owning scope, inherited value,
  override, effective result and reset behavior.
  Keep lens and scene choices with their owners. Experimental methods can be
  slow. Label their cost and limitations and make meaningful controls accessible.
- An active viewport remains responsive and reports real frame progress.
  Reusing cached work and reaching a progressive sample limit are distinct
  from pausing the viewport. A disabled overlay leaves no background behind.
- People and agents use the same validated commands, selection state and undo
  semantics. Let automation discover available controls and observe the result
  of an action. Test deterministic results headlessly and use real native input
  when focus, capture or window behavior is the subject.

#### Windows and docking

The main window and detached windows share one workspace and one project
authoring session. By default, opening a new editor for a Scene or another
asset creates a separate dockable window. **Project Settings** and **Editor Settings** open the same way. Reopening an existing editor brings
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

#### Specialized editors

| Editor           | What the author works with                                              |
|------------------|-------------------------------------------------------------------------|
| Scene Editor     | One or more World viewports, Outliner, Inspector and placement tools    |
| Material Editor  | Preview viewport, parameters, Inspector and eventually a material graph |
| Mesh Editor      | Preview viewport, geometry diagnostics, material slots and collision    |
| Texture Editor   | Image viewer, channels, mip levels and encoding                         |
| Animation Editor | Preview viewport, timeline, curves and skeleton                         |
| Script Editor    | Source text, diagnostics and exposed properties                         |

These are intended uses of shared tools. A Material Editor can show a sphere
in a preview World with adjustable lighting. The viewport uses the same
renderer, geometry and material evaluation as a Scene. Changing the preview
light leaves the material and the Scene untouched. Editing the material
updates every reader of its working state. A texture viewer can inspect
texels directly without creating a World.

#### Selection and focus

**Edit views of the same Scene document share its entity selection.**
Select a chair in the perspective viewport and move it in the top view.
The Outliner, Inspector and both viewports agree on the chair. Each viewport keeps its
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

#### Editor World

The Editor World shows the Scene's working state. A breeze can move the trees while
the author places a lamp. A character stays in its authored pose until the
author previews a clip, starts Simulate or enters Play.

| Mode     | What advances                                                                                                                            | Who controls the view                               |
|----------|------------------------------------------------------------------------------------------------------------------------------------------|-----------------------------------------------------|
| Edit     | Sky, animated materials, foliage and particles can run. Animation clips run only on explicit preview. Physics and gameplay stay stopped. | The author                                          |
| Simulate | Animation and physics run alongside visual effects. Gameplay stays stopped.                                                              | The author, with inspection tools                   |
| Play     | Gameplay, animation and physics run together with visual effects.                                                                        | The player when present, or an independent observer |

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

#### Simulate

Start an isolated simulation from the Scene's working state and its dependencies.
Keep the editor camera and inspection tools. For example, watch a piece of
cloth respond to an animated character, fly around it and inspect its
deformation without creating a player or starting gameplay. Use the same
animation and physics rules as Play. Stop discards simulation changes and
restores the editing view.

#### Play in Editor

**Play Scene** starts a fresh [session](#sessions-and-worlds) in the editor
viewport each time. Use the Scene's working state, including unsaved edits, its
dependencies and relevant settings. Keep editor-only hides, navigation and
tool overlays out of gameplay. Preserve the editing view for Stop.

The editor remains available. **The Play World is read-only to editor tools.**
Gameplay and simulation can change it normally. Keep inspection and selection
in Play separate from Edit and identify the observed World. If another view
can edit the original, Play keeps its starting asset revisions. Stop discards
live state and rejoins the current document, selection and Undo history.
It must never restore the project to the snapshot taken at launch.

The user can detach the view, observe the running Scene with a free camera
and return to the player's view. The player remains controllable while the
observer moves independently. Detaching changes neither the player's pose nor
the authored Camera. A Scene can run without a player or gameplay controller.

See [Play and simulation](ARCHITECTURE.md#play-and-simulation) for the
current viewport, concurrent editing and checkpoint behavior.

Follow the [input routing](#input-behavior-and-scripting) and
[listener](#audio) rules when detaching. **Open.** Choose default device
bindings and decide whether concurrent editing of the original documents
should be guaranteed.

### Research and comparison

An experiment can start at any point in ordinary editing. If a leaf casts a
solid rectangle in a courtyard, inspect its mask and the shadow from the
current viewport. Save the image, try a change and compare. A dedicated
workspace becomes useful when the investigation needs several views, a
repeatable setup or a reference.

#### Everyday controls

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

#### Output and debug views

An **output** is a named result with a producer, meaning, units, extent,
sample definition and validity. A **debug view** maps an output or a derived
diagnostic to something inspectable. A grayscale depth display, a heat map
of errors and the underlying depth samples serve different purposes.

Use one output catalog for ordinary viewports, Lab, capture sets and
headless runs. Group entries by the question the author is asking.

| Question                   | Useful outputs                                                                                                                |
|----------------------------|-------------------------------------------------------------------------------------------------------------------------------|
| What did I hit?            | Entity, linked placement, section, primitive correspondence, depth, geometric and shading normals, UVs and motion             |
| What did the material use? | Slot, effective instance overrides, decal stack, raw channels, decoded signals, footprint, mip or tile, mask value and cutoff |
| Why is detail missing?     | Cells and sources, desired and selected geometry, resident pages, texture fallback, rejected work and unmet demand            |
| Why is this pixel dark?    | Direct and indirect lobes, emitter, shadow visibility, caster, map page or ray result, medium transmittance and in-scattering |
| What changed over time?    | Sample count, reprojection, accepted or rejected history, cache age, reconstruction inputs and final display                  |
| What did it cost?          | Work counts, overdraw, ray steps, queue pressure and links to the corresponding profiler interval                             |

Select a pixel or region and inspect raw values alongside the visualization.
Show coordinate space, range, units, missing data and provider. Use discrete
selection for IDs. Provide exposure, channel selection, remapping and a
legend where meaningful. Distinguish valid black, no hit, unsupported data
and an output that was never requested. A debug view can trigger extra work.
Identify a separate diagnostic draw and any difference from the original
frame. A replay cannot retroactively prove what that frame used.

#### Profiling

Let the author start from a slow frame, select a World and viewport, and
follow the work from input and simulation to presentation. Keep stable
operation names and frame, job and submission identities across the live
profiler, saved traces and benchmark exports. A background upload may
serve several views or a later frame. Show the connection once.

| Inspect   | Separate                                                                                                            |
|-----------|---------------------------------------------------------------------------------------------------------------------|
| CPU       | Editor input, simulation, evaluation, jobs, recording, submission, waits and time to visible response               |
| GPU       | Actual intervals on each queue, passes, barriers, waits, overlap, draws, dispatches and relevant work counts        |
| Streaming | Request, admission, I/O, decode, cook, upload, first usable result, desired detail and retirement                   |
| Memory    | Requested and resident payload, physical backing, shared claims, transient peaks, old generations and denied demand |
| Delivery  | Frames rendered and presented, pacing, generated frames, dropped frames and display waits                           |

Expand a lighting interval into its actual work. A fused pass can report
several readers with one measured duration. Show gaps in attribution.
A sum of overlapping CPU and GPU intervals is not elapsed frame time.
Use correlated clocks and dependencies to identify what delayed completion.
Resolve GPU timestamps asynchronously and flag unavailable samples.

Allow a lightweight overview and an explicit detailed recording. Report
instrumentation overhead, dropped samples and work induced by counters or
readbacks. Compare equivalent workloads with detailed collection disabled.
Export raw intervals and the [conditions of the run](#evidence-for-a-decision)
so a p95 spike can be traced to a frame, resource change or wait.

#### Lab workspace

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
qualified reference. Classify [expected differences](#what-should-change)
before treating a difference image as a pass or failure.

**TajsEngineLab** remains an ordinary authored project. Its walkable Campus
with graphics stations can showcase experiments. Opening the Lab workspace
in another project leaves that project and its content in place.

#### Fixtures and experiments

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

| Input          | What the Fixture identifies                                                | What the run must exercise                                                                  |
|----------------|----------------------------------------------------------------------------|---------------------------------------------------------------------------------------------|
| Authored Scene | Scene identity, dependencies and initial state                             | Resolve and evaluate that content through the ordinary World path.                          |
| Import source  | Original bytes, format, conversion settings and expected source properties | Run the importer being tested. Replaying a previously saved Scene cannot verify import.     |
| Generated case | Generator identity, version, parameters and seeds                          | Produce the specified workload and record what was generated, including any limits reached. |

These inputs can be combined. A generated camera route can traverse an
imported Scene. Reuse the same route definition wherever it runs. A native
generator or an independent evaluator can stay in code. Expose its inputs,
outputs and version through the same authoring tools as other cases.

An **Experiment** references a Fixture or an ordinary Scene. Choose the
systems to advance, a camera or route where relevant, timing, settings
overrides and outputs. Define a single measurement or compare variants.
Author both kinds of check below in the editor and run the same saved
definition headlessly.

| Task                   | What the author specifies                                                                                           |
|------------------------|---------------------------------------------------------------------------------------------------------------------|
| Correctness comparison | The quantity to compare, reference and its provenance, compatible inputs, metric, units and tolerance               |
| Benchmark              | The workload, cache conditions, warmup, measurement interval, repetitions, counters and optional performance budget |

For example, use the same cutout Fixture to check a shadow against a known
mask and to measure the cost of rendering it during a camera turn. Duplicate
the material into the project to try a different cutoff. In the Experiment,
record the original revision and the override. Recheck whether the expected
mask still applies.

#### Runs and reproduction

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

The current [quick comparison](ARCHITECTURE.md#matched-edit-captures)
freezes an Edit viewport when **Compare renderers** opens. It preserves
the working Scene, camera, evaluation time and resource versions for two
renderer configurations. The [same comparison can run headlessly](DEVELOPMENT.md#compare-renderers).
Authored Experiment and Fixture assets remain design targets.

| Operation               | Guarantee                                                                                                                                                                        |
|-------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Run with current inputs | Resolve the chosen working or saved state now. Show changes since the previous run.                                                                                              |
| Preserve a run          | Retain its definition and recoverable inputs, including relevant unsaved edits, without saving over authored assets. Identify any external requirement that cannot be preserved. |
| Reproduce a run         | Resolve the recorded versions and conditions. Report missing data or differences in build, device or execution conditions before interpreting the result.                        |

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

#### Snapshots and captures

**Save an image** preserves the selected view as an individual picture. **Capture a set** runs a chosen group of outputs, such as final color, depth,
surface identity, mask coverage and shadow visibility. Allow both operations
from an ordinary viewport and from the Lab workspace.

For a matched set, fix the evaluated World, pose, camera and relevant
settings. For a live sequence, record their evolution per observation.
Record the requested outputs, actual providers, input revisions and sampling
state alongside the results. Preserve numeric data where a display image
would lose information. Identify unavailable outputs and their reasons.
Outputs can require separate draws or convergence. Record those differences
so a set from one World snapshot can be distinguished from a single GPU frame.

For a **matched set**, hold the relevant geometry cut, texture bindings,
resident levels and shadow inputs fixed wherever the comparison requires
them. Match initial histories and record intentional progression during
convergence. If a finer page arrives between depth and color, use the
same protected generation for both or mark the pair incompatible. Explain
when the required holds exceed the budget. A **live streaming capture**
allows changes and records what each output actually used and when.
It can measure time to detail without implying pixelwise correspondence.

For the courtyard example, compare the original and changed masks at the same
camera and time. Then isolate the leaf in a small fixture and use the same
outputs to check which stage first disagrees. The existing
[capture and comparison tools](DEVELOPMENT.md#capture-and-compare) provide
part of this workflow.

## Surfaces and image formation

**Direction.** Build a physically based renderer for dynamic worlds.
Editing a light, material or placement should work in the editor without
starting gameplay or requiring a full lighting bake. Share the authored
scene, physical units and surface laws across interactive and reference
views. Identify each approximation and measure its effect on the
[complete frame](#workloads-on-the-target-pc).

Start with the requested observation. A viewport needs an image, a pick
needs an identity and an acoustic query may need only obstruction. They
can share [surface definitions](#surface-identity-across-readers) while
asking different questions. Only the image needs the full sequence from
visibility through presentation.

### Rendering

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

#### What a view requests

**One composable renderer.** Resolve four choices for each view.
The planner checks that they work together. Expose the
[requested and effective choices](#settings-and-effective-behavior)
and explain any restriction at the boundary that imposes it.

| Question | Decision |
|---|---|
| What should the view return? | Final lighting, a [named diagnostic](#output-and-debug-views) or the Path Reference override. An inspection can request extra work without changing saved settings. |
| What did the camera see? | Raster coverage or software camera rays supply a primary observation. Provide [identity](#surface-identity-across-readers), depth, orientation, attributes, footprint and layers as needed by the reader. |
| What reaches the camera? | [TajsLighting](#tajslighting) defines contributions. Select the enabled terms, assign estimators and resolve the visibility, sampling and other inputs each needs. |
| How does it become an image? | Choose compatible [accumulation, reconstruction and presentation](#reconstruction-and-presentation) for the actual signals, grids, motion and histories. |

A visibility buffer records which primitive won a raster sample. Fusing
surface reconstruction and shading or splitting them into separate passes
changes execution. Compare them at the same coverage and sampling.
A software camera ray can feed the same lighting question. A raster first
hit can start a path. Neither choice determines how secondary hits are
found. Keep ordered layers, points, lines and medium crossings explicit
where one opaque winner cannot describe the observation.

**Composable Lighting** exposes independent contributions and their
methods. **Path Transport** requests path integration by TajsPT with
explicit sampling, bounce, work and reconstruction policies. It uses
the same [contribution definitions](#light-transport). TajsPT can own
several terms together. A [partial assignment](#composing-techniques)
needs a supported composition. Report the terms the integrator can
isolate. Mark unused choices inactive.

**Path Reference** requests a native-resolution, converging control from
TajsPT. Expose it as a temporary viewport override and, when selected
as a Path Transport profile, use the same reference settings. Preserve
authored scene and material choices. Request the complete supported
contribution set, independent camera rays, source detail and reference
sampling. Pin seeds, samples, depth and reset conditions. Bypass interactive
work limits, estimator-changing caches, denoising, upscaling and frame
generation. Preserve the raw linear result. Returning to Final restores
the interactive choices.

Report any primary substitution and incomplete secondary population.
Limit the [comparison](#reference-hierarchy) to what the run can establish.
A full reference includes light deliberately disabled in a partial view.
Compare matching terms or restore matching intent before judging error.
An optimized reference still has to preserve its declared target.

**Planning under pressure.** Walk back from each requested output to its
inputs, including work needed to refresh a cache. Keep that demand separate
from what can execute now. If a reflection needs an acceleration structure
that is still building, a permitted fallback can serve this frame. It must
not erase the request that lets the reflection recover. Once a plan is
selected, a failed input needs an explicit alternative or a new plan.
See [current planning](ARCHITECTURE.md#frame-planning) for the limits.

#### From a change to a frame

**Contract.** Reuse an answer only while it meets the reader's requirements.
For a fixed query, hold the relevant population, pose, endpoints, signals,
footprint and sampling rules constant. Even with the camera still, a light
or a surface outside the view can change the answer.

Consider a tree 25 m away in the [courtyard](#research-and-comparison).
Its leaves cast shadows on a wall and appear in a polished door. Follow
one edit through an interactive frame.

1. **Resolve the edit.** The World publishes the observed pose and
   assignments. TajsMaterials resolves the changed signal and its uses.
   A cutoff edit can expose the wall through a leaf. It can also change a
   shadow on the wall outside the edited leaf's screen rectangle.
2. **Plan from the outputs.** Work backwards from the camera, direct
   shadows, reflection and any pick to their
   [reader requirements](#one-surface-several-readers).
   The camera may allow a canopy proxy. A grazing light can need finer
   gaps. The door can still see the tree after it leaves the camera view.
   Keep the required regions, surface accuracy, coverage rule and shading
   detail separate for each request.
3. **Choose compatible inputs.** TajsGeometry checks candidate cuts against
   the pose and [material requirements](#material-requirements-for-geometry).
   Merge compatible resource claims, including off-screen demand. Publish
   usable alternatives with their mappings. A shadow reader needing an
   exact mask need not pin the door's roughness chain. If only one reader
   cannot be served, resolve a disclosed alternative for that reader or
   report the affected outputs unavailable.
4. **Evaluate this frame.** Select from ready data, test coverage, reconstruct
   the winning surface and evaluate the requested contributions. Feed
   missing detail back for a later publication. A reflection may discover
   demand the camera could never predict. Keep the sampled geometry and
   signal versions together through use.
5. **Propagate the result.** Reconsider affected shadow pages, rejected
   intersections, indirect lighting, [history](#history-acceptance-and-publication)
   and accumulation. A changed shadow can invalidate wall radiance while
   wall depth stays correct. A changed reflection can affect exposure and
   hence displayed pixels elsewhere. Compare raw contributions before
   attributing a display change to geometry.
6. **Check the transition.** Inspect the first affected frame, the interval
   at reduced detail and the settled result. Follow old and new influence
   through [dependent products](#what-changes-invalidate). Keep a pinned
   Play or capture observation on its own versions. Measure the combined
   result against the [allowed differences](#expected-visual-differences).

For example, polishing the door can redirect sampled reflection rays and
change which leaves they hit, their texture demand and the resulting light.
Replaying an identical segment through the unchanged tree should still
give the same geometric answer. Test both the fixed segment and the new
paths generated by the material.

### TajsGeometry

**Direction.** TajsGeometry is the single primary geometry system. Its target
is fully GPU-driven selection, culling and indirect command generation
for virtualized geometry. Graphics owns device queue submission.
It owns evaluated surface correspondence, geometry products, hierarchy,
error, geometric demand and the mapping to resident backing. World owns
placement and time. Readers declare their extent, projection, tolerance,
completeness and freshness requirements. Shared resource management
arbitrates physical capacity across domains and views.

#### Surface identity across readers

**Contract.** A hit must remain interpretable in the publication that
produced it. Trace it through these relationships in either direction.

| Question | What identifies the answer | What can vary independently |
| --- | --- | --- |
| What did the author define? | Native source and revision, element where known, material assignment | Cooking, cache eviction and allocation |
| What did preparation produce? | Source dependencies and the rules used to build a hierarchy, acceleration input or texture product | Which placements share compatible products |
| What exists here and now? | World, placement and section at the observed pose and time, with resolved bindings and deformation | Which reader observes it and at what detail |
| What supplied this hit? | Reader, selected representation, primitive and coordinates in the matching publication | Ordering and storage in another reader or a later publication |

For example, splitting a tree canopy into camera pages leaves one placed
canopy. The camera can compact its draws while a ray still identifies the
same off-screen leaf. A pick from the previous frame uses that frame's
mapping before resolving the target in the current document. Reusing the
row of a deleted tree cannot make the pick select its replacement.

Share records when convenient. A consumer may use compact indices within
a publication. Reordering or relocating another reader's records must
preserve this reader's answer for fixed inputs. Preserve semantic order
where it matters, including ordered layers and any declared tie rule.
Protect prior mappings through their [last use](#recording-submission-and-retirement).

**Direction.** Let each reader pack its work independently. For a fixed
ray population with unchanged geometry, transforms, bindings and backing,
raster compaction alone should require neither a ray topology rebuild nor
reconstruction of material bindings. Account for address updates separately
from changes to the evaluated surface. Table layout and indirection remain
open. See [current limits](ARCHITECTURE.md#surface-publication-limits).

#### Canonical geometry

The **native mesh** is the editable geometric definition at a named source
boundary. Preserve supported topology, attributes, deformation inputs,
assignments and provenance independently of render products. Materialize
editable connectivity on demand. A distant raster reader should not pay
for a resident editing graph. The saved definition must recover the same
supported topology after cache eviction, including accepted local edits.

| Element               | Durable meaning                                                                                                                                                                         |
|-----------------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Point                 | A topological position in a declared space. Two disconnected points can have identical coordinates.                                                                                     |
| Corner                | One use of a point in an ordered face boundary. Different corners at a point can carry different UVs, colors and normals.                                                               |
| Edge                  | A boundary connection with its incident uses and any explicit discontinuities. Preserve open, shared and nonmanifold cases within the supported source model.                           |
| Face                  | Ordered boundary loops, winding, face properties and a material slot. An internal triangulation diagonal is distinct from an authored boundary.                                         |
| Primitive and section | Preserve point and line primitives as well as surfaces. A section groups eligible elements for an operation. A draw range can change independently of the authored material assignment. |
| Attribute             | A named value with a domain, type, space, interpolation and missing-value policy. Declare whether it belongs to a point, corner, edge, face, primitive or whole mesh.                   |

An **indexed section** can express the same model compactly. When the source
gives one set of attributes per point, a triangle's three index occurrences
are its corners. Two uses of one index share a point. Identify the index
domain before comparing indices across sections. A line has endpoints and
a point primitive has a point. Neither contributes a face.

A **render vertex** groups values that a draw can read together. A **tangent
chart** is a region of a UV mapping with a continuous tangent frame. At a
mirrored seam, one point can require render vertices with opposite tangent
handedness. Both must still follow the same point under deformation. Keep
the corner mapping through any change of winding so a hit can interpolate
the right attributes in the original boundary order.

Preserve what the input actually supplies. If the exporting tool already
triangulated the surface, record triangles and the known provenance. Never
infer original quads by matching coordinates or removing convenient edges.
Distinguish a missing attribute from an explicit zero and identify generated
values. Validate loops, indices, finite values and degeneracies. Report
repairs or unsupported topology before a destructive conversion.

**Example.** A cube authored with eight shared points, twelve edges and six
quad faces has twenty-four corners. One triangulation yields twelve
triangles. Flat face normals and UV seams can require twenty-four raster
vertices. Splitting those vertices should leave the eight-point model intact.
A triangle-only source with twenty-four disconnected points supplies a
different claim about connectivity even if it renders the same image.

#### Attributes, triangulation and correspondence

1. Preserve named UV sets, chart seams, hard edges, smoothing groups,
   explicit normals, tangent orientation, colors and material boundaries
   where present. Derive a tangent frame for the actual normal-map chart.
   A mirrored UV island can require a split even under a smooth normal.
2. Triangulate supported faces by a reproducible rule. Keep the input face,
   corner mapping and winding permutation of each exact triangle. Record
   the selected diagonal where it changes interpolation or the evaluated
   surface. Report unsupported holes, self-intersections or ambiguous
   nonplanar input and any chosen approximation.
3. Build indexed streams by compatibility of all required attributes and
   deformation inputs. A split must carry joint influences, bind-space
   relationships and corresponding morph deltas. A weld requires explicit
   authority to change authored connectivity. Preserve separate ancestry
   even when a derived stream can share values.
4. Keep correspondence through cache optimization, cluster construction
   and acceleration builds. A simplification can preserve a section while
   losing unique face ancestry. A generated or displaced child identifies
   its generator, inputs and any valid parent coordinates. An evaluated
   hit can be exact for that version without identifying a source polygon.
5. Give persistent selections, constraints or overrides stable element
   references where supported. On reimport or a topology edit, validate
   the mapping, remap deliberately or expose a broken reference. A reused
   triangle index cannot repair a link. Invalidate affected acceleration,
   collision, attachments, bounds and motion using both versions.

Procedural and terrain providers can retain a recipe or sampled surface
as their native definition. They supply the same evaluated surface and
correspondence guarantees for each supported reader. They need no permanent
polygon copy solely for a consumer that can use the native representation.

**Check.** Import two coincident but disconnected boundaries, a mirrored
UV seam, hard normals and a morph across a split. Reorder material slots,
change a diagonal, rebuild pages and evict editing data. Reopen, select
the original corner and compare the posed hit, slot, tangent orientation
and ancestry through raster, ray and editing paths. Include a simplified
case where claiming the original face would be wrong.

#### Geometry execution

TajsGeometry defines the rules for valid coverage, refinement and fallback.
Graphics manages device work and lifetime. TajsRenderer coordinates the
frame. The table specifies where the work runs. An execution choice leaves
those responsibilities intact.

| Operation                                                                               | Execution                                | Required result                                                                                                                         |
|-----------------------------------------------------------------------------------------|------------------------------------------|-----------------------------------------------------------------------------------------------------------------------------------------|
| Import, simplification, cluster generation, hierarchy construction and page compression | CPU, asynchronous at import or cook time | Versioned products, conservative bounds and error, recoverable source and explicit correspondence.                                      |
| Storage, I/O and publication                                                            | CPU                                      | Schedule reads and preparation. Publish coherent changes to instance tables and available page mappings.                                |
| Instance, frustum and occlusion culling                                                 | GPU                                      | Identify candidate work. Recover conservatively from motion, camera cuts, stale occlusion and disocclusion.                             |
| Hierarchy traversal, LOD selection and cluster culling                                  | GPU                                      | Select a valid cut for each reader from published coverage. Identify desired refinement even when its payload is missing.               |
| Geometry streaming requests                                                             | GPU                                      | Report missing page identities, desired detail and priority without a synchronous CPU decision on the current draw.                     |
| Residency and memory budgeting                                                          | CPU with GPU feedback                    | Merge reader demand, admit transfers and replacement peaks, publish ready generations and retire old ones safely.                       |
| Work compaction and indirect command generation                                         | GPU                                      | Produce bounded work with explicit handling of capacity overflow.                                                                       |
| Rasterization and visibility                                                            | GPU                                      | Hardware rasterization feeds shared visibility. Optional compute rasterization must match the visibility contract and justify its cost. |
| Material evaluation and lighting                                                        | GPU                                      | Resolve the winning surface against the matching publication through TajsMaterials and the selected lighting providers.                 |

**Direction.** In an ordinary interactive frame, the GPU decides which
published regions to draw. It can emit different work for a camera and a
light without a CPU round trip to enumerate the current cut. Distinguish
three observations for each reader and region.

1. **Desired** detail would meet the requested error even if absent.
2. **Available** alternatives have valid, ready mappings and satisfy the
   reader's mandatory inputs, including material coverage.
3. **Selected** detail covers the region coherently now. Record any unmet
   target and request missing inputs for a later publication. A selected
   cluster can still lose visibility at a sample.

Choose detail per placement and reader. A **cluster** is a unit of
processing, a **replacement group** defines the complete exchange between
coarser and finer coverage, and a **page** is a unit of storage and
transfer. Their boundaries can differ. Keep enough reachable metadata
to request absent children. Secure compatible coverage, mappings and
work capacity for the entire exchange before retiring the previous cut.
A missing sibling or a full command buffer must never leave a hole,
double coverage or an unmapped read.

A nearby tree and a thousand distant copies can share a page without
sharing a cut. Move just the nearby tree. Keep the distant projections
and their budgets fixed. Check shared transfers and the work selected
for the distant trees. Identical images can hide a global increase in
submitted triangles.

**Visibility.** Carry surviving placement and cluster identities through
culling and compaction. Reject only on evidence valid for this reader.
Previous depth can predict the first work to submit. Reconsider uncertain
rejections against current evidence or draw them before finalizing this
frame's visibility. A camera rejection cannot cull an off-screen caster
or secondary hit. Move a masked occluder, cut the camera and promote a
page. Compare with culling disabled at the same cut, jitter and pose.

For example, the camera can request finer geometry for a doorway while a
shadow view still needs its frame as a caster. The GPU draws a complete
available cut and requests the missing pages. The CPU can merge the request
with another view's demand. Once the upload completes, publish the refinement
only if its source and mapping are still valid. Turning away cancels the
camera's need. It says nothing about the shadow reader's remaining demand.

**Under pressure**, compare the complete exact source with eligible cuts.
Price incremental backing, transition peak, transfer and work capacity
across the affected readers. A retained raster stream may cost no new
backing but still cost more to draw. A ray acceleration structure alone
does not establish reusable raster streams. Prefer the exact source for
unmet detail when compatible backing is retained or the complete replacement
is safely affordable. Count exact recovery separately from a successful
page cut. Otherwise keep bounded proxy coverage and report unmet detail.
If required coverage cannot be supplied, report unavailability. An exact
query must be able to decline a degraded result.

**Research.** Does pricing the exact source during initial selection avoid
repeated work? Compare with
[recovery after page admission](ARCHITECTURE.md#page-admission-and-recovery).
Hold available inputs and limits fixed. Check the chosen coverage, work spent
revisiting decisions, physical peak and time to usable detail. Neither a
specific number of passes nor a CPU row limit defines geometric quality.

#### One surface, several readers

Camera, shadow, ray and GI readers may select different cuts. A camera
turn alone leaves a [fixed query](#from-a-change-to-a-frame) valid. It can
change the visible receiver, the connections launched from it and demand
for off-screen detail. Preserve placement, section, pose, material and
known face correspondence through clustering and compaction. Report a
simplified face as approximate. A displaced child can identify an exact
evaluated triangle without identifying an original polygon. Preserve
authored topology and declare supported surface classes.

A reader names the observation, region, question, required inputs and
acceptable error before choosing a representation. State what an unavailable
input means for this answer. Apply the
[surface class rules](#surface-support-by-reader) to each row, including
specialized geometry and procedural producers.

| Reader | Required agreement | When detail is missing |
| --- | --- | --- |
| Interactive camera | Visible cut, pose, coverage, reconstruction attributes and footprint | Draw a complete permitted substitute and request refinement. |
| Shadow map or ray | Compatible receiver and eligible casters over the projection or segment, including off-screen masks and transmission | Use a qualified alternative or report the gap. An unresolved potential blocker prevents a clear answer. |
| Reflection, GI or interactive path | Secondary regions, accepted hits and signals needed at each bounce, with a declared footprint policy | Follow [streamed ray queries](#streamed-ray-queries). A camera rejection cannot exclude an indirect contributor. |
| Path Reference | Frozen evaluated source, full required products and reference sampling rules | Wait or report unavailable. Keep interactive substitutions out of the reference. |
| Visible pick | Object and layer from the identified rendered observation under a declared selection rule | Resolve the retained publication or report an expired or ambiguous target. |
| Face editing or painting | Valid ancestry for the named element or coordinates on the editing target, with the agreed sampler and cutoff for a masked pick | Refine or reject an ambiguous target before writing. |
| Physics | Collision shapes and filters for the simulation step | Follow the [collision contract](#physics-and-collision) independently of render detail. |

A displayed pixel can combine multiple surfaces, times or rendered frames.
For a visible pick, define how display coordinates map to a rendered sample
and how ordered layers participate. A generated frame supplies no new
geometry observation. If the mapping is ambiguous, obtain a fresh pickable
observation or offer an explicit source query. Revalidate the target
against the working document before applying an edit.

The [current GPU detail implementation](ARCHITECTURE.md#geometry) is an
opt-in path. Production intent does not qualify today's defaults. CPU reference
selection and exact controls remain useful. Existing LOD selectors, dense
instance optimizations and special fallbacks need a named purpose and evidence
before consolidation or removal. Hierarchy topology, page encoding, proxy
algorithm and compute raster thresholds remain open.

#### Surface agreement

**Contract.** Evaluate the receiver and blocker together. A coarse camera
triangle can sit inside its exact caster even when both identify the same
section. Distinguish the position that won visibility, the point and frame
used for shading and the endpoints used to test a connection. If any differ,
identify the mapping, the quantities evaluated at each point and the error
the reader allows. Moving only a shadow origin is a visibility approximation.
It cannot establish an exact shading point for a reflection or a paint edit.

Report correspondence independently of error. A hit can identify a source
element exactly, map to a region, represent an aggregate such as a canopy,
or lack a known mapping. A small positional bound alone proves no ancestry.
A mapping to a face alone proves no bound on UV, silhouette or coverage
error. Where the required relationship is ambiguous, refine, use a compatible
representation or disclose the permitted fallback or incomplete answer.
Matching section identity cannot justify dropping a blocker. A fold in
the same section may cast a real shadow.

**Research.** Compare compatible cuts, stored source mappings, selective
refinement and [runtime projection](ARCHITECTURE.md#shadow-receiver-projection).
Test each against known geometry before combining methods. Include failed
searches, additional storage and genuine contact in the
[comparison](#exercising-surface-contracts).

### Spatial queries and acceleration

The caller chooses the question. A click can ask for the visible object at
a pixel, a ray can ask for the first surface along a segment and a physics
sweep can ask where a moving body will collide. State the World, time,
eligible objects, surface rules and completeness needed for that question.

| Owner         | Decision                                                                                                     |
|---------------|--------------------------------------------------------------------------------------------------------------|
| World         | Which placements and poses exist and which regions can answer the request                                    |
| TajsGeometry  | Which surface representations meet the request and how hits map back to the evaluated surface                |
| TajsBVH       | How to build, refit and traverse a hierarchy to find candidates conservatively                               |
| TajsRT        | How software rays test candidates, apply the requested hit rules and return a hit, miss or incomplete answer |
| TajsMaterials | How to evaluate the mask or transmission at the candidate surface                                            |
| Physics       | Which collision shapes, filters and motion rules apply to a collision query                                  |

For example, a ray through a gap in a cutout can reject the nearest triangle
and continue. A solid collider on the same placement can still stop a player.
Preserve exact intersection controls. Choose acceleration layouts and CPU/GPU
build work by update, transfer, traversal, memory and whole-frame cost together.

### TajsRT

TajsRT answers software ray queries for camera visibility, lighting, tools
and reference comparisons. It can share prepared geometry, acceleration
and hit evaluation across those callers. A caller specifies the World and
time, [ray interval](#projection-coverage-and-rays), required region,
surface classes, sidedness, mask and footprint policy, allowed error and
what kind of answer it needs. Keep queries available independently of a
particular lighting method or dedicated ray hardware.

| Query                | Sufficient evidence                                                                                                                                                    |
|----------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Any accepted blocker | One qualifying opaque blocker proves occlusion. A clear answer requires excluding every eligible blocker on the segment.                                               |
| Closest accepted hit | Establish the nearest qualifying surface, including the agreed tie rule. An untested nearer region can invalidate an otherwise good hit.                               |
| Ordered crossings    | Return successive accepted boundaries with their orientation. Handle coincident boundaries and report truncation or unresolved ordering.                               |
| Transmittance        | Accumulate attenuation along the specified connection using supported surfaces and media. Identify unsupported refraction or a path that needs a different connection. |

An accepted hit identifies the representation and placement, section,
primitive, parameter and reconstruction data. Preserve geometric orientation
separately from the shading normal. Report uncertainty in source ancestry.
An absent cell, a missing mask or a work limit can leave an answer
incomplete. A conclusive answer requires evidence that makes any
missing work irrelevant. For example, an opaque wall can establish zero
direct visibility even when the nearest leaf is unknown.

#### Streamed ray queries

**Direction.** Rays participate in geometry and texture streaming. Enabling
a ray pass by itself requires neither every source triangle nor every mip.
Check [frame planning](ARCHITECTURE.md#frame-planning),
[world-space path LOD](ARCHITECTURE.md#world-space-path-lod) and
[material mip demand](ARCHITECTURE.md#material-bindings-and-mip-demand)
independently. A fixed world-space error allowance can permit simplified
intersections while a material reader still needs a complete texture.
Separate four decisions for each query.

1. **Which surfaces could matter?** Include eligible regions along the
   segment, even behind the camera. Keep enough conservative bounds and
   ancestry to identify missing regions. An overlapping bound can trigger
   work but cannot establish a surface hit.
2. **How accurately must the ray intersect them?** TajsGeometry supplies
   a complete cut within the reader's allowance or identifies the gaps.
   A broad indirect estimate may admit a coarse surface. A mirror, contact
   shadow or exact pick can require much tighter detail for the same object.
   State how error is measured at the hit or in its contribution. Camera
   distance alone cannot choose it.
3. **Is the candidate accepted?** Use the required side, boundary and
   [coverage inputs](#coverage-before-shading). An opaque blocker can
   answer a binary query without a normal or color map. An unresolved
   nearer mask can prevent a closest-hit answer even when a farther
   opaque wall establishes occlusion. Preserve the uncertainty if it can
   affect the result.
4. **What must be shaded?** Evaluate the response at accepted hits using
   their [sampling footprints](#texture-streaming).
   Exact intersection and mask acceptance can coexist with streamed color
   or normal detail. A missing shading level cannot turn a hit into sky.
   Prepare displacement inputs before traversal when they define the hit.

**Publication.** TajsBVH must cover the selected population with valid
bounds and traversal data. Keep leaf references, primitive mappings, pose,
bindings and coverage compatible through traversal and shading. A camera
can refine before the ray structure is ready. Keep a valid coarser ray cut
until its replacement is complete, subject to [surface agreement](#surface-agreement).
An old cut of a moved object needs fresh validation. Never traverse new
geometry with obsolete bounds or count parent and child as two surfaces.

**Progress.** On the GPU, report missing regions and desired levels through
bounded feedback for later admission. Carry enough identity to reject a
superseded request. On overflow, report lost demand and retry from a
conservative scope. Finish this query from valid resident data, use a
declared alternative or report incomplete. Avoid per-hit CPU waits. A
frozen exact run can prepare or retry at a controlled boundary. Keep
incomplete samples out of reference accumulation and do not silently
average only the paths that finished.

**Check.** Turn away from the courtyard tree while it stays in the door's
reflection. Withhold a finer cluster, its acceleration update, a required
mask and a shading mip in separate runs. Then delay them together and
replace the source. Check the first uncertain candidate, reported fallback,
actual samples, retained versions and recovery after demand stabilizes.

#### Acceleration and ray cost

TajsBVH owns conservative acceleration and candidate traversal. Index
reusable geometry and placed instances with the transforms, deformation
and population revisions they cover. Refit when bounds can be made valid
and traversal remains suitable. Rebuild when required. Share compatible
structures across views. A primary camera's culled set alone cannot
answer an off-screen reflection.

Keep an inexpensive route for opaque blocking queries where the declared
population permits early exit. A leaf may need a mask test. A sequence of
medium boundaries can require ordered processing. Select the least work
that preserves the query, expose the route and measure what the richer
cases cost an ordinary opaque scene. Include build, refit, upload, memory,
query counts, candidate tests, material rejection and incomplete results.

**Check.** Aim through a hole in a mirrored leaf, past a glass sheet and
toward an opaque wall. Compare closest hit, binary occlusion and attenuation
up to several endpoints against an independent triangle and segment
calculation. Remove a required region, deform the leaf and repeat after
refit and rebuild.

### TajsMaterials

TajsMaterials defines typed surface properties, their producers and their
physical interpretation. Import, Inspector, material instances, future graphs,
previews and transport should agree on one parameter schema. A signal can come
from a constant, an image, a calculation or a layer. Changing the producer
preserves the meaning of the property.

A reader claiming support for a combination must supply the required inputs
and honor the evaluation rules below. See [import conversion](#conversion-contract)
for source mappings and [Architecture](ARCHITECTURE.md#materials-and-curves)
for current execution and [texture processing](ARCHITECTURE.md#geometry-and-texture-processing).

#### Creating a native material

1. In the Content Browser create a Material, name it and open the Material
   Editor. Begin with an editable, opaque, non-emitting dielectric using
   the metallic and roughness workflow. Show the effective defaults and
   units. The material works with constants alone.
2. Preview it on a sphere, a plane or a chosen mesh. Change base color,
   roughness and metallic response. Drop an image onto a signal, inspect
   the proposed mapping and choose channels, UV set, transform and sampler.
   Show what is missing when the mesh lacks an attribute.
3. Assign it to a named mesh slot. Show whether the assignment edits the
   mesh or overrides this placement. Inspect other uses before changing a
   shared definition. Commit an edit once across all open views.
4. Create an instance for wet bricks. Override roughness and a normal
   strength, then change the parent's color. Inherit that change, reset
   either override independently and inspect the resolved chain. Reject
   cycles. Allow an instance to override the scattering model and reset
   it independently. Preserve inactive values when switching models.
5. Save, reopen and inspect the same settings on an imported wall. A preview
   lighting change remains local. A shared property edit reaches every
   use that inherits it.

#### Shared material contract

Use one typed definition for native and imported materials, instances,
terrain layers, foliage, decals, procedural signals and future material
graphs. A domain can restrict the fields it accepts. Expose those limits
before assignment. MaterialX, OpenPBR and any particular graph language
remain open.

| Question               | Contract                                                                                                                                                                                            |
|------------------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| What supplies a value? | A property declares its type, meaning, range, units, default, combining operation and allowed producers. A texture channel, constant or calculation can supply the same quantity.                   |
| Who overrides it?      | Resolve the slot and placement assignment, then the selected material's inheritance chain from base to leaf. Show the source of each effective property and any permitted local parameter override. |
| Where is it evaluated? | Supply placement, section, pose, time, coordinates, frame, derivatives or alternative footprint and relevant view or direction inputs. Declare requirements before selecting a product.             |
| Does geometry change?  | Displacement affects positions, bounds, correspondence and potentially acceleration. A shading normal alone cannot move a hit.                                                                      |
| Is the sample present? | Define sidedness, coverage, mask cutoff and any stochastic acceptance. An absent sample lets the search continue.                                                                                   |
| How does it respond?   | Separate geometric and shading frames, diffuse and specular response, emission, transmission and medium boundaries. Declare roughness mapping, index of refraction and thickness where used.        |
| What is unsupported?   | Identify the property, source, reader, missing requirement and effective substitute or rejection. Preserve the editable input.                                                                      |

A shared evaluation can be specialized by question. A shadow test can
read the mask without evaluating every lobe. A reference can evaluate
the full response independently against the same physical definitions.
Report when a cheaper evaluation changes the answer.

#### Material requirements for geometry

**Contract.** TajsMaterials derives requirements from each resolved signal
use before geometry selection and texture admission. Follow the active
inputs through layers and overrides. Carry meaning, channels, transfer,
mapping, sampler, required attributes and evaluation stage together. The
same rules apply to a base normal and a layer normal. Any difference in
support needs an explicit reason. A field's address or an image's identity
alone cannot tell a reader what the sample means.

For example, consider three placements of one wall.

- A constant material needs no UVs for its color.
- A tiled normal map requires the chosen chart and tangent orientation.
  A two-triangle proxy may preserve depth while reversing a mirrored seam.
- A cutout needs coverage before accepting a hit. If its alpha shares an
  image with color, preserve the stricter sampling requirement on compatible
  shared data. Incompatible filtering can require distinct products.

TajsGeometry checks these requirements against each product's guarantees.
Protect relevant seams, material boundaries, pose and displacement bounds.
Describe applicable error in position, silhouette, frame, mapping and
coverage under the intended motion. A hard restriction can rule out a
simplification without storing a metric for every attribute. Distinguish
measured errors from guaranteed bounds.

Share products across placements whose requirements they satisfy. A
roughness-only override can reuse the hierarchy. A proxy that removes triangles
proven transparent depends on the mask, sampling rules and cutoff. When any
of those change, withdraw the affected optimization. Use compatible
geometry while it rebuilds or report the gap. Keep unrelated placements
and their products valid.

**Check the whole path.** Where [concurrent editing](#play-in-editor)
is available, start Play and edit a leaf mask in the original Scene while
a finer camera page and a mip for the old mask are in flight.
Trace the new [signal requirements](#shared-material-contract) through
camera and shadow acceptance, secondary hits and a visible pick. A page
independent of the mask can still serve both Worlds. A proxy derived from
the old mask can still serve Play but must pass a new compatibility check
before use in Edit. The old mip can satisfy Play without overwriting the
edit. Stop Play and check the remaining claims and final release. Repeat
with a color-only edit to expose unnecessary coverage work.

#### Definition and resolution

A material definition has a scattering model, typed parameters and signal
producers. A property declares its identity, meaning, type, range, units,
default, allowed producers and combining rule. A scalar factor and its texture
binding are individually editable. An image is reusable content. Its binding
selects channels, encoding, coordinates, transform and sampler for a use.

1. Select the mesh section's material slot and apply any authored selection or
   placement replacement for that slot. Follow the selected material asset.
2. Resolve a material instance from the root to the leaf. An explicit override
   wins on that property, binding or model. Reset resumes inheritance. Preserve
   inactive values across model switches. Reject cycles and report missing
   parents, incompatible bindings and unresolved parameter identities.
3. Apply any supported local parameter overrides and evaluated animation at
   the declared observation. Expose the source of each effective value.
   A producer reads Scene or time inputs through declared connections.
4. Evaluate the requested outputs for the chosen surface, pose, time and
   footprint. Record the effective model, inputs and any substitutions. A
   missing dependency can invalidate one output while others remain evaluable.
   Publish resolved bindings and dependencies coherently at the selected
   revision. An older evaluation cannot replace a newer authored edit.

Stable exposed parameter identities survive renaming and reordering. A texture
binding override carries all mapping and sampling data it replaces. Clearing
an inherited binding is distinct from resetting its override. Treat a missing
required image or coordinate chart as an evaluation failure unless the reader
allows a declared substitute. An intentionally unbound slot has the neutral
value specified by its combining rule.

#### Native properties

Defaults below describe a newly authored surface. Imports apply source defaults
and preserve the authored source meaning. The base is a two-sided, opaque,
non-emitting metallic-roughness dielectric. Numeric values are finite except
where an explicit representation describes infinity. RGB is scene-linear
Rec.709 with D65 white. Ranges for RGB apply per channel. Consult the reader's
support for a particular model and parameter combination.

The map notation describes the conventional native slot's logical input
channels, with R/G/B/A denoting red, green, blue and alpha. Multiply factors
by their decoded and filtered samples unless a different rule is listed.
An unbound multiplicative map contributes one. Color inputs use their declared
color encoding. Alpha, masks, gloss, normals and other data follow their own
linear or signed data encoding. Physical packing may change without changing
these inputs. An explicit producer supplying the final typed value has no
implicit second factor or color transform.

##### Substrate and visibility

| Property           | Type, range and default               | Meaning and combination                                                                                                                                                                                                  |
|--------------------|---------------------------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Base color         | RGB [0,1], (0.5, 0.5, 0.5)            | Diffuse reflectance for the dielectric share and normal-incidence reflection color for the metallic share. Multiply by base-color RGB and the interpolated vertex tint once. In specular-glossiness it is diffuse color. |
| Roughness          | Scalar [0,1], 0.5                     | Perceptual roughness. The metallic-roughness binding convention is G. Map the evaluated value to the model width once.                                                                                                   |
| Metallic           | Scalar [0,1], 0                       | Metallic share of the substrate response. The metallic-roughness binding convention is B. At one the ordinary dielectric diffuse and transmission shares vanish.                                                         |
| Opacity            | Scalar [0,1], 1                       | Weight for mask or blend coverage. Multiply by straight base-color A and interpolated vertex alpha once.                                                                                                                 |
| Alpha cutoff       | Scalar ≥0, 0                          | Zero disables masking. A positive value thresholds effective opacity. Values above one reject all valid samples in mask mode.                                                                                            |
| Alpha blend        | Boolean, false                        | Request compositing with effective opacity or an explicitly stochastic coverage estimate. Scope is per reader.                                                                                                           |
| Double-sided       | Boolean, true                         | Admit both sides for ordinary surface coverage. Preserve the geometric side and orient the shading frame for the accepted side. Optical boundary crossing uses the oriented interface rules.                             |
| Normal             | Unit tangent-space direction, (0,0,1) | Decode the bound normal map with its declared chart, sign convention and component reconstruction. Use the base shading normal when deliberately unbound.                                                                |
| Normal scale       | Signed scalar, 1                      | Multiply decoded tangent X and Y, transform through the selected frame and normalize. Zero suppresses a valid positive-hemisphere tangent perturbation.                                                                  |
| Occlusion strength | Scalar [0,1], 1                       | Weight in `lerp(1, occlusion.R, strength)`. Applies to a declared unresolved ambient term. Integrated visibility already accounts for blockers.                                                                          |
| Emission           | RGB ≥0, (0,0,0) cd/m²                 | Scene-linear photometric emission with amplitude. Multiply by emissive RGB and emission strength. Luminance uses the working space's Y coefficients. Exposure is downstream.                                             |
| Emission strength  | Scalar ≥0, 1                          | Independent dimensionless gain on emission. Zero emission is a valid result.                                                                                                                                             |
| Unlit              | Boolean, false                        | Display the evaluated base color without a lit surface response. An emissive contribution to lighting needs explicit, supported emission semantics. Coverage is evaluated independently.                                 |

##### Surface lobes and optical controls

| Property                          | Type, range and default                      | Meaning and combination                                                                                                                                                                                                                                                                         |
|-----------------------------------|----------------------------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Index of refraction               | Scalar ≥1, 1.5                               | Ordinary dielectric index relative to air. The stored compatibility value 0 denotes the imported unit-F₀ reflection convention and is distinct from an optical ratio.                                                                                                                           |
| Specular strength                 | Scalar [0,1], 1                              | Weight the dielectric reflection contribution. The strength map uses A.                                                                                                                                                                                                                         |
| Specular color                    | RGB ≥0, (1,1,1)                              | Dielectric reflection tint, multiplied by specular RGB. Apply the tint to dielectric F₀ before bounding reflectance and applying strength. In specular-glossiness it supplies F₀ directly.                                                                                                      |
| Specular-glossiness               | Boolean, false                               | Select the diffuse plus RGB F₀ workflow. The specular-glossiness map carries specular RGB and gloss in A. Metalness is inactive.                                                                                                                                                                |
| Glossiness                        | Scalar [0,1], 1                              | In specular-glossiness, evaluated perceptual roughness is `1 − glossiness × map.A`. Preserve the source expression when converting a gloss texture for another workflow.                                                                                                                        |
| Coat                              | Scalar [0,1], 0                              | Weight of a separate upper dielectric lobe. The coat map uses R. A physical layer accounts for light crossing the coat to reach the substrate.                                                                                                                                                  |
| Coat roughness                    | Scalar [0,1], 0                              | Perceptual roughness of the coat alone. The coat roughness map uses G.                                                                                                                                                                                                                          |
| Coat normal and scale             | Tangent direction, (0,0,1). Signed scalar, 1 | Independently mapped coat shading direction with the same XY scaling rule. A missing coat map uses the unperturbed coat frame.                                                                                                                                                                  |
| Sheen color                       | RGB [0,1], (0,0,0)                           | Color and weight of the grazing sheen lobe. Multiply by sheen RGB.                                                                                                                                                                                                                              |
| Sheen roughness                   | Scalar [0,1], 0                              | Width control for sheen. The sheen roughness map uses A.                                                                                                                                                                                                                                        |
| Anisotropy                        | Scalar [0,1], 0                              | Amount of elongated microfacet response. Map B modulates amount. Decode map RG from [0,1] to [-1,1] and normalize in the mapped tangent/bitangent plane. With no valid direction use +T and diagnose invalid bound input. With no map use +T and unit modulation.                               |
| Anisotropy rotation               | Angle in radians, 0                          | Rotate the direction from +T toward +B for positive angles in its signed chart. A rotated or mirrored binding uses the effective chart.                                                                                                                                                         |
| Iridescence                       | Scalar [0,1], 0                              | Blend weight between ordinary interface response and thin-film response. The iridescence map uses R.                                                                                                                                                                                            |
| Film IOR                          | Scalar ≥1, 1.3                               | Refractive index of the film.                                                                                                                                                                                                                                                                   |
| Film thickness at black and white | Two scalars ≥0 nm, 100 and 400               | Interpolate between endpoints by the film-thickness map's G. An unbound map uses the white endpoint. Zero physical thickness recovers the uncoated interface for this effect.                                                                                                                   |
| Transmission                      | Scalar [0,1], 0                              | Weight of the dielectric specular transmission branch. The transmission map uses R. Fresnel governs interface reflection and transmission independently of coverage.                                                                                                                            |
| Diffuse transmission and color    | Scalar [0,1], 0. RGB [0,1], (1,1,1)          | Redistribute the eligible diffuse share through the opposite hemisphere. Weight uses A and tint uses RGB.                                                                                                                                                                                       |
| Thickness                         | Scalar ≥0 mesh-space m, 0                    | Material thickness for the slab approximation, multiplied by thickness G. Declare how placement maps that thickness to a world distance. In the implicit volume convention a positive authored factor identifies a closed boundary. A traced volume uses distance along the actual ray segment. |
| Attenuation distance and color    | Scalar ≥0 world m, 0. RGB [0,1], (1,1,1)     | RGB transmittance after the named distance. Zero distance encodes no absorption. Apply Beer attenuation for actual or explicitly approximated traversal distance.                                                                                                                               |
| Dispersion                        | Scalar ≥0, 0                                 | Controls wavelength-dependent refraction. Zero disables dispersion. Identify the wavelength model or RGB approximation used by the reader.                                                                                                                                                      |
| Retroreflection                   | Scalar [0,1], 0                              | Weight for response concentrated back toward the source. The retroreflection map uses R.                                                                                                                                                                                                        |
| Scatter strength and color        | Scalar [0,1], 0. RGB [0,1], (1,1,1)          | Weight and albedo of the optional scattering extension. Strength uses A and color uses RGB. The reader declares the applicable thin-surface or volume model.                                                                                                                                    |
| Scatter anisotropy                | Scalar (-1,1), 0                             | Phase asymmetry for the scattering extension. Positive g is forward and zero is isotropic for the Henyey–Greenstein phase function.                                                                                                                                                             |

##### Geometry, media and fibers

| Property                                 | Type, range and default                                       | Meaning and combination                                                                                                                                                                                                                      |
|------------------------------------------|---------------------------------------------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Height and bump scale                    | Scalar height sample and signed metres per unit, 1 m per unit | Height is the linear height map's R. Zero is the default reference height. Use the transformed chart and the world-space surface metric to evaluate the perturbation. An unbound height map contributes zero.                                 |
| Displacement steps                       | Integer [0,6], 0                                              | Zero selects shading-only bump. For supported subdivided triangles each step splits a triangle into four. Displace in world metres along the declared displacement direction.                                                                |
| Recessed displacement                    | Boolean, false                                                | For actual subdivision only, clamp the filtered sample to h in [0,1]. For signed scale s, offset by s(h−1) when s is positive and sh otherwise. The top stays on the source mesh. Negative scale reverses the map.                              |
| Interface IOR                            | Scalar ≥0, 0                                                  | A positive value explicitly sets η_inside/η_outside. Zero selects the implicit IOR convention.                                                                                                                                               |
| Thin interface                           | Boolean, false                                                | An optical sheet uses a declared thin-interface law. It has no persistent interior segment.                                                                                                                                                  |
| Null interface                           | Boolean, false                                                | Continue across the oriented boundary and update medium state without a surface scattering event.                                                                                                                                            |
| Explicit boundary media                  | Boolean, false                                                | Enable independent inside and outside medium definitions. Preserve the side indicated by the outward geometric normal.                                                                                                                       |
| Inside and outside absorption            | Independent RGB coefficients ≥0 m⁻¹, both zero                | Absorption per unit world distance.                                                                                                                                                                                                          |
| Inside and outside scattering            | Independent RGB coefficients ≥0 m⁻¹, both zero                | Out-scattering per unit world distance. Their sum with the corresponding absorption must be finite.                                                                                                                                          |
| Inside and outside phase g               | Independent scalars (-1,1), both zero                         | Phase asymmetry in each medium, with positive g forward under the declared phase law.                                                                                                                                                        |
| Boundary density and absorption spectrum | Optional typed references, unbound                            | A nonnegative dimensionless local density scales coefficients along the world-distance integral. Spectral absorption has coefficients per metre with a declared wavelength basis and RGB conversion. Readers declare supported combinations. |
| Hair                                     | Boolean, false                                                | Select fiber scattering on eligible strand geometry. The hair model requires a strand frame and fiber IOR in [1,3]. Longitudinal angles use the plane perpendicular to the strand tangent. Azimuth rotates around the tangent.               |
| Hair absorption                          | RGB ≥0 per strand radius, (0.5447, 0.9061, 1.781)             | Absorption by the fiber interior.                                                                                                                                                                                                            |
| Hair βₘ and βₙ                           | Two scalars [0.01,1], 0.3 each                                | Longitudinal and azimuthal fiber roughness respectively.                                                                                                                                                                                     |
| Hair cuticle tilt                        | Angle [-90°,90°], 2°                                          | Fiber scale orientation. Convert to radians for evaluation.                                                                                                                                                                                  |

Bump changes the shading differential. For an oriented surface `P(u,v)`
with height `h` and unit normal `N`, differentiate `P + hN` in the
metric chart and orient the resulting normal consistently with `N`. Actual
displacement publishes changed geometry, conservative bounds, correspondence
and the applicable current and previous positions. Invalid charts and
unsupported displacement report the affected output and effective substitute.
Changing a shading-only input preserves geometric hit locations for the
same ray and geometry. It can [redirect later rays](#from-a-change-to-a-frame).

##### Layered paint and decals

Native masked paint evaluates bottom to top. Each linear red mask
interpolates substrate color, perceptual roughness and metallic in their
typed spaces. Apply vertex tint once per substrate, form each mapped normal
in a common frame and normalize after interpolating it. Weight zero preserves
the previous value, one selects the overlay. A degenerate normal mix keeps
the previous valid normal and exposes the substitution. Apply any paint tint
and roughness modifiers after the ordered blends. Coverage, coat, emission
and the optical boundary continue to come from the substrate. A decal has
separate receiver eligibility and stable layer order.
See [Decals](#decals) for projection and composition rules.

#### Procedural signals and evaluation domains

An expression port carries meaning as well as storage type. Linear RGB
reflectance, RGB luminance, RGB absorption, a position, a tangent direction,
a scalar and a discrete ID remain distinct even at equal channel counts.
Connections require compatible types, spaces, units and frequency or an
explicit conversion. Range validation applies to the evaluated output.
The Inspector presents exposed parameters and computed connections on one
definition. Replacing a connection is an explicit edit.

| Domain            | Declared inputs and constraints                                                                                                                                                            |
|-------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Asset or instance | Constants, exposed parameters, inherited bindings and explicit overrides. May fold independent expressions into a stored value.                                                            |
| Observation       | Explicit time in seconds, weather or other named Scene values, stable identity and seeds. Freeze a coherent snapshot for a replay or accumulation.                                         |
| Surface point     | The requested pose, position space, chart, geometric or upstream shading frame, facing and interpolated attributes. UV-independent producers can evaluate without a UV set.                |
| Footprint         | Derivatives or a declared alternative over the same signal domain. For an affine map `q = Ap + b`, transform derivatives with `A` only. Unknown footprint and zero footprint are distinct. |
| Direction or view | Only the explicitly supplied ray, light direction or view projection. A secondary query with no screen projection cannot evaluate an implicit screen-space read.                           |
| Displacement      | Inputs available before visibility, conservative amplitude or bounds, and an evaluation rule for motion. Disallow dependencies on the final displaced hit or a later screen pass.          |

A material signal graph has acyclic dependencies among its outputs. Validate
type, unit, space, required context and stage before publication. Keep failed
edits atomic. Report unavailable inputs and keep independently evaluable
outputs. A nonlinear map needs local derivatives or a declared approximation.
For noise, seams or other discontinuities declare the filter's support and
the seed scope. For triplanar projections declare axes, signs, normalized
blend weights and the common frame used for normals. Derive weights from
an upstream normal so a mapped normal cannot depend on itself.

The existing author-time graph reads the resolved pre-edit material, combines
constants and parameters, and writes one validated value. It makes no
persistent procedural connection. Graph interchange, compiled execution,
node inventory and live Scene bindings remain open. A baked output's revision
depends on the producer, inputs, mapping, time and seed where relevant, and
the filtering and precision of the bake.

#### From source to a shaded sample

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

#### Texture and material ownership

A **texture asset** holds image content and authored interpretation defaults.
A **texture binding** says how a particular material signal uses that content.
The surface's **material binding** selects the material or material instance
for a section.
An **image** can also be generated or rendered without a persistent asset.

| Owner                      | Responsibility                                                                                                                                         |
|----------------------------|--------------------------------------------------------------------------------------------------------------------------------------------------------|
| Importer                   | Preserve the image payload and translate the source format's channel, coordinate and sampler conventions.                                              |
| TajsMaterials              | Define signal meaning, binding overrides, required filtering and how evaluated values determine coverage, emission and scattering.                     |
| Texture processing         | Build and validate mip levels, channel layouts and encoded products for the requested interpretation. Serve non-material consumers such as UI as well. |
| Texture streaming          | Translate reader demand into level or tile requests and expose ready levels under shared admission and retirement rules.                               |
| Visibility or ray provider | Supply the hit, coordinates and available footprint information for the sample.                                                                        |
| TajsLighting               | Use the evaluated material response when estimating contributions.                                                                                     |

For a roughness map, the texture sampler returns a filtered value. The
material defines how that value changes the scattering lobe. The lighting
method chooses which incident directions to evaluate and how to weight them.

##### Source, product and binding

The texture asset preserves the encoded image payload, source identity and authored
defaults. Decode into a declared extent, orientation, channel layout, transfer,
range and alpha association. Native 2D texel addresses increase right and down
from the top left. Apply source orientation and swizzles once during translation.
Check sizes, offsets, overflow and decode bounds before allocating or reading.

A cooked product is immutable. Its identity includes input content and
dependencies, effective interpretation, channel layout, extent, mip generation
and filter, codec and quality, and builder version. Include a cutoff, sampler
setting or other binding input in the cook key when changing it changes the
product. Two bindings can share bytes while choosing different UV mappings, or
can need separate products when one reads RGB as color and the other as data.
Keep source packaging, project compression and GPU encoding identifiable.

A runtime binding selects a product, UV chart, transform, U and V address
modes, minification, magnification and mip filters, and channel interpretation.
Resolve inherited values and overrides before checking compatibility. Texture
reimport changes derived products as required and preserves explicit overrides.
Native defaults select UV0, identity transform, repeat on both axes and linear
minification, magnification and mip filtering.

#### Texture processing

The Texture Editor should answer three separate questions. What came in?
What did the cook change? What did this reader sample? Show source and
derived dimensions, channels, transfer, orientation, dynamic range, mip
chain, encoding, byte counts and per-use overrides. Let the author compare
a chosen level with a lossless control, isolate a channel and inspect
numeric values and error at a texel.

1. **Acquire.** Retain the encoded image payload, source identity and metadata.
   Validate dimensions, ranges, byte counts and decode limits before
   allocation. Decode in bounded working memory. Keep source packaging,
   project storage compression and GPU sampling format separate.
2. **Interpret.** Collect actual binding requirements, including instances
   and other uses such as UI, height fields or a sky. Suggest defaults for
   loose images and expose uncertainty. A filename cannot settle ambiguous
   channel meaning, transfer or tangent orientation.
3. **Filter.** Choose the resolution limit, reconstruction and mip rule for
   each compatible use. Preserve authored mip chains when suitable and
   report replacements. Include odd edges. Handle alpha association during
   filtering and specify the cutoff when preserving coverage. Keep the
   source available at its original resolution.
4. **Pack and encode.** Combine compatible channels where useful. Verify
   the decoded result against the intended signals. Automatic policy can
   choose a block format, a higher precision representation or an
   uncompressed product. Show loss, memory savings and the reason for
   the choice. Never silently clamp HDR, discard a needed sign or apply a
   color transform to a data channel.
5. **Publish.** Include interpretation, layout, filtering, dimensions,
   codec, quality and builder versions in product identity. Rebuild only
   affected products after reimport or a binding edit. Keep the old product
   alive for its readers and identify any delayed replacement.

For example, one image may carry linear occlusion, roughness and metallic
in separate channels. Another source may supply gloss requiring inversion.
Expose those mappings as editable expressions. A packed GPU layout can
change while the original channels, factors and asset references remain
inspectable. A new use with different UVs or filtering can require separate
sampling or a separate product. Changing a material must never rewrite
a shared source image to suit that one use.

**Check.** Bind one image as color and as linear data. Compare independent
ramps, an odd-sized edge and a signed normal against known input values.
Change only a cutout threshold. Identify which mips or coverage products
were rebuilt, what survived packing and which overrides remain. Compare
the [current automatic formats](ARCHITECTURE.md#geometry-and-texture-processing)
with uncompressed controls before adopting a policy.

##### Mip products and packing

Generate a chain by replacing each dimension `N` with `max(1,floor(N/2))`
until `1×1`. A dimension cap drops leading levels after filtering to the
desired extent. With mip generation disabled, keep only the first level that
meets the cap. A dimension cap changes the cooked base extent and leaves
original pixels available. Preserve compatible authored chains or report the
replacement. The current material 2D cook generates from the decoded base
level of sources such as DDS and KTX2.

For the area-box control from width `W` to `w` and height `H` to `h`, destination
texel `(x,y)` covers `[x W/w,(x+1) W/w) × [y H/h,(y+1) H/h)` in source texel
edge coordinates. Weight source texels by intersection area and divide by
`(W/w)(H/h)`. This includes fractional overlaps at odd edges. Build each next
level from the previous uncompressed level. Filter color in linear light and
for sRGB storage encode linear value `l` as `12.92 l` if `l <= 0.0031308` and
`1.055 l^(1/2.4) - 0.055` otherwise. Filter linear data componentwise. Account
for per-level UNORM rounding and compare against a float control to isolate
quantization. Record the source, filter, precision and encoder used.

Declare alpha association in the filter. When the intended signal is
alpha-weighted color, average `(aC,a)` and divide RGB by the averaged alpha
only if storing straight color with nonzero averaged alpha. Declare RGB for
the zero-alpha case. The current RGBA8 component box averages straight RGB
and alpha independently. A `2×1` alpha row `[0,1]` with cutoff `0.4` has one
covered texel, while its `1×1` box mip averages to `0.5` before rounding and
covers its whole footprint. A future coverage-specific mip product must
specify its cutoff, reference footprint and error criterion.

Pack fields only when UV chart, transform, sampler, available levels and
filtering and precision requirements are compatible. Evaluate the channel
recipe on the decoded inputs and preserve their authored references. The
current combined metallic-roughness recipe accepts equal extents and matching
mip and dimension settings, selects RGBA channels or constant one with optional
roughness inversion, and stores `(1,roughness,metallic,1)` in linear RGBA8
before optional block encoding. A distinct recipe or dependency revision must
invalidate the derived data. Compare packed samples with separate channel reads.

Choose storage that retains the required range, sign and channels. BC4 stores
linear R. BC5 stores two linear channels and has separate bindings for normal
XY and for the roughness/metallic pair remapped to G/B. BC3 supplies a separate
alpha block for coverage color. BC7 can hold RGBA. Automatic selection and
dimension restrictions are described in [Architecture](ARCHITECTURE.md#geometry-and-texture-processing).
4×4 block formats use `ceil(W/4)` blocks per row and `ceil(H/4)` block rows,
including levels smaller than one block. Record payload and physical residency
independently when padding, mapping granularity or shared backing affects cost.
Compare each decoded block format with the same uncompressed mip levels.
For normals, compare signed XYZ, uncompressed XY with reconstructed Z
and the encoded product under the same filter. Separate loss of Z from
block compression. A nonnegative Z is insufficient. At unit strength the
vector `(0.3,0,0.4)` normalizes to `(0.6,0,0.8)`. Keeping its raw XY and
reconstructing positive unit Z gives about `(0.3,0,0.954)`. State the
hemisphere, normalization stage and treatment of length lost to filtering.
Check both base and layer normals against the intended shading.

#### Texture streaming

**Whole mip streaming** requests complete levels of a cooked product.
Choose desired detail from projected use, sampling footprints, relevant
off-screen readers and explicit inspection or capture needs. Prioritize a
usable coarse range before refinement where the consumer allows it. Count
a mip as available only after upload and publication. Constrain sampling,
including trilinear neighbors, to the usable range.

Show desired, admitted, resident and actually sampled detail separately.
Distinguish a source resolution limit from a missing mip and an intentional
sampling bias. A stable color fallback may be unacceptable for cutout
coverage, displacement or a measurement. Let the reader demand a minimum
or decline the substitute. Merge compatible demand across views and keep
needed detail when a distant reader closes.

**Direction.** Combine CPU prediction for first use or camera cuts, GPU
cluster projection for early estimates and sampling feedback for actual
use. A [secondary hit](#streamed-ray-queries) supplies its own footprint
or declares it unknown. A reflected ray can magnify a distant surface.
Treating an unknown footprint as zero or copying the primary pixel's
derivatives can select the wrong detail. Use a qualified estimate, an
explicit conservative lookup or report the requirement unmet.

Determine desired detail in the full cooked product's coordinates **before**
clamping to the resident range. If a sample wants product levels 1 and 2
but only levels 3 through 8 are ready, an allowed coarse lookup can read
level 3. Preserve the demand for the missing levels. Recording only the
clamped lookup would prevent refinement. A fully resident chain still
uses the declared filter and footprint.

Scope a complete-product requirement to its dependent uses. When coverage
and shading share backing, the stricter requirement may govern that
product. Other products retain their own policies. Qualify narrower demand
against off-screen hits before relaxing a conservative policy. Chart
metadata, ray cones, differentials and feedback granularity remain open.

##### Residency

A resident whole-mip view publishes a contiguous suffix `[b,L]` of a named
cooked product revision. View level zero refers to product level `b`.
Constrain both samples of a mip blend to the published range. Record desired,
admitted, initialized and sampled levels separately. A cap, a coarse resident
view, the sampler's footprint and a failed lookup are distinct results.

Merge compatible demand at the finest required level across readers. A view
leaving releases its claim. Publish a replacement only after its complete
initialization, transfer completion and current-generation check. Keep old
backing through its last reader and GPU use. Charge the peak with both
generations in flight, counting shared backing once. A pending upload cannot
advance the sampled range. A reader that needs exact coverage or pinned detail
uses the required level or reports the unmet requirement. An allowed coarser
substitute must be identified. Sparse backing for whole levels still obeys
this contract. [Virtual texturing](#streaming-virtual-texturing)
extends demand and validity to tiles.

##### Streaming virtual texturing

**Direction.** Streaming virtual texturing (SVT) allows a reader to request
tiles within a mip. Use it where access is localized enough to justify
the extra addressing, borders, feedback and cache costs. Compare against
whole mips on the same asset. Both expose the same signal and sampler
meaning. A binding can choose either product when compatible.

- Cook independently retrievable tiles, including the data needed to
  reconstruct filtered edges. Address them by product version, mip and
  tile coordinates. Keep a safe coarse representation for admitted readers
  that permit one.
- Gather demand from actual or predicted footprints. Cover address modes,
  seams, anisotropic extent and both sampled levels. Use borders, neighbor
  access or a declared filter fallback. A missing neighbor must never
  expose bytes from another tile.
- Validate a tile's content and generation before exposing its mapping.
  While it is missing, sample a permitted coarser mapping or report the
  unmet requirement. Delayed feedback, overflow and eviction can delay
  detail. Protect every mapping and physical slot through its last use.
- Measure useful texels, border overhead, page tables, physical pools,
  upload traffic, tile faults, repeated evictions and time to stable detail.
  Include cold and oscillating routes. A sparse allocation alone does
  not demonstrate useful streaming.

A runtime cache of newly computed terrain shading would need its own
producer and edit invalidation. SVT here streams cooked content. Virtual
shadow maps instead render light-space occluders into pages.

**Check.** Pan obliquely across a repeating masked tile boundary. Deny a
neighbor, replace the source while a request is pending and move a second
view away. Inspect seams, mask acceptance, mip transitions and backing.
Repeat with fully resident uncompressed data.

#### Sampling and interpretation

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

##### Addressing and reconstruction

Reconstruct the selected UV chart at the hit. With offset `o`, rotation `R`
about the UV origin and diagonal scale `S`, sample `q = o + R S uv`. For
angle `t` in radians the rows of `R` are `(cos(t),-sin(t))` and `(sin(t),cos(t))`.
Transform derivatives with `R S` and leave them unwrapped. For a level with
extent `(W,H)`, texel `(i,j)` is centered at `((i+0.5)/W, (j+0.5)/H)`.

Address each integer tap independently on each axis. For positive extent `N`,
use `mod(i,n) = i - n floor(i/n)` for negative as well as positive indices.

| Address mode | Index used for a tap at `i`                                  |
|--------------|--------------------------------------------------------------|
| Repeat       | `mod(i,N)`                                                   |
| Clamp        | `clamp(i,0,N-1)`                                             |
| Mirror       | Let `r = mod(i,2N)`. Use `r` if `r < N`, otherwise `2N-1-r`. |

- **Nearest** fetches `(floor(q.x W), floor(q.y H))` before addressing.
  For shader parity, multiply in binary32 before taking the floor.
  For example, `0.7f × 10` rounds to 7. Promoting the coordinate to binary64
  before multiplying would select row 6.
- **Linear** sets `p = q * (W,H) - (0.5,0.5)`, `i = floor(p)` and `f = p-i`.
  Fetch `T00`, `T10`, `T01` and `T11` at offsets `(0,0)`, `(1,0)`, `(0,1)`
  and `(1,1)` from `i`. The value is
  `lerp(lerp(T00,T10,f.x), lerp(T01,T11,f.x), f.y)`, where
  `lerp(a,b,t) = (1-t)a + tb`. Apply transfer decoding to taps before filtering.

For isotropic gradient sampling, let `D = (W,H)` at **cooked product level
zero** and let `dx,dy` be the transformed UV gradients. Compute
`rho² = max(dot(D*dx,D*dx), dot(D*dy,D*dy))` and
`lambda = 0.5 log2(max(rho²,1e-20))`. Use magnification at level zero when
`lambda <= 0`, except when magnification is linear, minification is nearest
and a mip filter is enabled, in which case the crossover is `0.5`.
Otherwise use minification. With no mip filter request product level zero.

Keep the chosen filter and the unclamped demand. For an allowed lookup
in a [resident suffix](#residency) `[b,L]`, clamp the requested level to
that range. For nearest mip selection round the clamped level with
`floor(level + 0.5)`. For linear mip selection blend its enclosing levels
by the fractional part. Map product level `i` to view level `i − b` and
resolve taps at that level's actual extent. Report any substitution.

**Check.** For widths `129, 64, 32, …` and a horizontal UV gradient of
`0.022` per pixel with no other variation, `lambda ≈ 1.505` selects
product mip 2 with nearest mip filtering. Removing only mip 0 must still
select mip 2. Recomputing from width 64 gives `0.494` and incorrectly
selects product mip 1. A [view-relative estimate](ARCHITECTURE.md#lighting-contributions)
needs separate qualification.

An explicit base-level lookup uses the magnification filter on the named
representation. Record the footprint source and actual level or levels.
Raster derivatives, visibility reconstruction and ray estimates can describe
different footprints. A reader without a valid gradient must declare its
fallback and report the resulting approximation. See the [current ray
sampling policy](ARCHITECTURE.md#lighting-contributions).
Terrain heightfields with endpoint grids have their own sampling domain.

##### Value interpretation and coverage

For UNORM8, divide codes by 255. For an sRGB color channel with normalized code
`s`, decode to linear light as `s/12.92` for `s <= 0.04045` and
`((s+0.055)/1.055)^2.4` otherwise. Alpha and scalar data are linear. Decode
color transfer once per stored value before weighting. Compare colors in the
[working space](#light-and-color) of scene-linear Rec.709 RGB with D65 white.
Preserve finite signed and HDR values in float inputs where the signal permits.

- **Cutout.** For the native deterministic mask, read base-color alpha with
  the binding's UV chart, transform, address modes and magnification filter at
  cooked product level zero. Apply the [material coverage rules](#coverage-before-shading).
  Participating raster, shadow and ray queries need that level for this
  control. Level zero of a resident suffix starting at mip 3 reads product
  mip 3 and cannot substitute for the control.
- **Editor source picking.** For an RGBA8 source lookup use the same address
  and reconstruction rules at decoded source level zero. With a `2×1` alpha
  row `[0,1]`, `u = 0.49`, unit opacity and cutoff `0.4`, nearest reads `0`
  and rejects, while linear reads `0.48` and accepts. Source-space picking can
  differ from cooked coverage after encoding or a resolution cap. Compare
  each reader with the product it actually sampled.
- **Normals.** For a UNORM tangent map, map stored components by `2s-1`.
  Keep signed Z in the three-component representation. A declared positive-Z
  XY product reconstructs `z = sqrt(max(0,1-x²-y²))` after texture filtering.
  Apply normal strength to XY, then transform with the tangent frame and
  normalize. Derive frame handedness from the chart and its transform. Fall
  back to the unperturbed shading normal if the mapped length squared is
  nonfinite or at most `1e-12`. Use the original hit and geometric normal for
  geometric queries.
- **Controls.** Sample scalar channels in their declared encoding and order.
  Roughness and metallic read G and B from the combined product, occlusion
  reads R, and a gloss-to-roughness recipe uses `1-gloss`. A material applies
  its field factors and ranges to these values. Compare the scattering
  response against a separate footprint-integrated shading control.

#### Coverage before shading

- Evaluate the candidate's actual posed or displaced geometry, section and
  oriented side. Reject a disallowed back face. Preserve the original
  geometric orientation for medium transitions. A null optical interface can
  be invisible to camera shading while remaining a required transport event.
- Effective alpha is `opacity × vertexAlpha × mapAlpha`, with valid inputs
  in [0,1]. For a positive cutoff accept exactly when `alpha ≥ cutoff`.
  Rejected coverage lets the search continue. An opaque material with mask
  and blend disabled accepts independently of alpha.
- The deterministic mask control uses the agreed base-level texture, selected
  UV set and authored **magnification** filter. Apply the
  [texture sampling rules](#addressing-and-reconstruction).
  Readers claiming the control must agree on the sampled representation,
  alpha inputs and filter.
- Blend uses straight alpha on the accepted surface. Over a resolved
  background, the scene-linear color is
  `alpha × surfaceColor + (1 − alpha) × backgroundColor`.
  Ordered compositing resolves overlapping layers in a declared order.
  For stochastic coverage over a uniform sample `u ∈ [0,1)`, accept when
  `u < alpha`. Report the generator, seed, sample dimensions and policy.
  Optical transmission is evaluated by transport after geometric acceptance.
- A stochastic estimate of ordered blending counts alpha once. Preserve
  the required joint probabilities across layers and the same decision
  when replaying a fixed sample after a physical row move. Two black,
  non-transmitting layers at half opacity over white should leave one
  quarter of the background on average. Reusing the same uniform draw
  for both leaves half. If both cutoff and blend are requested, declare
  how they compose or reject that combination.
- Texture mips that preserve projected coverage can change individual
  decisions. Quantify ambiguity or refine near exact decision boundaries.
  Missing coverage data is incomplete unless a declared substitute can meet
  the reader's requirement. A match between two consumers of one shader
  cannot establish correctness.

#### Scattering and transport boundary

Use unit directions `v` and `l` pointing away from the hit toward the
previous and next vertices. The geometric normal defines the side and
separates reflection from transmission. The oriented shading frame
parameterizes the lobes. Compare a bare BSDF with a bare BSDF, in sr⁻¹ for
continuous scattering. Label cosine-weighted values and apply the projected
cosine only once. Visibility, self-intersection handling, emission and
exposure have separate contracts.

- **Diffuse control.** The Lambertian reference is `f = ρ/π` in its
  hemisphere. The cosine sampling density is `|n·l|/π` per steradian.
  With the other lobes disabled its projected integral is `ρ`.
  [PBRT diffuse reflection](https://pbr-book.org/4ed/Reflection_Models/Diffuse_Reflection)
- **GGX control.** Perceptual roughness `r` maps to slope width
  `α = r²`. For `r > 0` and `h = normalize(v + l)`,
  `D = α² / (π [1 + (n·h)²(α² − 1)]²)`. For height-correlated Smith
  masking use `G₂ = 1/(1 + Λ(v) + Λ(l))`, where
  `Λ(w) = (sqrt(1 + α² tan² θ_w) − 1)/2`.
  Reflection is `F D G₂ / (4 |n·v| |n·l|)` on its valid hemisphere.
  Check sharp lobes without cancellation near `n·h = 1`. The ideal
  zero-width limit is a delta. A finite width floor is explicit regularization.
  [PBRT microfacet theory](https://pbr-book.org/4ed/Reflection_Models/Roughness_Using_Microfacet_Theory)
- **Fresnel and transmission.** An untinted dielectric has normal-incidence
  `F₀ = ((η_t − η_i)/(η_t + η_i))²`. The reflected fraction is zero
  for matched indices and one under total internal reflection. Snell's law
  gives `sin θ_t = (η_i/η_t) sin θ_i`. For real transmitted cosine
  `c_t` and incident cosine `c_i`, the unpolarized reference is
  `F = (r_s² + r_p²)/2`, with
  `r_s = (η_i c_i − η_t c_t)/(η_i c_i + η_t c_t)` and
  `r_p = (η_t c_i − η_i c_t)/(η_t c_i + η_i c_t)`.
  Let `F_rgb` be the reflected fraction after the interface's specular
  tint and strength. A lossless specular split leaves `1 − F_rgb` per
  channel before transmission tint, absorption and transport factors.
  Apply this to smooth and rough interfaces, including screen and
  environment approximations. A scalar event probability must preserve
  both events whenever any channel needs them. The native diffuse
  substrate instead reserves `1 − max(F_rgb)` per modeled crossing.
  The specular-glossiness workflow uses `1 − max(F₀)` once.
  A Schlick reflection fit with
  declared `F₀` and `F₉₀` uses `F₀ + (F₉₀ − F₀)(1 − cos θ)⁵`.
  Rough dielectric refraction needs its own half-vector and solid-angle
  Jacobian. In the radiance convention of the cited control, crossing from
  `η_i` to `η_t` in sampling adds the factor `(η_i/η_t)²` relative
  to the corresponding importance weight. Track the entered or exited
  medium even for a two-sided material.
  [Walter et al.](https://www.cs.cornell.edu/~srm/publications/EGSR07-btdf.html)
  · [PBRT dielectric BSDF](https://pbr-book.org/4ed/Reflection_Models/Dielectric_BSDF)
- **Attenuation.** Given color `C` at positive distance `d₀`, Beer
  transmittance over `d > 0` is `C^(d/d₀)` per channel. Zero travel or
  disabled absorption returns one. A black channel transmits zero at any
  positive travel with absorption enabled. Homogeneous participating media
  use `exp(−(σ_a + σ_s)d)` for the unscattered contribution. Add
  in-scattering and emission through their own terms.
  [PBRT transmittance](https://pbr-book.org/4ed/Volume_Scattering/Transmittance)

For an anisotropic GGX control with positive slope widths `α_x, α_y`,
use `D = 1/(πα_xα_y [(h_x/α_x)² + (h_y/α_y)² + h_z²]²)` in its
oriented frame. Equal widths recover the isotropic response. A reader
reports the width mapping it applies to the authored anisotropy amount.
Test a ninety-degree turn by swapping its principal axes. For fibers,
resolve the strand frame before testing longitudinal and azimuthal
scattering. [PBRT microfacet theory](https://pbr-book.org/4ed/Reflection_Models/Roughness_Using_Microfacet_Theory)
· [PBRT hair scattering](https://pbr-book.org/4ed/Reflection_Models/Scattering_from_Hair)

For sampling, return event type, direction, weight and the appropriate
measure. For continuous mixtures the total density at a direction is the
sum of each proposal density times its selection probability. A sampled
reflection half-vector converts to directional density by division by
`4 |v·h|`. Delta events keep their probability mass separate. Test sampling
against evaluation with independent integration. Test energy balance,
reciprocity in the declared measure and hemisphere leakage. A single-lobe
limit cannot qualify the energy behavior of the whole layered model.

#### Decals

A **decal** applies a material layer to selected receiving surfaces. Place
a road marking, a painted number or a damp patch. Choose a material,
extent, projection frame, receiver filter, angle and depth limits, affected
channels, blend weights and order. Preview the volume and actual receivers.
Select the decal for editing or inspect the underlying object separately.

**Direction.** Support projected decals and authored mesh overlays. A
projector maps a point on a receiver into the decal's local coordinates.
Restrict it to eligible surfaces so a sign cannot paint through a thin wall
onto the next room by accident. A mesh overlay has authored geometry and
UVs. Preserve its placement, depth and material intent on import. Do not
infer a projector solely from a transparent material or file name.

Start with shading changes to base color, roughness and normals. Combine
color in linear light and normals in a defined common frame. Keep the
underlying value for untouched channels. Define order with an authored
priority and stable tie rule across overlapping placements. A decal mask
weights the edit. Punching a hole in the receiver or changing its silhouette
requires explicit coverage or geometry support.

Evaluate eligible layers at the receiver before the affected lighting
terms. A ray hitting a painted wall should be able to recover the same
paint outside the camera view. Identify any camera-only approximation in
reflections, GI and captures. Moving a decal invalidates both footprints,
dependent shading and lighting. Shading-only paint leaves geometric blockers
unchanged.

#### Surface support by reader

| Surface                                    | Camera and selection                                                                                              | Shadows, rays and indirect lighting                                                          |
|--------------------------------------------|-------------------------------------------------------------------------------------------------------------------|----------------------------------------------------------------------------------------------|
| Opaque wall with paint                     | Resolve the wall hit and ordered layers. Preserve both editing targets.                                           | Apply paint to response at the hit. Keep opaque blocking.                                    |
| Masked leaf or grass                       | Reject absent samples. A visible-surface pick uses the agreed mask and sample.                                    | Continue through gaps. Declare differences in footprint, pose or coverage.                   |
| Glass pane                                 | Identify the boundary and any layers behind it needed for the requested result. State which layer a pick selects. | Distinguish transmission, absorption and refraction from a cutout. Report unsupported paths. |
| Displaced or skinned surface               | Use the evaluated pose and disclose approximations in picking or motion.                                          | Supply matching bounds, deformation and acceleration or an identified substitute.            |
| Hair, lines, points or specialized volumes | Preserve source class and describe any conversion.                                                                | Declare support per query. Missing support cannot certify empty space.                       |

These are requirements for a provider claiming the corresponding support.
Show unsupported combinations in planning, tools and captures. Inspect
a streamed leaf in front of glass and a painted wall to locate the first
difference between a camera sample, a pick and a secondary hit.

#### What changes invalidate

| Change                                    | Reconsider                                                               | Preserve when still valid                         |
|-------------------------------------------|--------------------------------------------------------------------------|---------------------------------------------------|
| Placement, topology, pose or displacement | Old and new bounds, correspondence, camera hits, ray structures, casters, motion and dependent lighting | Unaffected placements and immutable source data |
| Shading normal or roughness alone | Scattering, directions and weights of subsequent rays, texture demand, indirect response and history | Geometry and acceptance along an identical prescribed segment |
| Mask, cutoff, UV or opacity mapping | Dependent products, candidate acceptance, cached misses, revealed layers, shadows and indirect paths | Positions unless also used for displacement, compatible products |
| Emission or light sampling change | Affected light distributions, path weights, direct and indirect estimates, accumulation and exposure | Fixed geometric tests with unchanged endpoints and coverage |
| Geometry page or mip arrival | Which readers adopt the detail, changed hits or samples, their dependents and temporal confidence | Authored identity, readers retaining their versions and results with unchanged effective inputs |
| View, origin or camera cut | Visibility, reprojection, secondary queries, demand and pressure on shared capacity | Independent cameras, compatible histories and fixed queries |

A change in draw order or address can require new indices and descriptors.
Preserve the resolved signal uses and unaffected texture products. Conversely,
a new sampler or UV transform can change coverage and demand even when the
image bytes and resource address stay the same.

A signal used for displacement or coverage carries those dependencies even if
it also supplies shading. The name of a texture slot alone cannot determine
the affected work.

#### Material qualification and open choices

| Reference control  | Required comparison                                                                                                                                                                                                                                                                                                                                                                                                                                  |
|--------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Typed producers    | Compare a constant 0.25, a resolved override, 0.5 × 0.5 and a linear float image filled with 0.25. An 8-bit code 64 yields 64/255 and carries its own quantization error.                                                                                                                                                                                                                                                                            |
| Coverage           | Compute addressed integer texels and filtered alpha independently. With a two-texel ramp (0, 1), clamp and nearest, an offset of 0.25 moves UV 0.25 to the exact boundary at 0.5 and selects alpha 1. An effective alpha of 0.5 passes cutoff 0.5. Include values on both sides of cutoff, cutoff zero, clockwise and mirrored placement, missing UV, and a visible-surface pick through a hole. Compare coverage and winning identity before color. |
| Frame and height   | Use a mirrored chart and the signed directions `(0.6,0,±0.8)`. Test a metric ramp `h = 0.25x` with expected planar normal proportional to `(-0.25,0,1)`. Check actual displacement, bounds and hits separately.                                                                                                                                                                                                                                      |
| Surface scattering | Integrate the bare reference lobes with independent high-precision quadrature. Test roughness limits, grazing, anisotropy directions, IOR 1, equal media, normal incidence and total internal reflection. Verify simulated samples against the same integrals and masses.                                                                                                                                                                            |
| Emission and media | Compare scene-linear Y before exposure, Beer at zero and the attenuation distance, multiplicativity over adjacent segments and oriented boundary crossings.                                                                                                                                                                                                                                                                                          |

Pin source and pose, material revision, seed, views, effective channels,
footprints, sampled representation and approximation status. Set units,
tolerances and stochastic confidence before comparison. Use analytic or
independently implemented controls before using imported scenes as stress
cases. Agreement of consumers that share an evaluator establishes consistency.
[Design qualification](#qualification) defines evidence scope.

Finite roughness floors, single-scattering energy loss, the RGB thin-film fit,
table-based sheen, slab thickness, spectral-to-RGB conversion and directional
environment lookups need error claims scoped to the path and configuration.
Full layered energy compensation, advanced lobe laws, runtime graph format,
ray footprints and coverage policies beyond the baseline remain open until
qualified for their intended readers.

#### Texture qualification

Use independent texel and footprint controls with named source revisions,
layouts, bindings, sampled levels, output space and tolerances. Include exact
texel centers, boundaries and negative UVs under all three address modes.
Use independent channel ramps and an odd-edge impulse. Measure threshold
flips and lost or gained samples alongside alpha error. Test depth, shadow,
ray and picker masks with matched inputs and known exposed geometry behind the
cutout. Exercise negative-Z and opposing normals, mirrored charts, moving
subpixel highlights and signed HDR. For lossy formats report worst cases and
error distributions together with decoded and resident bytes. Run residency
checks with two views, blocked promotion and replacement during a reader's
use. Capture the old and new ranges and every attachment's observed revision.

The repository includes [mip and transfer controls](../tests/native/assets/l0_texture.cpp),
[texture sampling probes](../tests/native/renderer/texture_sampling.cpp),
[coverage checks](../tests/native/renderer/material_coverage.cpp),
[viewport picking checks](../tests/native/editor/viewport_picking.cpp) and
[streaming checks](../tests/native/renderer/textured_scene.cpp). Compare
sampling of identical data before measuring encoding, then measure the
shaded result separately. Use the same geometry and footprint for that
comparison. General ray footprints, coverage mip policy, alpha-weighted
cooking, and normal filtering that models subpixel shading remain open. No
single error limit is established for every signal, device and reader.

### TajsLighting

**TajsLighting** defines which light contributes to a pixel and how to
count each contribution once. **TajsGI** groups the indirect contributions.
**TajsShadows** answers how much light gets through on a connection.
**TajsPT** can integrate many contributions together in one calculation.

Keep the contribution, method and implementation visible in diagnostics.
For example, a direct light sample requires visibility. TajsShadows can
choose a composition that consults a map and refines uncertain samples with
TajsRT. Report which technique answered and what the other stage contributed.
The map lookup and ray test can share one pass or run in separate passes.

Consider a lamp with a point light beside a red wall and a glossy white floor.

| What the floor shows                                | How TajsLighting accounts for it                                          |
|-----------------------------------------------------|---------------------------------------------------------------------------|
| Light from the lamp reaching the floor directly     | Direct diffuse and direct specular, including the highlight from the lamp |
| A shadow cast by a chair between the lamp and floor | TajsShadows determines how much of that direct light reaches the floor    |
| A soft red tint from light bouncing off the wall    | TajsGI · indirect diffuse                                                 |
| A glossy image of the lit wall                      | TajsGI · indirect specular                                                |

These names describe the result independently of the method. If TajsPT
already includes the reflected wall, adding a separate reflection estimate
for those paths would count its light twice. TajsRenderer schedules the work.
TajsMaterials defines the surface response. TajsGeometry and TajsRT supply
geometry and queries.

#### Composing techniques

Start with the result the user wants to study, such as indirect diffuse
lighting. Several techniques may contribute to a single estimate. One can
choose where to sample, another can trace those samples, and a third can
reuse previous work. They can all be active at once. A fallback is just one
possible relationship.

| Relationship | What the composition must explain                                                       |
|--------------|-----------------------------------------------------------------------------------------|
| Stages       | What each stage produces and how the next stage uses it                                 |
| Shared work  | Which consumers can reuse a query, sample or cache entry and when it expires            |
| Partition    | Which regions, directions, distances or paths each technique covers                     |
| Refinement   | Which uncertain answers merit more work and how the refined answer replaces the old one |
| Combination  | How overlapping estimates are weighted so the same light is counted once                |
| Fallback     | What constitutes a missing answer and what can supply it                                |

Define supported combinations in code and expose meaningful controls in the
editor. Let the user switch individual techniques on and off, inspect their
intermediate results and compare cost and error against the same baseline.
Show dependencies and the effective composition. If removing a stage leaves
no valid input for another, explain the consequence or reject the combination.
Preserve work still needed by another reader.

Give each enabled contribution one owner in the final sum. Several
estimators can cooperate within that owner. TajsPT can own a group of terms
and report a breakdown without a second estimate or a pass per term.

**Check a proposed split.** Let a surface estimator supply direct light
and TajsPT supply indirect light. Show where each estimate is produced
and consumed, which paths each includes and how they combine for the same
observation. A bounce can still need to sample an emitter after the first
hit. Excluding direct light at the camera must preserve that indirect path.
Check for missing and repeated paths with the lamp and red wall. A valid
partition still needs a provider for each part and a way to compose their
results. The [current planner](ARCHITECTURE.md#supported-rendering-combinations)
assigns the full set to one evaluator.

#### Light transport

Share physical definitions across rendering purposes. A surface scattering
function (BSDF) must agree with its sampling rule and probability density.
Declare the integration measure, sample domain, weighting and termination.
Count projected cosine, visibility, emission and each light path once.
Geometric orientation separates reflection and transmission. Define medium
entry, exit, extinction and transmittance for supported boundaries.

**Camera contributions.** Classify a path at its first scattering event.
A null crossing or pure attenuation preserves the camera classification.
A ray that reaches the sky after scattering in fog supplies light to the
fog. Hiding the background must leave that illumination available.
Use these TajsEngine controls regardless of how the light was sampled.

| Contribution | What the switch controls |
|---|---|
| Visible emission | Self-emission seen directly by the camera. Preserve unlit base color and the emitter's availability to other receivers. |
| Direct diffuse and direct specular | The diffuse and specular shares of reflected analytic lighting at this receiver. Include each light's visibility and the projected cosine once. |
| [Indirect diffuse and indirect specular](#tajsgi) | Remaining reflected light classified by the receiving lobe, including incident environment, reflected mesh emission and later bounces. |
| Transmission | Light crossing to the opposite side by diffuse or specular transmission, including the applicable interface response and material absorption. |
| Visible background | Radiance seen on a camera miss before any scattering. Control [incident environment lighting](#sky-and-incident-illumination) separately. |
| Participating media | Emission, scattering and extinction over the applicable segments. Attenuate the light behind a segment once. Distinguish this from absorption already assigned to a material. |

Compute physical weights before applying the contribution switches.
Removing a term cannot transfer its energy to another lobe or disable
the light needed at a later vertex. Turning off visible emission can remove
a panel's camera-facing glow while its reflection remains. Turning off
the emitter at the source can change both. A screen estimate missing
that radiance needs a compatible input, an explicit approximation or a
reported gap.

[Direct shadows](#tajsshadows), [ambient visibility](#tajsgi) and
incident illumination are inputs to these terms. Identify the part
they affect. Apply each factor once, including when a fallback runs.

**Light selection.** Prepare emitters and distributions from evaluated
geometry, emission and analytic lights. An exact receiver list can cull
only lights proven irrelevant to that receiver. Recover overflow or report
incomplete lighting. A screen tile cannot bound the lights at an off-screen
reflection hit. Test both against exhaustive lighting with a small bright
source outside the camera view.

**Sampling.** TajsPT owns path generation, weighting and termination.
A proposal selects work. When several strategies can reach a path, account
for their actual selection probabilities and support, including after a
fallback. Keep valid black samples. Compare a mesh emitter reached by
continuation alone and with explicit mesh sampling. Its contribution must
stay in the same term and its mean should agree within uncertainty.
Variance can change.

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

### TajsShadows

For a point on a surface and a sample of a light, how much of the light reaches
that point? The direct lighting calculation uses that answer when evaluating
the light. A shadow is a factor on the connection. Adding a separate darkening
pass over already shadowed light would count the same occlusion twice.

Apply [surface agreement](#surface-agreement) when receiver and caster
representations differ. The receiver supplies its position, geometric
orientation and surface identity.
The light supplies the connection to test. TajsGeometry supplies eligible
casters over the required region, including objects outside the camera view.
TajsMaterials supplies coverage and the applicable transmission rules.

TajsShadows is the umbrella for shadow techniques and their composition.
Select methods independently for directional and local lights. Virtual
shadow maps are the flagship direction for interactive rendering. Preserve
conventional maps and software rays as alternative providers and controls
where applicable. Qualification determines the default for a workload.

- A shadow map can answer from a light-space projection. A software ray can
  test the segment directly. Expose which method answered, its supported
  surfaces, precision, coverage and fallback.
- Distinguish a known clear connection, a blocker, partial transmission
  and missing information. **Shadows Off** gives the affected analytic
  connections unit geometric visibility. Remove exclusive shadow work.
  Preserve required medium crossings, attenuation and the intersections
  used by mesh sampling and path continuation. For example, removing
  the shadow of an opaque blocker must leave fog along the segment.
  A missing caster never establishes a clear connection.
- Reuse a cached answer only while its dependencies remain valid. Moving a
  caster affects both the region it left and the region it entered. Changing
  a mask can change visibility without moving a single vertex.

**Design check.** Move an off-screen shutter across a lit doorway. Keep the
receiver fixed. Then hold the shutter still and change only camera detail.
Inspect the receiver position, light sample and blocker separately to explain
any change in the shadow.

#### Checking shadow detail

For an opaque blocker and one point light, a hard shadow asks whether
the segment to the light is blocked. A hard map estimates that visibility
using a finite grid, projection, depth precision and bias. Use a fixed map
to reproduce a fault or check consistency between two consumers of that
map. Agreement alone cannot establish the true edge position. If a map
misses a feature in both variants, the comparison cannot tell whether
geometry simplification preserved that feature.

**Check.** Place a rectangular blocker parallel to a receiving plane.
For a point light, independently intersect the open segment from each
receiver sample to the light with the blocker plane and test the rectangle
bounds. Slide its edge across a sample in subpixel steps. Then move the
blocker beyond the light. For a directional light use the specified
direction. For a mask, add a known pattern with independently calculated
acceptance. State the sampling rule at boundaries. Integrate over the
intended footprint or emitter when testing filtered or area visibility.

- Check clear and blocked interiors, missed thin blockers, false shadows,
  contact gaps, edge displacement and motion separately. Keep edge
  samples visible in the report even when testing interiors.
- Hold the receiver, caster and light fixed to measure the visibility
  provider. Vary map resolution, alignment and bias. Then vary geometry
  with the provider fixed and compare both variants to the independent
  target. Inspect the resulting direct contribution as a separate step.
- If the control lacks the necessary detail, improve it or limit the claim.
  A higher resolution map or another ray path sharing the suspect geometry
  needs its own error check before it can serve as a reference.

#### Virtual shadow maps

**Direction.** Give each light a logical high-resolution shadow map.
Divide its projections into pages and render the regions needed by active
receivers. A page is generated from current World data. The fact that its
physical storage is still resident says nothing about whether it describes
the current casters.

| Stage              | Responsibility                                                                                                                                                                                              |
|--------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Project            | Choose coverage and texel scale for a directional light across distance, a spot cone or the faces of a point light. Identify the projection revision and define sampling across boundaries.                 |
| Request            | Project eligible receivers and their filter footprints into the light's address space. Combine demand from views and other declared readers. Include neighbors required by filtering.                       |
| Admit              | TajsShadows prioritizes light-space coverage and defines acceptable substitutes. Shared resource management funds the physical pool and transition costs.                                                   |
| Populate           | Obtain all relevant casters from TajsGeometry, including off-screen blockers. Select sufficient detail for the light projection. Evaluate pose, sidedness and masks with the corresponding material inputs. |
| Publish and sample | Expose complete pages with their validity, depth convention and filter support. Test receiver depth with a declared bias policy. Report missing neighbors and unsupported transmission.                     |
| Retire             | Withdraw stale mappings. Retain physical pages through the last submitted reader. Avoid reusing a slot for a new generation while an earlier mapping can still reach it.                                    |

**Reuse.** Distinguish a camera movement that changes demand from a light
movement that changes projection. If a projection scrolls, reuse only the
overlap with a proven coordinate mapping. A moving or removed caster
dirties its old and new projected influence. Include wind, skinning, masks,
layers and streamed detail when they change the caster seen by this light.
Keep a warm local projection, requested pages, filter support and effective
caster inputs fixed. Changing only camera detail should cause no redraw of
those valid pages. Then move a caster and compare the affected pages with
a full redraw at the same shadow cut.

**Under pressure.** Prefer a complete coarser projection where allowed.
An enabled ray stage can refine uncertainty or supply a missing result.
If neither suffices, report the unmet shadow requirement. Bound requests,
physical pages and redraw work separately. Make overflow visible. A stale
page requires an explicit freshness allowance. A single depth value cannot
represent arbitrary layered transmission.

**Inspect and compare.** Show page requests, residency, validity, redraw
reason, caster count, receiver footprint, bias and effective provider.
Move from a sunlit exterior into a room with overlapping point lights.
Turn the camera, animate grass, open a shutter and change only a mask.
Compare contact loss, self-shadowing, leaks, seams, motion and recovery
after a budget cut against matched map and ray controls. Record peak
backing and update cost alongside reuse. Page sizes, directional layout,
filter and soft-shadow strategy remain open.

### TajsGI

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

- Turning off a contribution removes its entire share, including environment
  fallback. Turning off one technique leaves other permitted providers
  eligible. Resolve coverage separately from radiance. A screen trace
  leaving the image can need a fallback. A fully covered black hit replaces
  the corresponding environment share with zero.
- If another estimate covers the same paths, define replacement or weighting.
  Keep environment lighting, direct light and ambient occlusion from supplying
  the same contribution twice.
- State which changes to geometry, materials, lights or the environment
  invalidate stored lighting. Make the delay between an edit and an updated
  result observable. Keep raw estimates available before reconstruction.

**TajsAO** estimates missing visibility for a declared ambient diffuse
share. Determine eligibility after fallback. A switch from a visibility-tested
estimate to unresolved diffuse environment light can make AO useful.
Account for authored occlusion separately. Neither may darken already
integrated visibility again. Toggle AO and deny the preferred provider.
Check the residual diffuse share, direct light, emission, specular,
transmission and raw Path Reference separately.

**Design check.** Turn the camera until the red wall leaves the image but its
reflection remains visible. Change the wall color, then remove it. Compare
the diffuse tint and reflection separately against a matched reference.
Inspect coverage, stale lighting, temporal response and frame cost under motion.

**Open.** Decide which techniques to offer, how to share work between
contributions and whether reflections need a dedicated implementation.

### Reconstruction and presentation

Reconstruction estimates an image from samples and guides. Upscaling produces
a higher-resolution image. Post-processing prepares the image for display.
The host chooses where to present it and Graphics manages the output
surface. **TajsScaler** is a provisional name for scaling research.
The choice of upscaler remains open.

**Interactive paths.** Decide whether a reader needs the samples for this
update, a progressive mean for an unchanged target or a reconstructed
estimate under motion. Publish the signal it expects. A running mean
contains earlier samples. Feeding it back as independent new evidence
can count those samples repeatedly. Keep raw accumulation separate from
denoising and identify where each temporal filter gets its history.

Resolve upscaling and frame generation independently. For a low-sample
path view, require compatible depth, motion, disocclusion and reactive
information or a declared substitute. Private sampling data in alpha
cannot serve as opacity. A provider that lacks required inputs stays
unavailable. The [current restrictions](ARCHITECTURE.md#supported-rendering-combinations)
do not decide which future providers qualify.

#### Reconstruction inputs and outputs

| Operation                | Evidence it consumes and produces                                                                                                              |
|--------------------------|------------------------------------------------------------------------------------------------------------------------------------------------|
| Progressive accumulation | Combine compatible observations of the same estimator, preserving weights and actual sample counts, including valid zero contributions.        |
| Spatial filtering        | Use the current neighborhood and declared edge guides. Preserve validity and avoid averaging discrete IDs.                                     |
| Temporal reconstruction  | Reproject an earlier result, test correspondence and signal validity, then combine with current evidence under a declared confidence policy.   |
| Upscaling                | Reconstruct at a stated output grid from a known sample grid. Report any history, sharpening or additional signal processing.                  |
| Frame generation         | Synthesize an intermediate presentation from identified inputs. Keep its time and latency separate from World evaluation and rendered samples. |

A provider declares its input signal, grids and crop, pixel centers,
projection, depth convention, motion units and direction, jitter handling,
exposure scale, alpha meaning, validity masks, output and reset rules.
Convert [native motion](#projection-coverage-and-rays) and depth once at
the adapter boundary. Treat sky rotation separately from the motion of a
finite point. Missing motion is distinct from valid zero motion. Convert
pre-exposed samples to compatible units before combining them.

#### History acceptance and publication

Each view owns histories for its estimators and guides. Identify the
actual predecessor, World and view lifetimes, camera and origin, pose,
input versions, sample grids, exposure and effective method. Share
immutable inputs across views without sharing writable history by accident.

1. Reproject to the predecessor that supplied the history. Check each
   contributing tap before filtering. For surfaces test bounds, identity,
   pose, expected previous depth and disocclusion. For sky validate the
   direction and environment inputs. For media validate the segment and
   medium state. Renormalize valid weights where justified. With no valid
   support use a current observation or report missing evidence.
2. Check the signal separately. A wall can retain its depth while a moving
   shutter invalidates its radiance. Identify reactive regions such as
   transparent layers or changed masks. Reduce confidence or reject
   affected history. A reference accumulation requires compatible samples
   of its declared target.
3. On a camera cut, resize, origin shift, skipped publication or provider
   change, preserve only what can be transformed or shown compatible.
   Otherwise reset. Report the reason, rejected coverage and age. A history
   weight used by a denoiser cannot stand in for independent sample count.
4. A recorded successor is provisional. Order dependent work explicitly.
   Canceling or failing the producer invalidates dependent results and
   their sample claims. A presentation failure alone cannot decide whether
   a history write succeeded. Track the computed and displayed predecessors
   separately.

Preserve requested raw radiance and guides before destructive processing.
Identify separate diagnostic runs. Exposure, overlays and display processing
must leave requested evidence available. A redraw, reused image or generated
frame adds no physical samples.

**Check.** Move a masked object across a bright wall in two views. Skip
updates in one, move only an off-screen caster, change exposure, cancel a
recording, resize and switch providers. Inspect disocclusion trails,
retained detail, stability at rest, rejection reasons, accumulated samples
and cost. Confirm the other view retains its own compatible history.

#### Presentation and convergence

Report rendered resolution, displayed resolution, samples per rendered
frame, accumulated samples and generated frames separately.

Report the number of independent camera samples separately from the
number of path continuations. Eight paths sharing one raster first hit
sample a silhouette once. Eight independent camera samples can observe
different coverage. Vary the batch size at fixed path count and inspect
a moving cutout. Track resets, actual samples and time to settle.

A frozen export stops at its declared target or reports why it could
not finish. Report the requested limit, samples completed and evidence
of convergence separately. A live view can keep presenting at the limit.
Meter scene lighting before editor overlays. Keep exposure, tone mapping
and display encoding identifiable. Check that changing the meter or
drawing UI leaves raw radiance and accumulation intact. Temporal upscaling,
including FSR on the target device, remains a candidate for compatible
interactive outputs.

## Qualification

Trust a claim at a stated boundary. A passing test for one representation,
fixture or adapter does not qualify an entire subsystem. A default is a
candidate. Imported assets, benchmark fixtures and references also need checks.

### What should change

Classify the claim at each boundary. One run can contain all four kinds.
Use the [reference hierarchy](#reference-hierarchy) for the quantity at
issue and [report the outcome](#conformance-and-uncertainty) separately.

| Change | Expectation | Useful comparison |
| --- | --- | --- |
| Same operation, different storage or execution | Preserve specified identity, order, coverage and semantics. Apply the declared numerical or statistical tolerance. | Reorder work or move backing with the question fixed. Check that the intended path ran. |
| Different input or model | Derive the new answer and follow its influence. Preserve only unaffected claims. | Move a blocker or change an agent's clearance. Predict which segment or route changes, then check the next decisions it causes. |
| Intentional approximation | Meet the reader's limits for error, delay, stability and cost while preserving mandatory guarantees. | Compare the effective representation with an adequate control at rest, in motion and under pressure. |
| Different combination of providers | Satisfy the joint requirements and the user's final task. | Check the stages separately and together. Force an incompatible or missing input and check the reported substitution or failure. |

An earlier result can reproduce a regression. It cannot decide whether a
new model is correct. If a changed provider supplied the old reference,
trace the affected claims back to independent evidence. Keep evidence for
unaffected claims. If the combined result fails despite acceptable parts,
locate the first incompatible assumption or revise the allocation of error
and work across stages. Do not silently relax the final requirement.

### Reference hierarchy

Choose the closest independent control for the claim. For a save, reopen
the project and compare the durable identities and values with the intended
transaction. For a queued command, check which target changed and which
survived. The levels below trace an image from its inputs to delivery.
A higher level can hide an error at a lower one.

| Level               | Question                                                    | Example of independent evidence                                                        |
|---------------------|-------------------------------------------------------------|----------------------------------------------------------------------------------------|
| L0 · Mathematics    | Are units, signs, conditioning and precision correct?       | Hand calculation, known identity or higher-precision solution                          |
| L1 · Data           | Did the intended information survive conversion?            | Source corners, attributes, known texels and decoded channel ramps                     |
| L2 · Geometry       | What surface and coverage should this sample see?           | Independent clipping, pixel area, depth, barycentric or finite-segment calculation     |
| L3 · Scattering     | Does the material respond correctly?                        | Known limits, energy checks and independent integration of a lobe                      |
| L4 · Lighting       | Is the light contribution correct?                          | Analytic emitter, blocker, distance or environment fixture                             |
| L5 · Transport      | Does the physical solution converge to the expected answer? | Independently implemented integration with matched scene semantics                     |
| L6 · Path Reference | Does the native control preserve qualified behavior?        | Compare native raw output and convergence against lower-level controls                 |
| L7 · Production     | Is the delivered method acceptable for the workload?        | Matched comparisons under motion, edits, resource pressure and a declared frame budget |

Use the [system map](#system-map) to locate a responsibility and these levels
to test it. In the [courtyard example](#research-and-comparison), an incorrect
shadow might come from an L1 alpha conversion error or an L2 coverage error.
Two paths can agree because they share the same faulty importer, simplifier
or shader. Record shared assumptions. Test a known bad input
to show that the comparison can fail. A passing fallback cannot qualify a
provider that never executed.

For Path Reference, record the effective primary method, secondary
population and shared evaluators. Under the
[current geometry limits](ARCHITECTURE.md#supported-rendering-combinations),
a line can appear in the raster first hit yet be absent from secondary
rays. That image cannot validate the line's reflection. Likewise, agreement
with another TajsPT run cannot independently qualify the shared integrator.

### Conformance and uncertainty

Start with the smallest observable result that could disprove the claim.
For example, verify the imported corner and normal, then the selected face,
then the decoded signal and finally the lit pixel. Record the first point
of disagreement. A later stage can accidentally cancel an earlier error.

| Claim                        | Useful control                                                                         | Failure to inject                                           |
|------------------------------|----------------------------------------------------------------------------------------|-------------------------------------------------------------|
| Exact identity or ordering   | Known records with deliberately different contents, lifetimes and order                | Reuse a slot or deliver an obsolete completion              |
| Numeric agreement            | Analytic solution or independently derived higher-precision result with an error bound | Swap axes, alter a unit or transpose a non-symmetric matrix |
| Conservative rejection       | Exhaustive candidates on a bounded case, including boundaries and motion               | Shrink a bound until it excludes a known hit                |
| Statistical estimate         | Independent batches with known sampling rules, uncertainty and convergence checks      | Drop valid zero samples or omit a selection probability     |
| Implementation actually used | Effective plan, executed work counters and observed result on the same input           | Force fallback or skip a required pass                      |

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

### Expected visual differences

A virtualized mesh can be visibly different from its fully detailed source
and meet the intended quality. Define the allowed difference **per use**
before choosing a winner. Preserve hard requirements such as valid reads,
a coherent cut, truthful hit provenance and the selected coverage policy.
A proxy may move a silhouette within tolerance. An unmapped page that
leaves a hole violates the cut even if few pixels are affected.

**Example — the courtyard at 25 m.** At 1080 pixels high and a 60° vertical
field of view, a lateral shift of 1 cm at fixed view depth 25 m projects
to about 0.37 pixels (`1080 × 0.01 / (2 × 25 × tan(30°))`). At twice the
height it spans about 0.75 pixels. This predicts only displacement.
A leaf can disappear and a grazing light can move its shadow much farther.
A projected LOD target helps select geometry. It cannot certify image quality.

Set limits in the Experiment for the intended lens, output size, motion,
lighting and hardware. Include a representative authored scene alongside
the controlled case. If the limit is unknown, sweep detail from the source
to visible failure. Inspect side by side and in motion at the intended
display size. Identify which features must survive, set candidate limits,
then check them on different assets and routes before using them to accept
a method. State how long degraded output may persist under pressure and
what happens if demand cannot be met. Keep observations in their own units.

- **Where surfaces differ**, report gained and lost coverage separately,
  contour displacement in pixels, holes and disappearance of named thin
  features. Do not discard unmatched pixels or require a proxy to have
  source triangle IDs.
- **Where correspondence holds**, measure depth in metres, normal angle,
  UV or sampled signal error as applicable. Compare scene-linear direct
  and indirect contributions, including reflections, and their sum. Report
  local extremes in important regions alongside whole-frame statistics.
- **Over time**, replay matched approach, retreat, lateral motion and a
  stationary hold. Inspect popping, shimmer, trails and time to recover
  after a cut or denial. Include the displayed result at normal playback
  speed. Separate raw error from reconstruction and exposure.
- **At the same quality**, compare frame-time tails, memory peaks, transfer
  and preparation costs. At a fixed cost compare quality. While limits are
  unsettled, record the trade-off and leave acceptance open.

**Check interaction.** Cross source and selected geometry with full and
streamed texture availability. Use the same sampling rules throughout.
Full availability still permits ordinary mip filtering. Check the actual
winning surfaces, sampled levels and fallback in each of the four runs.
Compare each change alone and both together against the source with full
availability. A different cut can change derivatives and mip selection.
With footprint-filtered masks this can change the next accepted hit. The
[deterministic mask control](#value-interpretation-and-coverage) stays on
its specified level. Adding isolated image errors cannot predict the joint
result.

First isolate visibility and material evaluation. Add
[shadows](#checking-shadow-detail), indirect transport and history in
turn. Then run the intended combination with live demand and a shared
budget. A diagnostic that forces full products cannot qualify streaming.
If an intended combination is unavailable, record that gap. Do not credit
a fallback with testing the requested pair.

### Evidence for a decision

- **Define the claim first.** Pin the revision, build, input versions,
  action sequence, settings, actual providers, reference, tolerances and
  unsupported cases. For a frame include adapter and driver, input hashes,
  World and pose, camera route, seeds and resolution.
- **Check the answer before pricing it.** Verify the result the user needs.
  For an import, distinguish first preview, editable content, durable save
  and successful reopen. For an image, check identity, coverage, depth and
  attributes, then scene-linear contributions before display processing.
  Inspect local extremes, temporal stability, missing work and convergence
  alongside aggregate image error.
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

### Exercising surface contracts

Use a small Fixture with independently known hits, mask samples and
blockers. Isolate one dependency first, then
[combine the changes](#expected-visual-differences). Verify both the intended
change and what must survive it. A correct image alone cannot establish that an
unrelated reader stayed independent. A low work count alone can hide a
missed update. Record the actual route, including fallback, across **all**
publications and submissions in the observation.

| Exercise | Check the answer | Check the work or falsify the claim |
| --- | --- | --- |
| Insert and remove camera pages before and between fixed ray records. Reorder them with a prior pick in flight. | Bracket a known off-screen triangle with short and long segments. Check placement, section, source hit and the old pick. Then move the triangle so the longer segment must miss. | With inputs fixed, distinguish remapping from rebuilding ray topology, regenerating bindings and uploading unchanged products. Replaying only a change at the end of the array misses this case. |
| Change roughness on one of two layered placements. Then share a compatible image between color and a mask and reverse enumeration order. | Compare the response to a known parameter and check samples on both sides of the cutoff. Changing the cutoff must change acceptance where expected. | Separate parameter writes, binding preparation, coverage invalidation and physical uploads. Keep fixed segment hits and the other placement's parameters intact. Its reflected light can change. |
| Reverse view updates, pause a reader and close the uploader mid-transfer. Repeat with and without another funded claim. | The remaining reader retains valid coverage and can progress with sufficient capacity. An obsolete completion cannot replace newer data. | Compare peak backing, transfer bytes and retirement after the last use. Allow different intermediate descriptors and completion order. |
| Move a reduced receiver through a buried region, real contact and overlapping layers. Include a blocker beyond a finite light. | Compare with exact geometry and independently known clear and blocked segments. Measure false shadows and leaks separately through motion. | Record attempted and failed projections, retries, extra storage and frame cost. Matching cuts isolate representation error but do not validate shared intersection code. |
| Increase off-screen placements and hierarchy size at fixed visible work. Deny a child page, then restore capacity. | Check complete coverage, no double draws and eventual refinement under stable funded demand. Distinguish exact recovery from a page win. | Separate CPU selection and publication, GPU traversal and compaction, feedback, waits and transfer. Indirect draws alone do not demonstrate GPU selection. |

Start with the [existing checks](DEVELOPMENT.md#check-surface-contracts) for the
parts they exercise. Keep short failure cases distinct from algorithm
comparisons and scaling runs. Missing evidence leaves the corresponding
claim open.

### Workloads on the target PC

Before a performance claim, pin a Scene or Fixture, route, resolution,
provider composition and starting residency. Set limits for the quantities
that matter to that workload. A correct image at rest cannot settle the
cost of editing or the behavior of competing views.

| Workload                                      | What the Experiment must bound or explain                                                                       |
|-----------------------------------------------|-----------------------------------------------------------------------------------------------------------------|
| Edit a hillside while a building imports      | Input to brush preview, publication stalls, cancellation, peak worker memory, Undo and time to usable detail    |
| Walk, drive or teleport in Play               | Frame-time tails, late collision, missing regions, recovery and demand from an independent observer             |
| Compare two Lab views                         | Shared backing, independent histories, contention, admission failures and the cost of each variant in isolation |
| Run a frozen reference                        | Input completeness, convergence, time and memory to reach the declared uncertainty or stop condition            |
| Alternate cold and warm routes under pressure | Repeated loads, dropped requests, charge through retirement, time spent degraded and return to steady state     |

**Rendering research question.** How closely can real-time global
illumination on the RX 5700 XT approach a converged path-traced result
as the camera and World move? Declare the time and quality limits of the
experiment. Compare selected instants with independently checked,
converged images of the same state. Use the sequence to expose instability,
latency and missing work that isolated images can hide.

**Exercise a complete frame.** Follow the same route from a room into
a courtyard with a moving cutout, off-screen caster, emissive panel and
glossy door. Start cold, turn, hold, edit the panel, reduce the budget
and restore it. Record the selected surfaces, actual lighting providers,
missing inputs, history decisions, raw contributions and presented result
on the same timeline. Compare a supported raster view with a camera-ray
view holding lighting fixed, then vary lighting with primary visibility
fixed. List unavailable pairs. Use a matched frozen reference for accuracy
and the moving route for responsiveness and recovery.

To isolate a large lighting interval, hold coverage fixed and compare
constant output, material evaluation and full lighting. Vary eligible
light count and shadow updates separately. Record candidate and evaluated
lights, shaded samples, overdraw and shadow work. A faster isolated stage
can still increase total frame time. Remove one optimization at a time
and compare complete frames, including preparation and history recovery.

Record a small controlled case and an ordinary authored example for
important claims. Include at least one adverse change, such as an import
canceled during publication or a new view that cannot fit. Set numeric
thresholds in the Experiment before comparing candidates. Keep machine
measurements and decisions with the runs.

### Design checks

These examples join several contracts. They describe what a useful check
would establish, without claiming the current engine passes it. For matched
changes to geometry, materials and residency, see
[Exercising surface contracts](#exercising-surface-contracts).

| Exercise                                                                                                                  | What must be distinguishable                                                                                                                              |
|---------------------------------------------------------------------------------------------------------------------------|-----------------------------------------------------------------------------------------------------------------------------------------------------------|
| Paint grass on one of two linked hillsides, move a tree, cut a path across a seam, scrub sunset and undo during a rebuild | Local and shared edits, recipe overrides, pending collision, caster motion, fog, reflection and rejection of obsolete work                                |
| Import a facade, add a painted number and compare the wall in a mirror while a texture tile is missing                    | Native assets and overrides, decal receivers, off-screen evaluation, sampled fallback and limits on comparison                                            |
| Capture depth before a finer page arrives and color afterward                                                             | Protected matched inputs or an explicit difference in a live sequence, with the corresponding profiler submissions                                        |
| Open Project Settings separately, dock beside the Outliner and detach again                                               | Valid destinations outside the Documents area, preserved settings context and unchanged project state                                                     |
| Rearrange a Material Editor's preview and Inspector, dock the editor as a whole and return to Campus                      | Preserved internal layout, independent Scene Editor layout and one working material                                                                       |
| Select a chair in one viewport, browse materials, then move it in a second viewport of the same Scene                     | Shared entity selection, independent asset selection, cameras and debug outputs, and one undoable move                                                    |
| Place two linked lamps, override one, edit the source, undo, save and reopen                                              | Local versus shared changes, persistent identity and the containing Scene's camera and environment choices                                                |
| Move a chair in Campus, edit a material elsewhere, return to Campus and undo                                              | The chair moves back, the material stays edited and project history shows both actions                                                                    |
| Drag a property through several values, save, undo, redo and reopen the project                                           | One transaction, dirty state relative to the save, saved value on reopen and fresh Undo history                                                           |
| Create and assign a material in one action, then try Undo from each affected document in separate runs                    | Both routes identify the same transaction, show every affected document and preserve unrelated edits. Redo restores creation and assignment together.     |
| Rename a Scene, move its folder, make it the startup Scene and save. Undo each action, then redo and reopen after saving  | Reversible project settings and paths, stable Scene identity, intact references and a recoverable saved baseline                                          |
| Connect a panel to a nested Door, duplicate both placements, then unload and return to the original cell                  | Correct targets in each copy, no load from lookup and rejection of expired handles                                                                        |
| Add a local child, suppress an inherited component, remove the source member and undo                                     | Preserved local edits, unresolved attachments and recovery only for the original identity                                                                 |
| Edit white to red, undo, edit to blue and finish the red cook last                                                        | Repeated revision numbers cannot authorize stale publication                                                                                              |
| Stream a Door into physics, refine its geometry and texture separately, then move one of two cameras away                 | Independent readiness, retained shared backing and unchanged logical references                                                                           |
| Preview wind and one clip in two views, freeze time and move a camera                                                     | One shared preview clock, independent navigation, no physics step, gameplay event or dirty document                                                       |
| Run the same Scene in Simulate and Play, then stop each                                                                   | Animation and physics in both, gameplay only in Play, unchanged working state and restored editor controls                                                |
| Hide a building in one viewport, deactivate its Data Layer, then unload its cell                                          | Local visibility, World participation and missing query coverage                                                                                          |
| Compare the same fixture in an ordinary viewport and the Lab workspace, then capture several debug outputs                | Equivalent inputs, intentional overrides, numerical differences and unavailable outputs                                                                   |
| Duplicate an Engine Content mesh into a project, customize its material and reopen                                        | New project IDs, unchanged built-ins, retained dependency references and explicit reassignment                                                            |
| Retire a built-in revision after preserving a run                                                                         | The current Lab opens and the run uses its retained inputs or reports the missing requirement                                                             |
| Author a correctness check and a benchmark on one Fixture, edit a project variant and rerun headlessly                    | Unchanged standard inputs, changed dependencies, reference validity and separate run results                                                              |
| Preserve an unsaved cutout test, change the mask, rerun and reproduce the original                                        | Current versus retained inputs, independent expected coverage and a clear failure if recorded inputs are missing                                          |
| Import a mirrored animated cutout, change its material and reimport while older work finishes                             | Source conversion, posed bounds, sampler and tangent interpretation, old versus current revision                                                          |
| Play an unsaved Scene, steer the player from an observer view, open a Door, stop and play again                           | Independent controls, read-only editor tools, intact working state and fresh gameplay state                                                               |
| Play a Scene without a player or game rules                                                                               | Working simulation and observation without an implicit controller, HUD or checkpoint menu                                                                 |
| Close an inventory preview while a load is pending, then reopen it                                                        | Independent World lifetimes, rejection of late results and uninterrupted use of shared assets in the game                                                 |
| Raise a roof, change the facade and undo the reimport while products are becoming ready                                   | One authored change, compatible bindings, affected shadows and GI across the street, and rejection of obsolete work                                       |
| Rename a mask, then edit its alpha and follow the change to a shadow                                                      | Traceable reasons for reuse and invalidation, affected readers and unchanged positions                                                                    |
| Disable one technique inside a lighting contribution in a minimal Scene and an authored world                             | Same controls, actual remaining stages, shared work, image change and measured cost                                                                       |
| Cross a cell boundary with an off-screen caster while another view stays fixed                                            | World membership versus camera detail, shadow validity and frozen versus live captures                                                                    |
| Fly the observer away from a moving player, then request simulation at the destination                                    | Uninterrupted player collision, visual demand alone on arrival and explicit additional simulation                                                         |
| Unload a locked Door, unlock it remotely through its state owner and return                                               | Same logical Door, correct lock state before activation and no command delivered to a replacement                                                         |
| Deny a child page, overflow a request queue and replace a mip with a frame in flight                                      | Required coverage, exact recovery versus actual page use, physical peak and last-reader retirement                                                        |
| Share a texture between near and far views. Lower the far view's budget, reverse update order, then apply device pressure | The near view keeps funded detail until shared admission changes. Any loss is reported, shared backing is counted once and outstanding reads remain safe. |
| Toggle a method off at startup and on → off → on during use                                                               | Requested and effective settings, exclusive work, retained shared inputs, history and release                                                             |
| Translate a known scene far from the origin with two independent cameras                                                  | Local detail, world placement, ray endpoints, collision and motion continuity                                                                             |

## Open and deferred work

- **Deferred runtime extensions** — arbitrary project extensions to engine
  infrastructure, live Play editing and transferring simulation changes back
  to authored content can be considered separately.
- **Open technical choices** — worker counts and service intervals, memory
  pools, ECS storage, CPU and GPU queue scheduling, render graph allocation,
  editable connectivity layout, UI cache granularity and reconstruction
  filters. Compare candidates under the guarantees above.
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

Resolve an open choice [where the guarantee belongs](#how-to-use-this-design)
and remove the corresponding open item here. Update [Architecture](ARCHITECTURE.md)
when the implementation boundary changes.
