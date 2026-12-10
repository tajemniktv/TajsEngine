# ECS, transforms, and scene publication

[World](README.md)

TajsECS owns entities, typed component pools, queries, change tracking, and
deferred structural edits. Persistent authored IDs outlive transient ECS handles.
An ECS world copy has its own identity so it cannot reuse handles from the source.

The entity graph owns topology and local affine transforms. Transform evaluation
resolves parents first, rejects invalid hierarchies, and publishes immutable
results keyed by transform-relevant revisions. Reparenting and parent deletion
validate the proposed world placement before committing graph changes.

For rendering, World resolves authored links and extracts evaluated values and
asset handles in a snapshot. The snapshot can outlive subsequent authoring edits
and does not become an alternative authored graph. See the [ECS API reference](../../reference/tajs-ecs.md).
