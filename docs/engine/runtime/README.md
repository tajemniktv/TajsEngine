# Runtime and simulation

[Engine](../README.md)

## Current

Native ECS worlds and copies exist, and animation data and scene playback have
implemented paths. Collider and script components can hold authored data.
These facts do not imply an implemented physics engine, game scripting runtime,
or independent Play lifecycle.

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

Runtime owns simulation time, live systems, and the lifetime of a Play instance
([#146](https://github.com/tajemniktv/TajsEngine/issues/146)). World supplies the
entity model; Editor supplies Play controls; Application chooses and composes
the host. The same simulation should be runnable without Editor windows.
Authored data and live state have separate lifetimes, and Play changes do not
automatically become persisted authoring edits.

Future subsystems include gameplay and input actions, scripting, physics, audio,
and broader animation. Networking, replay, and game-save formats remain design
questions. A documentation home does not imply a source directory or subsystem
implementation.
