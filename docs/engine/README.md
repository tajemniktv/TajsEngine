# Engine

[Architecture](../architecture.md)

The engine contains the shared state and services used by Editor, command-line
authoring, and capture. It does not depend on those hosts.

| System | Owns |
| --- | --- |
| [Foundation](foundation/README.md) | Common value types and native platform adapters |
| [Project](project/README.md) | Authoring sessions, project settings, and durable publication |
| [World](world/README.md) | ECS, authored graphs and transforms, and evaluated world data |
| [Assets](assets/README.md) | Content identities, import, native payloads, and derived data |
| [Graphics](graphics/README.md) | GPU devices, resources, submission, and presentation |
| [Renderer](renderer/README.md) | Scene and view evaluation, techniques, and image products |
| [Environment](environment/README.md) | Terrain and sky data and their producer/consumer boundaries |
| [TajsUI](tajs-ui/README.md) | Reusable widgets, layout, input, and semantics |
| [Runtime & Simulation](runtime/README.md) | Fixed-step simulation, physics, navigation and animation; future isolated Play |
