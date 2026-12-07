# TajsECS

TajsECS is the native entity storage used by the editor, scene authoring, previews,
and runtime scene consumers. The portable core is an original C++23 implementation
using only the standard library. Synapse informed the architectural comparison;
no Synapse source was copied and no ECS dependency was added.

## Ownership and boundaries

| Layer | Responsibility |
| --- | --- |
| [`engine/ecs/`](../engine/ecs/) | Runtime handles, typed sparse-set pools, queries, revisions, and deferred commands; no scene or graphics dependencies |
| [`EntityWorld`](../engine/entity_graph/entity_graph.h) | Scene identity, document order, required components, hierarchy operations, and authored record conversion |
| [`LevelDocument`](../engine/scene/document.h) | An `EntityWorld` plus active camera, environment, and sun selections |
| [`ProjectAuthoringSession`](../engine/project/project_authoring_session.h) | Validated drafts, undo/redo transactions, saved baselines, and project publication |
| [`RenderWorldSnapshot`](../engine/scene/render_world.h) | Evaluated geometry, material values, transforms, and lights with resources retained for the renderer |

An `EntityWorld` owns one `ecs::World`. Components live in its typed pools.
`EntityRecord` is a detached value for serialization and staged edits; editing a
record does not mutate the world until `replace` publishes it. There is no mutable
`objects` vector alongside the registry. The renderer receives an evaluated
snapshot, so GPU submission does not retain pointers into mutable ECS pools.

Assets, materials, project settings, GPU resources, and editor widgets keep their
existing owners. A component references a shared asset by its persistent asset ID;
placing a light does not require creating an asset or Composition.

### Updating engine code

| Previous operation | Native ECS operation |
| --- | --- |
| Iterate the live entity-record vector | Use `entities()` for document order or `each<T...>` for matching components |
| Change fields through a mutable entity record | Use `patch<T>` or `set<T>` so consumers observe the change |
| Read an entire record for an inspector or codec | Use `record(id)`; the returned value is an owned snapshot |
| Publish a staged record | Use `replace(record)`; existing runtime handles and unrelated component types survive |
| Replace a complete authored document | Use `replace_all(records)` and reacquire runtime handles afterward |
| Keep a row index as identity | Keep the durable `EntityId`; resolve its current index or runtime handle when needed |

Existing graph schema 2 and 3 files continue to load. Saving writes the existing
authored schema, so this storage migration does not require rewriting project
assets or Levels.

## Identity and world lifetimes

Scene identity and storage identity have separate contracts:

| Identity | Use |
| --- | --- |
| `scene::EntityId` | Durable identity within a scene/Composition context; used by parent links, editor selection, native files, and authoring commands |
| `ecs::Entity` | Process-local `{slot, generation, world}` handle; accepted only by its owning world lifetime |
| `ecs::ChangeCursor` | A consumer's observed `{epoch, revision, structural_revision}`; never serialized |

Use `world.valid(handle)` to test a runtime handle. Its boolean conversion only
tests that its fields have a nonempty shape. Destroying an entity increments its
slot generation before reuse; an exhausted generation retires the slot instead
of wrapping. A handle from another world cannot alias a live entity with the same
slot and generation.

`EntityWorld::handle(id)` resolves a durable ID to its current runtime handle.
`persistent_id(handle)` returns zero for an invalid or foreign handle. Reacquire
handles by durable ID after replacing a document or restoring an undo snapshot.

| Operation | Handle and cursor behavior |
| --- | --- |
| Set, patch, attach, or remove a component | Entity handle remains valid; revisions describe the change |
| Copy a world | Pools and component values are copied; the copy gets a fresh epoch and rejects source handles; source handles remain valid in the source |
| Copy-assign or replace the complete world | Previous destination handles expire; the replacement has its own epoch |
| Move a world | Existing handles follow the transferred storage; the source becomes a usable empty world with a fresh epoch |
| Swap worlds | Handles follow their storage and epoch into the other object |
| Clear the core world | All handles expire, a new epoch is assigned, and revisions restart |
| Reorder a scene document | Handles remain valid; the structural revision changes |

`entities()` returns a borrowed span in document order. Insertion, erasure,
reordering, reservation, or replacement can invalidate that span or its indices.
After a reorder, obtain new transform row indices for the new order. An already
retained `EntityTransforms` remains a valid snapshot of its previous order.

Copying invokes each component's copy constructor. It does not recursively clone
objects behind pointers or remap runtime handles embedded in arbitrary components.
Use durable IDs for scene relationships. For a deliberate low-level clone remap,
`entity_at_slot` resolves the copied slot into the destination epoch; it is not a
substitute for validating a stale handle. Moves and swaps can throw and explicitly
use `noexcept(false)`.

## Core component access

The core is available through the `Tajs::ECS` CMake interface target and
`engine/ecs/world.h`. A component must be copy constructible and have nonthrowing
move construction, move assignment, and destruction. Types are unqualified value
types. Copy construction may throw. These constraints allow cloning, safe dense
relocation, and commits after allocation has been prepared.

```cpp
#include "engine/ecs/commands.h"

struct Position { float x = 0; };
struct Velocity { float x = 0; };
struct Health { int value = 100; };

void update(tajs::ecs::World& world, float seconds) {
    world.each<Position, Velocity>([&](tajs::ecs::Entity entity,
                                     Position const&, Velocity const& velocity) {
        auto const distance = velocity.x * seconds;
        world.patch<Position>(entity, [distance](Position& position) {
            position.x += distance;
        });
    });

    tajs::ecs::CommandBuffer commands(world);
    world.each<Health>([&](tajs::ecs::Entity entity, Health const& health) {
        if (health.value <= 0) {
            commands.destroy(entity);
        }
    });
    commands.playback(world);
}

void create_example() {
    tajs::ecs::World world;
    world.reserve(1024);
    world.reserve<Position>(1024);
    auto const entity = world.create();
    world.set(entity, Position{1});
    world.emplace<Velocity>(entity, 2.0F);
    world.set(entity, Health{});
    update(world, 0.016F);
}
```

`get<T>` returns `T const&`; `try_get<T>` returns `T const*` or null.
`has<T>` and `contains<T>` are equivalent. There is no unrestricted mutable read.
`set<T>` inserts or replaces a component. `emplace<T>` rejects an existing
component. `patch<T>` copies a component into a private draft, invokes the callback,
and commits after it returns successfully. A throwing callback leaves that
component and its revision unchanged. Writes back into the same world from inside
a patch callback are rejected, including writes through a captured reference.
External side effects and shared mutable payloads are not rolled back.

Every successful core `set` or `patch` records a change, even when the resulting
value compares equal. Callers that want to suppress a no-op should compare first.
Removing an absent component from a valid entity is a no-op. Component access and
mutation reject stale handles; `try_get` returns null and `destroy` returns false.

References and pointers are short-lived borrows. Pool growth, removal, replacement,
world reset, and world replacement can invalidate them. Allocation preparation can
invalidate references even when an operation later fails without changing logical
membership, values, or revisions. Do not retain component pointers in renderer
snapshots, editor selections, or deferred commands.

### Queries and deferred work

`each<A, B>(callback)` visits the intersection of the requested pools, iterating
the smallest pool. Callback arguments are `(Entity, A const&, B const&)`.
`each<>(callback)` visits all live entities. Query order is unspecified and can
change after removals; scene document order is a separate facility.

Nested queries are supported. Structural writes are rejected until all queries
on that world finish: creation, destruction, insertion/removal of components,
reserve/preparation, reordering, clearing, and replacement must be deferred.
Replacing or patching an existing component is allowed. Queries observe live
content, so a callback's value edits may affect later callbacks; they are not
snapshot iteration or a thread synchronization mechanism. Use external
synchronization for concurrent access.

`CommandBuffer` binds to one world epoch and stores `set`, `remove`, `destroy`, or
copyable callables passed to `defer`. Playback runs outside queries. Successful
commands are consumed; if one throws, it and its successors remain queued. Earlier
successful commands stay applied. Custom callbacks can also have effects before
throwing. Playback checks the epoch before and after each command, so resetting
the world inside a command is reported as an error even for the final command.
Appending, clearing, or reentering playback during playback is rejected.

This buffer is not an atomic undo transaction. `ProjectAuthoringSession` owns that
contract. `EntityWorld::registry()` exposes the core registry as const to protect
its durable-ID index: scene structural changes use scene operations after a query,
instead of bypassing them through a mutable core command buffer.

## Change tracking

Each consumer keeps its own cursor; reading changes never clears another
consumer's state. The available checks are:

- `changed_since(cursor)` for any logical world change or epoch change.
- `structure_changed_since(cursor)` for creation, deletion, component membership,
  explicit structure marks, or epoch changes.
- `changed_since<T>(cursor)` for changes to that pool, including removal of its
  final component.
- `revision<T>(entity)` for a surviving component's last write, or zero if absent.
- `each_changed<A, B>(cursor, callback)` for current matching entities whose
  participating components changed; an epoch mismatch yields all current matches.

Removed entities and removed components cannot appear in `each_changed`. A
consumer maintaining membership must handle the structural cursor separately.
For example, a simple publication cache can rebuild on structural changes and
update individual surviving values otherwise:

```cpp
struct PositionCache {
    std::unordered_map<tajs::ecs::Entity, Position, tajs::ecs::EntityHash> values;
    tajs::ecs::ChangeCursor observed{};

    void publish(tajs::ecs::World const& world) {
        auto const current = world.cursor();
        if (world.structure_changed_since(observed)) {
            values.clear();
            world.each<Position>([&](auto entity, Position const& value) {
                values.insert_or_assign(entity, value);
            });
        } else {
            world.each_changed<Position>(observed, [&](auto entity, Position const& value) {
                values.insert_or_assign(entity, value);
            });
        }
        observed = current;
    }
};
```

Take the observation cursor before processing and advance it only after successful
processing. Retain the full cursor, including the epoch; revision numbers alone
are not comparable across world lifetimes. The example assumes externally
synchronized reads and leaves its old cursor available for retry if publication
throws.

`prepare<T>(entity)` reserves a missing component's storage without adding it.
`ensure_revision_capacity(count)` checks revision exhaustion. Scene record commits
use these before moving prepared values into pools. They are low-level preflight
facilities, not a general rollback transaction or permission to retain old borrows.

## Storage and cost model

Each component type has a dense value vector, dense entity slots, per-row
revisions, and a sparse slot-to-row lookup. Removal swaps the final row into the
removed row and repairs its lookup. The moved component retains its own revision.
There is no archetype migration or hardware-specific segmented layout.

| Operation | Cost, excluding component-specific work |
| --- | --- |
| Handle validation | Constant time |
| Component lookup or existing-value replacement | Expected constant time for the type lookup, then direct sparse indexing |
| Entity creation or component insertion | Amortized constant time; growth can relocate dense storage or initialize a larger sparse lookup |
| Component removal | Expected constant time with swap/pop |
| Entity destruction | Visits every registered component pool, including empty pools |
| `each<T...>` | Scans the smallest pool and checks the other requested pools |
| `each_changed<T...>` | Skips unchanged pools early; otherwise scans the smallest participating pool and checks row revisions |
| World copy | Copies entity bookkeeping, dense values, sparse lookups, and component-owned values |
| Scene erase or reorder | Also updates the separate document-order vector and ID index; linear in document size in the worst case |

Sparse lookup memory depends on the highest slot addressed by each pool, not only
its live component count. `pool_stats()` reports type names, live size, dense
capacity, revisions, and allocated vector storage. It excludes allocations inside
components and container/allocator overhead. Type names are implementation-defined
diagnostics, not durable schema identifiers.

`each_changed` avoids repeated type-map lookup per row; it is not a dirty-entity
queue and does not promise work proportional to the number of changes. `patch`
copies its component, so components with large owned values need measurement.

## Scene components and authored data

Every scene entity has `PersistentIdentity`, `NameComponent`, `TransformComponent`,
and `ParentComponent`. These components cannot be removed through `EntityWorld`,
and the persistent ID cannot be changed. Parent links use durable entity IDs;
zero means the document root.

The existing authored schema supports static meshes, lights, cameras,
environments, colliders, scripts, and linked Composition instances. Native codecs
write that schema from detached records and rebuild typed pools when loading.
Runtime handles, epochs, pool ordering, and change cursors never enter native files.

```cpp
tajs::scene::EntityWorld scene;
auto const lamp = scene.insert({.name = "Lamp"});
scene.set<tajs::scene::LightComponent>(lamp, {});
scene.patch<tajs::scene::LightComponent>(lamp, [](auto& light) {
    light.properties.intensity = 250.0F;
});
```

The same generic `set`, `get`, `patch`, and `each` APIs accept additional runtime
component types. World copies preserve these component values, and replacing an
authored record preserves unrelated runtime components already on that entity.
The fixed authored codec does not serialize arbitrary custom components.
`replace_all` and decoding rebuild from authored records, so runtime-only data must
be recreated by its owner. `replace_all` invalidates existing runtime handles,
retains the projection flag, and preserves the allocator's high-water mark unless
its caller explicitly restores a declared allocator value. Adding a persistent
component requires deliberate schema, validation, authoring, and codec work.

Use scene authoring operations for semantic edits. Direct component setters track
storage changes but do not validate the entire hierarchy or asset catalog.
`reparent` preserves world placement and rejects cycles; `remove_entity` promotes
children while preserving their affine world placement. Bare `erase` only removes
that entity. Level operations additionally maintain active selections.

### Authoring duplication

`duplicate_entity(authored, root)` in `engine/scene/authoring.h` duplicates the
authored subtree and returns its new root ID. It allocates fresh persistent IDs,
remaps internal parents, and preserves local affine transforms, descendant names,
shared asset references, and relative document order. The new root keeps its parent
and receives an unused `Name Copy`, `Name Copy 2`, etc. Level active selections
remain unchanged.

Linked Composition copies retain their source and exact override paths; resolution
derives new member identities from the copied instance ID. The operation rejects
resolved projections and inherited members. Edit the source or detach first.

Duplication stages a complete world and commits only after validation. Existing
entities retain their persistent data and runtime extensions, but the world epoch
changes on success, so reacquire runtime handles. Only the supported persistent
components in `EntityRecord` are attached to the new entities. The editor commits
the result as one session history entry; Undo/Redo preserves copied identities and
new history branches retain the allocator's high-water mark.

### Transform evaluation

`EntityTransforms` retains an immutable evaluated hierarchy snapshot indexed by
document order. Its owning `TransformSystem` reuses that snapshot until the world
epoch/structural revision, transform pool, or parent pool changes. Renaming an
entity or replacing an existing light value does not rebuild transforms.
Any structural change currently invalidates this cache, including unrelated
component membership changes.

Reevaluation rebuilds the hierarchy; it does not update only dirty descendant
subtrees. Existing readers retain their prior snapshot. Proposed hierarchy edits
can be evaluated before committing them, and `evaluation_count()` exposes rebuilds
for tests and diagnostics.

### Compositions and overrides

A linked Composition remains a source asset plus sparse property overrides on an
authored instance. Resolution produces ECS entities with identities derived from
the instance and complete nested source path. The resolved world carries
`composition_projection` metadata and origin mappings for authoring operations.

Editing a resolved inherited component records its differences back into the
instance's overrides. Editing the source propagates through links on subsequent
resolution. Source structure remains authoritative: deleting or reparenting an
inherited member requires editing the source or detaching the instance. Removing
an instance removes its resolved members; detaching materializes local entities
with authored IDs and removes the source link. Overrides targeting removed source
members remain dormant rather than binding to a replacement member.

Expanded projections cannot be saved as authored Levels or Composition assets.
Store Composition edits before staging or saving. ECS changes the live storage
without removing these reuse, identity, and persistence rules.

### Renderer publication

`extract_render_world` queries native mesh and light pools and uses evaluated
transforms. It resolves Composition links when needed. Sections are ordered by
document index and primitive index; local lights are ordered by document index.
An `is_sorted` check avoids sorting already ordered output. Component removal and
reattachment therefore cannot silently change publication order or local-shadow
budget priority.

Snapshots copy evaluated values and retain shared geometry/texture resources.
Removing an entity or replacing a source world does not invalidate an already
published snapshot. Extraction currently creates a complete snapshot; core change
tracking does not imply incremental GPU publication or a renderer dirty list.

## Build and validation

See the [migration validation report](tajs-ecs-validation.md) for native test,
capture-parity, sanitizer, and benchmark results.

The full engine retains its Windows x64 requirements. The core can be built
independently with a C++23 compiler and the repository's CMake minimum version:

```sh
cmake -S . -B cmake-build-ecs -DTAJS_ECS_ONLY=ON -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build cmake-build-ecs --config Release
ctest --test-dir cmake-build-ecs -C Release --output-on-failure
```

`TAJS_ECS_ONLY` returns before configuring the Windows engine, editor, renderer,
and shader toolchain. It builds `tajs_ecs_core_test` when `BUILD_TESTING` is enabled
and always builds `tajs_ecs_benchmark`. For the full engine, use the existing
development preset:

```sh
cmake --preset development
cmake --build --preset development
ctest --test-dir cmake-build-clang-development -R "^ecs\." --output-on-failure
```

| CTest name | Coverage |
| --- | --- |
| `ecs.core` | Handle lifetimes, pools/joins, independent cursors, failed patches/copies, query guards, deferred failure handling, and a randomized reference model |
| `ecs.world` | Durable identity, required/runtime components, scene copy/move behavior, hierarchy cache invalidation, affine edits, and native codec boundaries |
| `ecs.publication` | Native primitive/light extraction after pool relocation, save/reopen ordering, independent worlds, and snapshot resource lifetime |

The existing scene, Composition, project authoring, storage, renderer, and editor
tests remain integration gates; the three ECS tests do not replace them.

The benchmark accepts `[entity-count] [iterations]`, for example:

```sh
./cmake-build-ecs/tajs_ecs_benchmark 100000 20
```

With no arguments it uses 10,000 and 100,000 entities and ten iterations. Output is
CSV with checksums and timings for reserved creation, joined queries, tracked
patches at 0/1/10/100 percent densities, changed-row scans/queries, cloning, and
destruction. Reservation is outside the creation timing. Use the appropriate
configuration subdirectory and `.exe` on multi-configuration Windows builds.
Compare optimized builds on the same hardware and workload; these measurements
are not engine frame-time or cross-engine performance claims.

## Current limits

TajsECS provides storage, queries, revision tracking, and explicit deferred work.
It does not provide a parallel system scheduler, access-dependency inference,
archetype/chunk storage, change-event queues, automatic custom-component
persistence, automatic embedded-handle remapping, or world streaming. Collider
and Script components remain authored data rather than a new physics or scripting
execution system. Authoring transactions and full-world copies can replace epochs;
runtime consumers must respect that boundary instead of retaining old handles.

Further work should follow measured workloads and concrete engine features. The
current contracts make those additions possible without maintaining a second
mutable entity model.
