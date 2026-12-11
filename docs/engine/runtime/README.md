# Runtime and simulation

[Engine](../README.md)

## Current

Native ECS worlds and copies exist, and animation data and scene playback have
implemented paths. Collider and script components can hold authored data.
These facts do not imply an implemented physics engine, game scripting runtime,
or independent Play lifecycle.

[`LevelSimulation`](../../../engine/runtime/level_simulation.h) owns the live
Level, its tick counter, and pending fixed time on the host's calling thread.
The host supplies nonnegative elapsed time in nanoseconds. Fixed steps default
to 20 ms, with a budget of eight per frame. Unprocessed time carries into the
next advance, including when a host passes zero elapsed time to catch up.
Each fixed step runs the active sky clock followed by the configured systems
in registration order. Fixed systems can mutate the live Level and use the
one-based tick index to consume replay inputs. Variable systems run in order
once after each frame's fixed work and receive a read-only Level and timing
state for presentation. A system exception faults the simulation. The host
can inspect its state and must discard it before restarting.

The active sky clock advances from its playback origin using fixed elapsed
time, preserving small increments between representable civil hours. A live
clock edit or an active Environment change starts a new playback origin.
All views read the same live clock through normal scene extraction. HDR baking
keeps its existing asynchronous publication path and can finish on a different
frame from the simulation update. The editor's authoring preview owns its own
scrubbing and playback.

The CPU navigation prototype under [#150](https://github.com/tajemniktv/TajsEngine/issues/150)
bakes an in-memory query surface for one bounded Level area. Mesh colliders use
fine triangles, including authored terrain cutouts and vertical wall spans.
An explicit Collider takes precedence over shared Static Mesh collision, which
honors the placement's collision-enabled flag. A 2.5D grid keeps separate floor
heights when a column has headroom, applies slope and step limits, and blocks
cells whose footprints overlap the padded bounds of box, sphere, and bounds
colliders.
Results are cell-center waypoints. The bake and its queries run without
starting the editor, graphics or physics. This prototype approximates
obstacles at the grid resolution and has no persisted navigation regions
or runtime agent controller.

## Intended

The [standalone player](https://github.com/tajemniktv/TajsEngine/issues/145) and
[Play-in-Editor](https://github.com/tajemniktv/TajsEngine/issues/146) can both
materialize a Level and its linked entities, hand the live Level to
`LevelSimulation`, and drive it once per host frame. The engine entry point
runs headlessly today. Application composes the host and Editor supplies Play
controls. Stopping Play discards the live simulation, keeping authored files
and authoring history separate.

Future subsystems include gameplay and input actions, scripting, physics, audio,
and broader animation. Networking, replay, and game-save formats remain design
questions. A documentation home does not imply a source directory or subsystem
implementation.
