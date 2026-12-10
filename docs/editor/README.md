# Editor

[Architecture](../architecture.md)

The [Editor](../../editor/) owns the workspace, open document views, native host
assignment, authoring commands, selection, and view tools. It calls shared
[Project](../engine/project/README.md), [World](../engine/world/README.md) and
[Assets](../engine/assets/README.md) services rather than duplicating their rules.

- [Document, view, and window lifetimes](document-lifetimes.md)
- [Commands and viewport](commands-and-viewport.md)
- [Editor UI guide](../guides/editor-ui.md)
