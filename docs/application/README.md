# Application

[Architecture](../architecture.md)

[Application](../../application/) owns process entry, command and mode selection,
initialization policy, and host composition. Editor, file-based authoring,
offscreen capture, diagnostic commands and native tests do not each implement an
alternate engine.

CPU project and asset operations can run without opening a window or creating
a graphics device. Editor and offscreen capture construct the graphics
services they need. The [capture host](../../tools/capture/) drives the shared
Renderer and returns products to its caller; it is not a persistence owner.

A fuller launcher and standalone player are future host roles, not separate
implementations of project creation or simulation.
