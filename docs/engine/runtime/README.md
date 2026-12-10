# Runtime and simulation

[Engine](../README.md)

## Current

Native ECS worlds and copies exist, and animation data and scene playback have
implemented paths. Collider and script components can hold authored data.
These facts do not imply an implemented physics engine, game scripting runtime,
or independent Play lifecycle.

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
