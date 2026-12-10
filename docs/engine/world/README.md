# World

[Engine](../README.md)

World owns authored entities, hierarchy, transform evaluation, Level and
Composition graph semantics, and publication of evaluated scene data.
[ECS](../../../engine/ecs/) owns the storage primitives; [entity graph](../../../engine/entity_graph/)
and [scene](../../../engine/scene/) give them authored meaning.
[Project](../project/README.md) coordinates persistence and [Assets](../assets/README.md)
owns reusable asset records. Renderer consumes an evaluated snapshot rather than
editing World.

- [Levels and Compositions](levels-and-compositions.md)
- [ECS, transforms, and scene publication](ecs-and-publication.md)
- [World partition](partition.md)
