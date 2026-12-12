# Architecture

Taj's Engine has one authoring model and several ways to use it. A Level opened
in the editor and the same Level rendered from the command line go through the
same scene evaluation and rendering code. A host decides what to open, when to
advance time and where to send the result.

## System boundaries

```text
                  Application
                /             \
        Editor workspace     Commands and capture
                \             /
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

## From project to editable world

### What is saved

A project descriptor (`.tproject`) identifies content roots, settings and an
optional startup Scene. A null startup opens the project overview. A dangling
reference also opens the overview with a recovery warning. Neither case picks a
replacement or changes the descriptor. Headless rendering requires a resolvable
startup or an explicit Scene.

[Assets](../engine/assets/) owns typed content identities, dependencies, codecs
and payload lifetimes. Import records the source identity and management policy.
Reimport uses that identity to reconcile changes with authored edits. The chosen
folder controls placement in Content. Renames and moves preserve asset IDs.

[Engine Content](../engine/assets/engine_content.cpp) ships in the executable.
Its read-only catalog resolves reserved IDs through the same lookup as project
assets, including in dependency checks and captures. Only project records enter
the native store and disk dependency closure. Keep each published ID bound to its
original revision. Changes to a built-in that alter existing scenes require a new
ID and retention of the old definition in every host that loads those scenes.
A project cannot shadow a reserved ID. Unknown revisions fail resolution.
Previously saved project meshes and materials keep their original, editable IDs.
An explicit duplicate receives a new project ID and retains its dependencies.

[Project](../engine/project/) publishes records and the immutable bulk data they
reference. A saved mesh can depend on geometry in `Bulk/` even when the original
source file has gone away. Derived products such as prepared textures can be
regenerated. Deleting native bulk can lose authored content.

### What is shared

The [authoring session](../engine/project/project_authoring_session.h) owns drafts,
saved baselines and transaction history on the authoring thread. A
[document key](../engine/project/document_key.h) pairs kind with persistent ID.
Use that key to locate a draft across tabs, renames and window changes.

| Lifetime | State |
| --- | --- |
| Project session | Drafts, baselines, undo and redo across documents |
| Document view | Selection, camera, tool and display state |
| Render view | Image targets and temporal history |
| Native window | Host surface, input routing and presentation |

Two views of one Level share edits and undo. Each can frame a different object.
Docking moves the view to another host and preserves its state. Closing a second
view must leave the shared draft available to the first. The editor owns any
save prompt and keeps the draft accessible if saving fails.

[TajsUI](../engine/ui/) supplies widgets, layout, interaction and drawing.
The workspace gives controls their editor meaning. A reusable control should
work in the Gallery without a project, a viewport or a command dispatcher
specific to the editor.

### How edits become durable

1. The host resolves the edit target. In a linked placement this can be the
   containing document or the source currently being edited in context.
2. The session records a transaction. An action spanning documents stays atomic
   even when undo is scoped to one source and skips unrelated actions.
3. Saving a document includes dependencies needed for a valid saved snapshot.
   Save All publishes the dirty set. Publication checks revisions and references
   before accepting the new baseline.
4. The first project save publishes the existing session. Reopening the files
   as a fresh session here would discard undo history and break view identity.

External changes need a separate decision. A clean session can reload the saved
snapshot. A dirty session reports a conflict and retains its drafts. See the
[authoring tests](../tests/native/scene/project_authoring_session.cpp) for
failure cases, first-save history and scoped edits.

## From authored data to a live Level

### Identity and placement

[TajsECS](../engine/ecs/) stores entities and typed components. An ECS handle
belongs to one live world. Copying that world creates a new identity. Persist
authored IDs and resolve them in the destination world instead of carrying
handles across the boundary.

The [entity graph](../engine/entity_graph/) owns parent relationships and local
transforms. Evaluation resolves parents before children. When preserving world
placement during reparenting, validate the proposed hierarchy and local
transform before committing either.

A Level and a reusable Scene share the [document model](../engine/scene/document.h).
A linked Composition places reusable content in a containing graph.

- The source owns its structure and entity IDs. The placement owns its local
  identity, pose, source reference and sparse property overrides.
- [Resolution](../engine/scene/composition.h) combines these into an evaluated
  graph. A source entity can appear more than once, so identifying a resolved
  member also requires its placement path. Missing sources, cycles and identity
  collisions are errors.
- Editing a placed property records local intent. Editing the source changes
  what dependent placements inherit. Saving preserves links and overrides.
  Flattening the evaluated graph would lose that distinction.

The editor camera belongs to a document view. Preview evaluates a selected
camera entity without writing through to the editor camera or changing capture
selection. Capture can request an entity explicitly with `--capture-camera`.
Otherwise an authored camera designation wins, followed by the camera with the
lowest persistent entity ID. New cameras inherit project clipping settings
unless overridden. Previously authored clip distances remain explicit.

The global Environment owns the selected sky source and local procedural
settings. An HDRI references an environment texture. A procedural sky's
generated lighting is derived from the authoring parameters.

### Terrain and residency

A new Terrain component owns its heightfield and paint data in the Scene. The
Scene manifest stores terrain settings and content-addressed references to
authored samples in project Bulk. The engine rebuilds render chunks, the LOD
hierarchy and fine collision geometry from those samples. Save Terrain as Asset
copies one placement's surface into a reusable Terrain asset. Placing that asset
keeps a shared reference. Starting a new region grid from a shared placement
makes that placement local so stitched edges and halos cannot change other
placements. Existing generated terrain assets and their placements
retain their IDs and continue to load with their original data.

A terrain placement identifies a cell even when its grid coordinates change.
Props anchored to terrain follow the change in surface height during evaluation.
Applying that delta to a temporary graph keeps repeated evaluation from
accumulating the offset in the authored transform.

[World cell selection](../engine/scene/world_cells.h) uses a focus position
and a budget to choose terrain regions and their members. The budget counts
logical terrain mesh bytes. It cannot predict total physics or GPU memory.
Keep three decisions separate when investigating missing terrain. Scene code
selects cells, Assets supplies payloads, and Renderer chooses visible detail.

### Simulation and physics

The host resolves links before handing a live Level to
[LevelSimulation](../engine/runtime/level_simulation.h). The simulation runs on
the calling thread. Elapsed time feeds a fixed-step accumulator.

- Each fixed step advances the sky clock and runs mutable systems in order.
  Excess time carries forward when the frame reaches its tick budget.
- Variable systems see the resulting Level read-only once per frame. Presentation
  can observe completed ticks and remaining time without changing simulation state.
- A throwing system can leave partial writes. Discard a faulted simulation
  before restarting.

[PhysicsWorld](../engine/physics/physics_world.h) owns a transient Jolt scene.
The host steps it once per fixed tick. Physics does not write motion back into
the authored Level. Rebuild the snapshot when its source geometry changes.

## From a Level to an image

### Evaluation and planning

[Scene evaluation](../engine/scene/render_world.h) extracts transforms, geometry,
materials, lights and environment data into a render snapshot. The renderer can
consume that snapshot while authoring moves on. Keep referenced payloads alive
for the snapshot's lifetime.

The [frame plan](../engine/renderer/frame/frame_plan.h) turns the requested output,
settings and available capabilities into effective providers and their inputs.
Check the effective plan when an image differs between adapters. A fallback
and an unavailable output need distinct diagnostics.

### View and device lifetime

[Renderer](../engine/renderer/) owns image production. Views sharing a device
can share immutable geometry and textures. Each view needs its own targets
and accumulation history because cameras, sizes and sample counts can differ.

A UI-only redraw can reuse the completed scene image. Advancing scene history
on every UI repaint would make convergence depend on unrelated window activity.
After resize the host must query the replacement preview. Retain resources
referenced by already submitted work until the graphics fence completes,
even if the view closes or the caller abandons an export.

### Capture and units

Interactive views can accumulate continuously. A frozen export uses
[finite refinement](../engine/renderer/frame/capture_refinement.h). Check progress
after each completed frame. Path transport must reach the requested sample count.
Other outputs may need temporal history or probes to settle.

Use meters for world distances and seconds for physical rates. Mesh scale is
dimensionless. Directional illuminance uses lux, point and spot intensity use
candela, and surface emission uses linear RGB luminance in cd/m².
Display exposure changes how the image is viewed. Compare scene-linear captures
before exposure when investigating lighting or material differences.

See [Development](DEVELOPMENT.md#capture-and-compare) for a repeatable capture.
