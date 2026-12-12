#include "tests/support/environment.h"
#include "engine/entity_graph/entity_graph.h"
#include "engine/entity_graph/native_graph.h"

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace tajs::scene;
using namespace DirectX;

using tajs::test::require;

template <class Function> void rejects(Function&& function, char const* message) {
    bool rejected = false;
    try {
        std::forward<Function>(function)();
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, message);
}

void near(XMFLOAT3 actual, XMFLOAT3 expected, char const* message) {
    require(std::abs(actual.x - expected.x) < .0001F && std::abs(actual.y - expected.y) < .0001F &&
                std::abs(actual.z - expected.z) < .0001F,
            message);
}

void near_matrix(FXMMATRIX actual, CXMMATRIX expected, char const* message) {
    for (unsigned row = 0; row < 4; ++row) {
        require(XMVector4NearEqual(actual.r[row], expected.r[row], XMVectorReplicate(.0001F)), message);
    }
}

struct RuntimeCounter {
    int value;
};

void verify_native_storage() {
    EntityWorld world;
    auto const  lamp = world.insert({.name = "Lamp"});
    auto const  empty = world.insert({.name = "Empty"});
    auto const  handle = world.handle(lamp);
    require(world.registry().size() == 2 && world.registry().count<NameComponent>() == 2 && world.registry().count<LightComponent>() == 0,
            "Entity storage must consist of independent typed component pools.");
    auto record = world.record(lamp);
    record.components.light = LightComponent{};
    world.replace(record);
    require(world.handle(lamp) == handle && world.registry().count<LightComponent>() == 1,
            "Record publication preserves the runtime handle while adding a sparse component.");
    record.name = "Detached draft";
    record.components.light->properties.intensity = 700;
    require(world.get<NameComponent>(lamp).value == "Lamp" && world.get<LightComponent>(lamp).properties.intensity == 120,
            "A detached record cannot silently mutate native ECS storage.");
    world.set<RuntimeCounter>(lamp, {9});
    world.replace(record);
    require(world.get<RuntimeCounter>(lamp).value == 9, "Authored record edits retain independently registered runtime components.");

    auto const before = world.registry().cursor();
    rejects(
        [&] {
            world.patch<NameComponent>(lamp, [](NameComponent& name) {
                name.value = "Discarded";
                throw std::runtime_error("Cancelled edit");
            });
        },
        "A throwing patch must propagate its error.");
    require(world.get<NameComponent>(lamp).value == "Detached draft" && !world.registry().changed_since(before),
            "Throwing component edits must leave values and consumer revisions unchanged.");
    rejects([&] { world.patch<PersistentIdentity>(lamp, [](auto& identity) { identity.id = 999; }); },
            "Persistent identity changes must be rejected.");
    require(world.persistent_id(handle) == lamp && world.contains(lamp), "Rejected identity edits retain the lookup mapping.");

    auto const renderer = world.registry().cursor();
    auto const physics = renderer;
    require(world.remove<LightComponent>(lamp), "Removing a component must succeed once.");
    require(world.registry().structure_changed_since(renderer) && world.registry().structure_changed_since(physics) &&
                world.registry().changed_since<LightComponent>(renderer),
            "Independent consumers must both see removal, even after the final component row disappears.");
    require(world.erase(empty) && world.handle(lamp) == handle && world.registry().valid(handle),
            "Deleting another entity must preserve existing live handles.");
    require(!world.contains(empty) && !world.try_get<NameComponent>(empty), "Destroyed persistent IDs must not resolve.");
    rejects([&] { world.insert({.name = "Duplicate", .id = lamp}); }, "Duplicate persistent IDs must be rejected before publication.");
}

void verify_world_ownership() {
    EntityWorld source;
    auto const  first = source.insert({.name = "First"});
    auto const  second = source.insert({.name = "Second"});
    auto const  source_handle = source.handle(first);
    auto        copy = source;
    require(!copy.registry().valid(source_handle) && copy.persistent_id(copy.handle(first)) == first,
            "World copies preserve persistent IDs but reject source-world runtime handles.");
    copy.patch<NameComponent>(first, [](auto& name) { name.value = "Copy"; });
    require(source.get<NameComponent>(first).value == "First", "Simulation and preview worlds must own independent storage.");

    auto const old_second = source.handle(second);
    auto const cursor = source.registry().cursor();
    source.reorder(std::array{second, first});
    require(source.index(second) == 0 && source.handle(second) == old_second && source.registry().structure_changed_since(cursor),
            "Changing document order invalidates order-dependent consumers without changing identities.");
    rejects([&] { source.reorder(std::array{first, first}); }, "Order permutations may not repeat IDs.");
    require(source.index(second) == 0, "A rejected permutation must preserve the previous order.");

    auto const copied_handle = copy.handle(first);
    auto       moved = std::move(copy);
    require(moved.registry().valid(copied_handle), "Moving a world must transfer handle ownership.");
    require(copy.empty() && copy.registry().empty(), "A moved-from scene world must remain a valid empty world.");
    copy.insert({.name = "Reused world"});
    require(!copy.registry().valid(copied_handle), "Reusing a moved-from world cannot reclaim transferred handles.");
    source = moved;
    require(!source.registry().valid(source_handle) && !source.registry().valid(copied_handle),
            "Replacing a world invalidates old handles and remains independent of its source.");
}

void verify_structural_guards() {
    EntityWorld source;
    EntityWorld destination;
    auto const  source_id = source.insert({.name = "Source"});
    auto const  destination_id = destination.insert({.name = "Destination"});
    auto const  source_handle = source.handle(source_id);
    auto const  destination_handle = destination.handle(destination_id);
    auto const  source_cursor = source.registry().cursor();
    auto const  destination_cursor = destination.registry().cursor();

    auto const unchanged = [&] {
        require(source.registry().valid(source_handle) && destination.registry().valid(destination_handle) &&
                    source.get<NameComponent>(source_id).value == "Source" &&
                    destination.get<NameComponent>(destination_id).value == "Destination" &&
                    !source.registry().changed_since(source_cursor) && !destination.registry().changed_since(destination_cursor),
                "Rejected moves must preserve both worlds, their handles, and consumer revisions.");
    };
    rejects([&] { destination.each<NameComponent>([&](EntityId, NameComponent const&) { destination = std::move(source); }); },
            "Moving into a world with an active query must be rejected.");
    unchanged();
    rejects([&] { destination.patch<NameComponent>(destination_id, [&](NameComponent&) { destination = std::move(source); }); },
            "Moving into a world with an active patch must be rejected.");
    unchanged();
    rejects([&] { source.each<NameComponent>([&](EntityId, NameComponent const&) { destination = std::move(source); }); },
            "Moving from a world with an active query must be rejected.");
    unchanged();

    // reserve() requests this exact order capacity in the standard library used by
    // the engine. A rejected insert must never reallocate it before checking guards.
    EntityWorld bounded;
    bounded.reserve(1);
    bounded.insert({.name = "Only"});
    auto const order = bounded.entities();
    auto const first = order.front();
    auto const before_insert = bounded.registry().cursor();
    rejects([&] { bounded.each<NameComponent>([&](EntityId, NameComponent const&) { bounded.insert({.name = "Rejected"}); }); },
            "Structural insert inside a native query must be rejected.");
    require(bounded.entities().data() == order.data() && bounded.size() == 1 && bounded.entities().front() == first &&
                !bounded.registry().changed_since(before_insert),
            "Rejected inserts must preserve existing document-order spans and revisions.");

    destination = std::move(source);
    require(destination.registry().valid(source_handle) && !destination.registry().valid(destination_handle) && source.empty(),
            "An accepted move assignment transfers handles and leaves the source reusable.");
}

void verify_transform_system() {
    EntityWorld world;
    auto const  child = world.insert({.name = "Child", .position = {1, 2, 3}, .id = 42, .parent = 17});
    auto const  parent = world.insert({.name = "Parent", .position = {2, 3, 4}, .id = 17});
    world.patch<TransformComponent>(parent, [](auto& transform) { XMStoreFloat4x4(&transform.local_basis, XMMatrixScaling(-2, 3, 4)); });
    EntityTransforms first(world);
    near(first.position(*first.index(child)), {0, 9, 16}, "Transform systems must resolve parents independently of document ordering.");
    auto const evaluations = world.transform_system().evaluation_count();
    world.patch<NameComponent>(parent, [](auto& name) { name.value = "Renamed"; });
    EntityTransforms renamed(world);
    require(world.transform_system().evaluation_count() == evaluations,
            "Changing unrelated component values must reuse the evaluated hierarchy.");
    auto renamed_record = world.record(parent);
    renamed_record.name = "Record rename";
    world.replace(std::move(renamed_record));
    static_cast<void>(EntityTransforms(world));
    require(world.transform_system().evaluation_count() == evaluations,
            "Record-based edits must preserve unchanged transform component revisions.");
    world.patch<TransformComponent>(parent, [](auto& transform) { transform.position.x = 5; });
    EntityTransforms updated(world);
    near(updated.position(*updated.index(child)), {3, 9, 16}, "An ancestor edit must update descendant world transforms.");
    near(first.position(*first.index(child)), {0, 9, 16}, "Previously published transform snapshots remain immutable.");
    require(world.transform_system().evaluation_count() == evaluations + 1, "Changed transforms must rebuild the hierarchy once.");

    auto             copy = world;
    EntityTransforms copied(copy);
    near(copied.position(*copied.index(child)), {3, 9, 16}, "Copied-world caches must resolve against the copied world's epoch.");
    auto const before_invalid = world.registry().cursor();
    rejects([&] { set_local_scale_axis(world, child, 0, 0); }, "Singular scales must be rejected.");
    rejects([&] { reparent(world, parent, child); }, "Hierarchy cycles must be rejected.");
    require(!world.registry().changed_since(before_invalid), "Rejected hierarchy edits cannot publish partial state.");

    auto const child_handle = world.handle(child);
    auto const child_world = updated.world(*updated.index(child));
    remove_entity(world, parent);
    require(world.handle(child) == child_handle && world.get<ParentComponent>(child).entity == 0,
            "Deleting a parent must promote children without replacing their live identities.");
    EntityTransforms promoted(world);
    near_matrix(promoted.world(*promoted.index(child)), child_world, "Promotion must preserve affine world placement.");
}

void verify_codec_and_projections() {
    EntityWorld world;
    auto const  id = world.insert({.name = "Saved light", .id = 71});
    world.set<LightComponent>(id, LightComponent{});
    auto const saved = encode_native_graph(world);
    auto const loaded = decode_native_graph(saved);
    require(encode_native_graph(loaded) == saved && loaded.next_entity_id == 72 && loaded.has<LightComponent>(id),
            "Native scenes must round-trip the existing schema and persistent IDs from ECS pools.");
    require(!loaded.registry().valid(world.handle(id)), "Reopened scenes must not reuse runtime world identity.");
    rejects([&] { decode_native_graph(R"({"schema_version":4,"next_entity_id":1,"entities":[{"id":4}]})"); },
            "Decoding must reject an invalid saved allocator rather than silently repair it.");
    rejects([&] { decode_native_graph(R"({"schema_version":4,"next_entity_id":1,"entities":[{"id":0}]})"); },
            "Zero persisted IDs must not be converted to allocated entities.");
    rejects([&] { decode_native_graph(R"({"schema_version":2,"next_entity_id":6,"entities":[{"id":5}]})"); },
            "A graph with an obsolete schema must be rejected even when its IDs are valid.");
    rejects([&] { decode_native_graph(R"({"schema_version":3,"next_entity_id":1,"entities":[]})"); },
            "An empty graph must still use the current schema.");

    EntityWorld projected;
    projected.scene_projection = true;
    auto const derived = first_inherited_entity_id + 123;
    projected.insert({.name = "Inherited", .id = derived});
    require(projected.next_entity_id == 1 && projected.persistent_id(projected.handle(derived)) == derived,
            "Composition IDs must map to compact runtime slots without consuming the authored ID allocator.");
    static_cast<void>(validate_graph(projected));
    rejects([&] { encode_native_graph(projected); }, "Resolved projections must never be saved as authored documents.");
}
} // namespace

TEST(EcsWorld, NativeStorage) { verify_native_storage(); }

TEST(EcsWorld, WorldOwnership) { verify_world_ownership(); }

TEST(EcsWorld, StructuralGuards) { verify_structural_guards(); }

TEST(EcsWorld, TransformSystem) { verify_transform_system(); }

TEST(EcsWorld, CodecAndProjections) { verify_codec_and_projections(); }
