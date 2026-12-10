# World

[Architecture](../architecture.md)

**Owns:** authored entities and hierarchy, transform evaluation, Level and
Composition graph semantics, and the boundary between those graphs and
their consumers. Assets owns reusable asset records and derived-data caching.
Project owns durable publication, including authoritative `Bulk/` payloads.
Renderer consumes an evaluated snapshot rather than editing the World.

## Subsystems

| Board Area | Status and reference |
| --- | --- |
| World / ECS & transforms | Implemented: [TajsECS contract](../tajs-ecs.md), [entity graph](../../engine/entity_graph/entity_graph.h), [transform evaluation](../../engine/entity_graph/transforms.cpp). |
| World / Levels & compositions | Implemented contract: [Levels and Compositions](levels-and-compositions.md). |
| World / Lifecycle & persistence | Authoring and revision-checked publication exist: [asset and Level authoring](../asset-authoring.md). Isolated Play is intended work, tracked in [#146](https://github.com/tajemniktv/TajsEngine/issues/146); this is not a claim that the full runtime lifecycle is implemented. |
| World / Streaming & partition | Intended: one logical world can have bounded resident cells. Cell membership and streaming are tracked in [#51](https://github.com/tajemniktv/TajsEngine/issues/51) and [#52](https://github.com/tajemniktv/TajsEngine/issues/52); the on-disk and lifecycle decisions do not follow from the current Level format. |

## Boundaries

- The authored graph is the saved source of truth. A resolved view, an ECS
  handle, a render snapshot and a future Play instance are not interchangeable
  with the authored document.
- Source edits affect linked instances, while an instance override affects
  only that placement. Runtime changes should not persist as authoring edits
  without an explicit operation.
- Keep the World contracts independent of the Editor's docking, selection, and
  window lifetime. Keep rendering decisions out of authored entity storage.
