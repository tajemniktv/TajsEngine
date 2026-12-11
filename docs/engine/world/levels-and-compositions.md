# Levels and Compositions

[World](README.md) · [Authoring and file formats](../../guides/asset-authoring.md)

A **Level** is an authored place: it owns its placed entities and scene
selections. A **Composition** is a reusable authored entity graph: place it
where needed, preserve the link, and override individual properties without
copying or editing the source for every placement.

## Current contract

- Levels and Compositions use the same ECS-backed graph storage. Levels add
  active camera, environment, and directional light selections. Durable
  authored IDs survive serialization; process-local ECS handles do not.
- An authored Level stores local entities and linked placements with source IDs
  and sparse property overrides. Link resolution creates a transient view.
  With one source root, that root resolves to the local placement ID. With
  multiple roots, the local placement remains a wrapper; resolved source members
  use IDs derived from the placement and nested source path. Do not rely on the
  same resolved root ID across a change in source root count. The editor writes
  edits through authored operations, not by saving the resolved graph.
- Source structure stays authoritative while linked. A local override affects
  its placement; reverting restores the source value. Detachment deliberately
  converts the placement into local authored entities.
- Identity and transform belong to the entity, not its component sections. In the
  Outliner, blank-space Add creates a local root; Add child creates a local
  entity at its parent's origin where local structure is editable. Inherited
  members retain source-owned structure.
- Project authoring owns undo, validation, and revision-checked saves. The
  renderer receives an evaluated snapshot and does not maintain a second
  authored graph. A Level's identity and placement are independent of any open
  editor tab.
- Terrain foliage belongs to a specific local terrain placement in a Level.
  The Level stores durable instance IDs, mesh references and terrain-local
  positions. World extraction resolves the current height and publishes shared
  Static Mesh instances. Holes suppress those instances without removing their
  authored placements.

## Source interfaces

- [Level document](../../../engine/scene/document.h) and
  [graph storage](../../../engine/entity_graph/entity_graph.h).
- [Composition resolution and authored edits](../../../engine/scene/composition.cpp),
  [project authoring session](../../../engine/project/project_authoring_session.cpp),
  and [render-world extraction](../../../engine/scene/render_world.cpp).

## Intended design, not current behavior

A running World will be instantiated from authored data, with its own lifetime
and runtime handles. A large World may stream cells without making each cell a
separate Level in the editor. See the [World partition](partition.md)
rather than treating today's Level/Composition file formats as a runtime or
partitioning spec.
