# World

[Engine](../README.md)

A World is internal live ECS state owned by an independent session. A session
instantiates its root and linked content into the same World. An independent
preview can own its own World. The Play lifecycle is tracked in
[#146](https://github.com/tajemniktv/TajsEngine/issues/146).

[ECS](../../../engine/ecs/) owns the storage primitives.
[Entity graph](../../../engine/entity_graph/) and [scene](../../../engine/scene/)
own authored entities, hierarchy, transform evaluation, and link semantics.
[Project](../project/README.md) coordinates persistence, and
[Assets](../assets/README.md) owns reusable asset records. Renderer consumes an
evaluated snapshot.

- [Scenes and linked instances](levels-and-compositions.md)
- [ECS, transforms, and scene publication](ecs-and-publication.md)
- [World partition](partition.md)
