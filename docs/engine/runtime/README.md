# Runtime and simulation

[Engine](../README.md)

## Current

Native ECS worlds and copies exist, and animation data and scene playback have
implemented paths. Collider and script components can hold authored data. A
physics scene is available independently of a game scripting runtime.

[`LevelSimulation`](../../../engine/runtime/level_simulation.h) owns the live
Level, its tick counter, and pending fixed time on the host's calling thread.
The host supplies nonnegative elapsed time in nanoseconds. Fixed steps default
to 20 ms, with a budget of eight per frame. Unprocessed time carries into the
next advance, including when a host passes zero elapsed time to catch up.
The host supplies callable systems when creating the simulation. Each fixed
step runs the active sky clock followed by those systems in registration
order. Fixed systems can mutate the live Level and use the one-based tick
index to consume replay inputs. Variable systems run in order
once after each frame's fixed work and receive a read-only Level and timing
state for presentation. A system exception faults the simulation. The host
can inspect its state and must discard it before restarting.

[`PhysicsWorld`](../../../engine/physics/physics_world.h) owns a transient Jolt
5.3.0 scene and a copy of the asset catalog with shared immutable payloads.
The host calls `step` once per fixed tick; no physics state is written to the
authored Level. Gravity, dynamic boxes and a virtual capsule character use
metres and seconds. Character positions denote the feet; the caller sets
horizontal velocity before each step. Slope and stair limits are configurable.
Static collision uses resolved, terrain-anchored entities, fine mesh triangles
and terrain cutouts; authored primitive and bounds colliders are approximated
by world-axis-aligned boxes, as in navigation. The cached World-cell selection
adds or removes static bodies as the host moves the streaming focus. Its budget
and reported residency are logical terrain mesh bytes, not total physics
memory. Editing the source Level or assets requires constructing a new physics
snapshot. The adapter exposes dynamic boxes, fixed joints, layer pair filters
and box sensor enter/exit events for rigid bodies and virtual characters.
Dynamic boxes stay awake so a sleeping body does not produce a false sensor
exit. Character sensor contacts are discrete and may miss a very thin sensor
crossed entirely between ticks. Dynamic body authoring is not yet exposed.

The active sky clock advances from its playback origin using fixed elapsed
time, preserving small increments between representable civil hours. A live
clock edit or an active Environment change starts a new playback origin.
All views read the same live clock through normal scene extraction. HDR baking
keeps its existing asynchronous publication path and can finish on a different
frame from the simulation update. The editor's authoring preview owns its own
scrubbing and playback.

The CPU navigation prototype bakes a query surface for one bounded Level area. Mesh colliders use
fine triangles, including authored terrain cutouts and vertical wall spans.
An explicit Collider takes precedence over shared Static Mesh collision, which
honors the placement's collision-enabled flag. A 2.5D grid keeps separate floor
heights when a column has headroom, applies slope and step limits, and blocks
cells whose footprints overlap the padded bounds of box, sphere, and bounds
colliders.
Results are cell-center waypoints. A Scene can store its bounds, agent
dimensions and world-space exclusion volumes along with the baked samples.
`ensure_navigation` checks the resolved graph, settings and collision mesh
data before reusing those samples; changed inputs cause a rebuild. The editor
offers settings, bake, exclusion of selected bounds, and a transient walking
mode backed by physics. The bake and queries run without graphics or physics.
This prototype approximates obstacles at grid resolution, supports at most 256
columns per axis, and is not a general-purpose polygon navmesh or agent system.

## Intended

The [standalone player](https://github.com/tajemniktv/TajsEngine/issues/145) and
[Play-in-Editor](https://github.com/tajemniktv/TajsEngine/issues/146) can both
materialize a Level and its linked entities, hand the live Level to
`LevelSimulation`, and drive it once per host frame. The engine entry point
runs headlessly today. Application composes the host and Editor supplies Play
controls. Stopping Play discards the live simulation, keeping authored files
and authoring history separate.

Future subsystems include gameplay and input actions, scripting, audio,
and broader animation. Networking, replay files, and game-save formats remain
design questions.
