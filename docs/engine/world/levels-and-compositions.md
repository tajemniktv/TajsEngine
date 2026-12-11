# Scenes and linked instances

[World](README.md) · [Scene authoring](../../guides/asset-authoring.md)

A Scene is an authored entity graph with optional active camera, environment,
directional light, and terrain foliage settings. A Scene can open in its own
viewport, serve as the startup Scene, and appear as a linked instance. Each
role uses the same durable 128-bit Scene ID and project draft.

- A containing Scene owns each placement's local entity ID, pose, and sparse
  property overrides. The source Scene owns its entity IDs and structure.
  New Scene placements have an anchor for their local pose. A legacy
  single-root placement retains its merged root and local pose after upgrade.
- A resolved member's identity derives from the placement ID and the path of
  authored Scene and entity IDs. Process-local ECS handles belong to the live
  graph. A resolved projection supplies evaluated entities for editing and
  publication. Saves retain the authored graph, source IDs, and overrides.
- Local property edits use the containing draft. Edit Source in Context
  presents the selected placement using its source values in the containing
  viewport. Edits resolve back to the source draft. Preview invalidation flows
  to dependent views through the link graph.
- Project authoring owns revisions, history, validation, and publication.
  A source-scoped undo can skip unrelated transactions and keeps
  multi-document transactions atomic. Save targets the edited Scene, with
  required dependencies included for a valid saved snapshot.
- Terrain foliage records contain durable instance IDs, mesh references and
  terrain-local positions. Publication resolves the terrain height and shares
  mesh resources. Holes suppress those instances without removing their
  authored placements.

The project reader supports legacy Levels and Composition assets. Explicit
upgrade publishes `.tscene` documents and the startup Scene reference together
using the native project transaction. The graph schema preserves existing
placement identity, pose and override paths through conversion.

## Source interfaces

- [Scene document](../../../engine/entity_graph/scene_document.h) and
  [graph storage](../../../engine/entity_graph/entity_graph.h)
- [Linked Scene resolution](../../../engine/scene/composition.cpp),
  [project authoring session](../../../engine/project/project_authoring_session.cpp),
  and [render-world extraction](../../../engine/scene/render_world.cpp)
