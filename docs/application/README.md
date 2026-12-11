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

An argument-free launch selects or creates a native project in a TajsUI window
with software composition. The launcher uses the native project API and the
editor's per-user recent projects list. After selection, a compact TajsUI startup
window displays the selected project and the current initialization stage.
Explicit command-line modes bypass both windows. A standalone player remains a
future host role.
