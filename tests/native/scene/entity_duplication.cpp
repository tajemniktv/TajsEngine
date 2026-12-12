#include "tests/support/environment.h"
#include "engine/scene/authoring.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/document_validation.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/engine_content.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace DirectX;
using namespace tajs;
using namespace tajs::scene;

using tajs::test::require;

template <class Operation> void rejects(Operation operation, char const* message) {
    try {
        operation();
    } catch (std::exception const&) {
        return;
    }
    throw std::runtime_error(message);
}

bool near(float first, float second) { return std::abs(first - second) < .0001F; }

std::string encode_scene(assets::AssetId id, std::string name, SceneDocument const& document) {
    assets::AssetRecord const record{
        .id = id, .name = std::move(name), .payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{document})};
    return assets::encode_native_asset(record, {});
}

SceneDocument decode_scene(std::string_view text) { return assets::decode_native_asset(text, {}).get<assets::SceneAsset>()->graph; }

void same_matrix(FXMMATRIX first, CXMMATRIX second, char const* message) {
    for (unsigned row = 0; row < 4; ++row) {
        require(XMVector4NearEqual(first.r[row], second.r[row], XMVectorReplicate(.0001F)), message);
    }
}

EntityId child(EntityWorld const& world, EntityId parent, std::string_view name) {
    auto const found = std::ranges::find_if(world.entities(), [&](EntityId id) {
        return world.get<ParentComponent>(id).entity == parent && world.get<NameComponent>(id).value == name;
    });
    require(found != world.entities().end(), "Expected a named child in the duplicated hierarchy.");
    return *found;
}

void edit_instance(EntityWorld& authored, assets::AssetDatabase const& database, PropertyEdit const& edit) {
    auto const before = resolve_scene_instances(authored, database);
    auto       changed = before.graph;
    require(apply_property_edit(changed, edit), "The fixture property edit must change its inherited component.");
    require(store_scene_edits(authored, before, changed), "An inherited component edit must retain override intent.");
}

struct RuntimeCounter {
    int value = 0;
};

void local_hierarchy_preserves_affine_data_and_resources() {
    assets::AssetDatabase database;
    auto const            mesh = tajs::assets::engine_primitive_id(assets::PrimitiveKind::Box);
    auto const            material = database.create("Shared surface", assets::MaterialAsset{});
    auto const            slot = database.find(mesh)->get<assets::StaticMeshAsset>()->slots.front().identifier();

    SceneDocument world;
    auto const    parent = world.insert({.name = "Parent", .position = {4, -2, 3}, .id = 10});
    auto const    root = world.insert({.name = "Assembly", .position = {1, 2, -1}, .id = 20, .parent = parent});
    auto const    body = world.insert({.name = "Body", .position = {0, 1, 0}, .id = 30, .parent = root});
    auto const    camera = world.insert({.name = "Lens", .position = {0, 0, 2}, .id = 40, .parent = body});
    auto const    sun = world.insert({.name = "Sun", .id = 50, .parent = root});
    auto const    environment = world.insert({.name = "Environment", .id = 60, .parent = root});
    auto const    unrelated = world.insert({.name = "Unrelated", .id = 70});
    auto const    name_collision = world.insert({.name = "Assembly Copy", .id = 80});
    world.set<StaticMeshComponent>(body, {.mesh = mesh, .materials = {{std::string(slot), material}}, .casts_shadows = false});
    world.set<ColliderComponent>(body, {.kind = ColliderComponent::Kind::Mesh, .dimensions_m = {1, 2, 3}, .mesh = mesh});
    world.set<ScriptComponent>(body, {.source = "Scripts/fixture.tajs"});
    world.set<CameraComponent>(camera, {.vertical_fov_degrees = 43.F});
    world.set<LightComponent>(sun, {.kind = LightKind::Directional});
    world.set<Environment>(environment, {.strength = 2.F, .yaw_degrees = 27.F});
    world.set<RuntimeCounter>(root, {7});
    world.set<RuntimeCounter>(unrelated, {11});
    world.active_camera = camera;
    world.active_sun = sun;
    world.active_environment = environment;
    world.patch<TransformComponent>(parent, [](auto& transform) {
        XMStoreFloat4x4(&transform.local_basis, XMMatrixScaling(-2, 3, 4) * XMMatrixRotationY(.4F));
        transform.local_basis._12 += .35F;
    });
    world.patch<TransformComponent>(root, [](auto& transform) {
        XMStoreFloat4x4(&transform.local_basis, XMMatrixScaling(1, 2, .5F) * XMMatrixRotationZ(.3F));
        transform.local_basis._31 += .2F;
        transform.authored_rotation_degrees = XMFLOAT3{0, 0, 17.188734F};
    });
    std::array const order{camera, unrelated, root, environment, parent, body, name_collision, sun};
    world.reorder(order);
    auto const             previous = world;
    auto const             previous_text = encode_native_graph(world);
    auto const             original_count = world.size();
    auto const             asset_count = database.records().size();
    auto const             previous_references = graph_asset_references(world);
    EntityTransforms const before(world);

    auto const duplicate = duplicate_entity(world, root);
    auto const duplicate_body = child(world, duplicate, "Body");
    auto const duplicate_camera = child(world, duplicate_body, "Lens");
    auto const duplicate_sun = child(world, duplicate, "Sun");
    auto const duplicate_environment = child(world, duplicate, "Environment");
    require(world.size() == original_count + 5 && world.get<NameComponent>(duplicate).value == "Assembly Copy 2" &&
                world.get<ParentComponent>(duplicate).entity == parent,
            "Duplicate creates the entire local subtree with a unique root name under the same parent.");
    std::array const copies{duplicate_camera, duplicate, duplicate_environment, duplicate_body, duplicate_sun};
    require(std::ranges::equal(world.entities().first(original_count), order) &&
                std::ranges::equal(world.entities().subspan(original_count), copies),
            "Duplication must preserve existing rows and the copied subtree's relative document order, even before-parent rows.");
    require(world.active_camera == camera && world.active_sun == sun && world.active_environment == environment,
            "Duplicating active camera and lighting components must not change Level selectors.");
    require(world.get<RuntimeCounter>(root).value == 7 && world.get<RuntimeCounter>(unrelated).value == 11 &&
                !world.has<RuntimeCounter>(duplicate),
            "Existing runtime extensions survive the transaction, while duplicates contain authored components only.");
    EntityTransforms const after(world);
    std::array const       pairs{std::pair{root, duplicate}, std::pair{body, duplicate_body}, std::pair{camera, duplicate_camera},
                                 std::pair{sun, duplicate_sun}, std::pair{environment, duplicate_environment}};
    for (auto const& [source, copy] : pairs) {
        auto const& old_transform = previous.get<TransformComponent>(source);
        auto const& new_transform = world.get<TransformComponent>(copy);
        require(copy >= previous.next_entity_id && copy < first_inherited_entity_id &&
                    old_transform.position.x == new_transform.position.x && old_transform.position.y == new_transform.position.y &&
                    old_transform.position.z == new_transform.position.z &&
                    std::ranges::equal(
                        old_transform.local_basis.m, new_transform.local_basis.m,
                        [](auto const& a, auto const& b) { return std::ranges::equal(a, b); }),
                "Copies need fresh authored IDs and unchanged affine local values.");
        same_matrix(before.world(*before.index(source)), after.world(*after.index(copy)),
                    "Duplication under a transformed parent must preserve every copied world transform, including shear and reflection.");
    }
    auto const& copied_rotation = world.get<TransformComponent>(duplicate).authored_rotation_degrees;
    require(copied_rotation && copied_rotation->z == previous.get<TransformComponent>(root).authored_rotation_degrees->z,
            "The chosen Euler angle representation must survive duplication.");
    auto const& copied_mesh = world.get<StaticMeshComponent>(duplicate_body);
    require(copied_mesh.mesh == mesh && !copied_mesh.materials.empty() && copied_mesh.materials.front().material == material &&
                !copied_mesh.casts_shadows && world.get<ColliderComponent>(duplicate_body).mesh == mesh &&
                world.get<ScriptComponent>(duplicate_body).source == world.get<ScriptComponent>(body).source &&
                world.get<CameraComponent>(duplicate_camera).vertical_fov_degrees == 43.F &&
                world.get<Environment>(duplicate_environment) == world.get<Environment>(environment),
            "All supported persistent components and shared resource references must be copied.");
    require(database.records().size() == asset_count && graph_asset_references(world) == previous_references,
            "Duplicating scene entities must not create assets or change the set of referenced resources.");
    auto without_copies = world;
    for (auto const id : copies) {
        without_copies.erase(id);
    }
    without_copies.next_entity_id = previous.next_entity_id;
    require(encode_native_graph(without_copies) == previous_text,
            "Every source and unrelated entity must retain its original persistent identity, name, components, and order.");
    auto const next_copy = duplicate_entity(world, root);
    require(world.get<NameComponent>(next_copy).value == "Assembly Copy 3", "Repeated duplication must choose another unused copy name.");

    auto const level_id = assets::new_asset_id();
    auto const encoded = encode_scene(level_id, "Duplicated hierarchy", world);
    auto const reopened = decode_scene(encoded);
    require(encode_scene(level_id, "Duplicated hierarchy", reopened) == encoded,
            "Copied hierarchy, affine transforms, components, document order, and selectors must survive save/reopen.");
    validate_authored_scene(reopened, database);
}

struct LinkedFixture {
    LinkedFixture() {
        EntityWorld source;
        auto const  source_root = create_entity(source, database, EntityTemplate::Group, {});
        set_entity_name(source, source_root, "Lamp");
        bulb = create_entity(source, database, EntityTemplate::PointLight, {0, 2, 0});
        set_entity_name(source, bulb, "Bulb");
        source.set<ParentComponent>(bulb, {source_root});
        auto const body = create_entity(source, database, EntityTemplate::Box, {});
        set_entity_name(source, body, "Body");
        source.set<ParentComponent>(body, {source_root});
        lamp = database.create("Lamp", assets::SceneAsset{scene::SceneDocument{std::move(source)}});

        EntityWorld fixture;
        frame = create_entity(fixture, database, EntityTemplate::Camera, {});
        set_entity_name(fixture, frame, "Fixture");
        auto const nested = place_scene_instance(fixture, database, lamp, {1, 0, 0}, frame);
        set_entity_name(fixture, nested, "Lamp");
        assembly = database.create("Fixture", assets::SceneAsset{scene::SceneDocument{std::move(fixture)}});
    }

    void edit_source(assets::AssetId asset, PropertyEdit edit) {
        auto source = database.find(asset)->get<assets::SceneAsset>()->graph;
        require(apply_property_edit(source, edit), "The fixture source must change.");
        replace_scene_graph(database, asset, std::move(source));
    }

    assets::AssetDatabase database;
    assets::AssetId       lamp, assembly;
    EntityId              bulb = 0, frame = 0;
};

void linked_copies_retain_source_and_independent_overrides() {
    LinkedFixture fixture;
    SceneDocument world;
    auto const    original = place_scene_instance(world, fixture.database, fixture.assembly, {3, 0, 2});
    auto const    accent = create_entity(world, fixture.database, EntityTemplate::PointLight, {0, 4, 0});
    set_entity_name(world, accent, "Local accent");
    world.set<ParentComponent>(accent, {original});
    auto       resolved = resolve_scene_instances(world, fixture.database);
    auto const original_frame = child(resolved.graph, original, "Fixture");
    auto const original_lamp = child(resolved.graph, child(resolved.graph, original_frame, "Lamp"), "Lamp");
    auto const original_bulb = child(resolved.graph, original_lamp, "Bulb");
    world.active_camera = original_frame;
    edit_instance(world, fixture.database, {original_bulb, "light.intensity", "250"});
    auto const original_link = world.get<LinkedSceneInstance>(original);
    auto const original_size = world.size();
    auto const assets_before = fixture.database.records().size();

    auto const duplicate = duplicate_entity(world, original);
    auto const duplicate_accent = child(world, duplicate, "Local accent");
    require(world.size() == original_size + 2 && world.get<LinkedSceneInstance>(duplicate) == original_link &&
                world.get<LinkedSceneInstance>(original) == original_link && !world.has<CameraComponent>(duplicate) &&
                world.active_camera == original_frame && duplicate_accent != accent,
            "A linked copy retains the source, exact override paths, local children, and selectors without baking inherited components.");
    require(std::ranges::all_of(world.entities(), [](EntityId id) { return id < first_inherited_entity_id; }) &&
                fixture.database.records().size() == assets_before,
            "Linked duplication stores only authored IDs and never creates a Composition asset.");
    resolved = resolve_scene_instances(world, fixture.database);
    auto const duplicate_frame = child(resolved.graph, duplicate, "Fixture");
    auto const duplicate_lamp = child(resolved.graph, child(resolved.graph, duplicate_frame, "Lamp"), "Lamp");
    auto const duplicate_bulb = child(resolved.graph, duplicate_lamp, "Bulb");
    require(original_lamp != duplicate_lamp && original_bulb != duplicate_bulb &&
                near(resolved.graph.get<LightComponent>(duplicate_bulb).properties.intensity, 250),
            "New instance identities must produce independent nested member IDs while retaining the original override values.");
    edit_instance(world, fixture.database, {duplicate_bulb, "light.intensity", "310"});
    fixture.edit_source(fixture.lamp, {fixture.bulb, "light.intensity", "180"});
    fixture.edit_source(fixture.lamp, {fixture.bulb, "light.color.b", "0.4"});
    fixture.edit_source(fixture.lamp, {fixture.bulb, "transform.position.y", "3"});
    fixture.edit_source(fixture.assembly, {fixture.frame, "camera.fov", "71"});
    resolved = resolve_scene_instances(world, fixture.database);
    require(near(resolved.graph.get<LightComponent>(original_bulb).properties.intensity, 250) &&
                near(resolved.graph.get<LightComponent>(duplicate_bulb).properties.intensity, 310) &&
                near(resolved.graph.get<LightComponent>(original_bulb).properties.color.z, .4F) &&
                near(resolved.graph.get<LightComponent>(duplicate_bulb).properties.color.z, .4F) &&
                near(resolved.graph.get<TransformComponent>(duplicate_bulb).position.y, 3) &&
                near(resolved.graph.get<CameraComponent>(original_frame).vertical_fov_degrees, 71) &&
                near(resolved.graph.get<CameraComponent>(duplicate_frame).vertical_fov_degrees, 71),
            "Copies must follow nested source edits and inherited root components while preserving independent local overrides.");
    auto const render = extract_render_world(world, fixture.database);
    require(render.sections.size() == 2 && render.sections[0].mesh == render.sections[1].mesh,
            "Duplicated linked assemblies must share their source mesh geometry.");

    auto const text = encode_scene(assets::new_asset_id(), "Linked duplicates", world);
    auto const reopened = decode_scene(text);
    auto const reopened_projection = resolve_scene_instances(reopened, fixture.database);
    require(reopened.get<LinkedSceneInstance>(duplicate) == world.get<LinkedSceneInstance>(duplicate) &&
                child(reopened_projection.graph, duplicate_lamp, "Bulb") == duplicate_bulb &&
                near(reopened_projection.graph.get<LightComponent>(duplicate_bulb).properties.intensity, 310),
            "Linked source paths, copied member identities, and independent overrides must survive save/reopen.");
    validate_authored_scene(reopened, fixture.database);
}

struct FailingCopy {
    static inline bool fail = false;
    int                value = 0;
    explicit FailingCopy(int initial = 0) : value(initial) {}
    FailingCopy(FailingCopy const& other) : value(other.value) {
        if (fail) {
            throw std::runtime_error("Injected runtime extension copy failure.");
        }
    }
    FailingCopy& operator=(FailingCopy const&) = default;
    FailingCopy(FailingCopy&&) noexcept = default;
    FailingCopy& operator=(FailingCopy&&) noexcept = default;
};

void rejected_duplication_preserves_original_world() {
    EntityWorld world;
    auto const  root = world.insert({.name = "Root"});
    world.insert({.name = "Child", .parent = root});
    auto const unchanged = [&](auto operation, char const* message) {
        auto const encoded = encode_native_graph(world);
        auto const cursor = world.registry().cursor();
        auto const handle = world.handle(root);
        rejects(operation, message);
        require(encode_native_graph(world) == encoded && !world.registry().changed_since(cursor) && world.handle(root) == handle,
                "Rejected duplication must preserve records, allocation, revisions, and runtime handles.");
    };
    unchanged([&] { duplicate_entity(world, 0); }, "A missing selection must be rejected.");
    unchanged([&] { duplicate_entity(world, 1234); }, "An unknown entity must be rejected.");
    unchanged([&] { duplicate_entity(world, first_inherited_entity_id + 1); }, "Inherited IDs must be rejected.");

    auto projection = world;
    projection.scene_projection = true;
    auto const projected_cursor = projection.registry().cursor();
    rejects([&] { duplicate_entity(projection, root); }, "A resolved projection must never be duplicated into persistent records.");
    require(projection.scene_projection && projection.size() == world.size() && !projection.registry().changed_since(projected_cursor),
            "Rejected projected duplication must leave the projection unchanged.");

    world.next_entity_id = first_inherited_entity_id - 1;
    unchanged([&] { duplicate_entity(world, root); }, "Insufficient persistent ID capacity must reject the entire subtree.");
    world.next_entity_id = 3;
    world.set<FailingCopy>(root, FailingCopy{9});
    FailingCopy::fail = true;
    try {
        unchanged([&] { duplicate_entity(world, root); }, "A failed extension copy must reject the staged transaction.");
    } catch (...) {
        FailingCopy::fail = false;
        throw;
    }
    FailingCopy::fail = false;
    require(world.get<FailingCopy>(root).value == 9, "A failed staged copy cannot modify the existing runtime extension.");
    world.each<NameComponent>([&](EntityId id, NameComponent const&) {
        if (id == root) {
            unchanged([&] { duplicate_entity(world, root); }, "Duplication cannot replace a world during active component iteration.");
        }
    });

    auto const child_id = child(world, root, "Child");
    world.set<ParentComponent>(root, {child_id});
    auto const invalid_cursor = world.registry().cursor();
    rejects([&] { duplicate_entity(world, root); }, "A malformed cyclic hierarchy must be rejected without traversing forever.");
    require(world.size() == 2 && world.next_entity_id == 3 && !world.registry().changed_since(invalid_cursor),
            "Malformed source hierarchy rejection must leave the original world untouched.");
}

void history_restores_subtree_and_never_reuses_branch_ids() {
    auto       database = std::make_shared<assets::AssetDatabase>();
    auto       original = create_default_scene();
    auto const root = create_entity(original, *database, EntityTemplate::Group, {});
    auto const light = create_entity(original, *database, EntityTemplate::PointLight, {0, 2, 0});
    original.set<ParentComponent>(light, {root});
    auto const              original_size = original.size();
    auto const              camera = original.active_camera;
    ProjectAuthoringSession session;
    session.reset({}, database);
    auto const level = session.add_scene(std::move(original), "Duplicate history", {}, {}, true);
    auto       edited = *session.find_scene(level)->document;
    auto const duplicate = duplicate_entity(edited, root);
    auto const duplicate_child = child(edited, duplicate, "Point Light");
    auto const high_water = edited.next_entity_id;
    auto const change = session.commit({.scene = level, .document = std::move(edited)});
    require(change.documents == std::vector{DocumentKey{DocumentKind::Scene, level}} && session.can_undo(),
            "A duplicated subtree must be one Level authoring transaction.");
    session.restore(HistoryDirection::Undo);
    auto const& undone = *session.find_scene(level)->document;
    require(undone.size() == original_size && !undone.contains(duplicate) && !undone.contains(duplicate_child) &&
                undone.next_entity_id >= high_water && undone.active_camera == camera && !session.can_undo() && session.can_redo(),
            "One Undo removes the whole copy, preserves selectors, and retains the persistent ID high-water mark.");
    session.restore(HistoryDirection::Redo);
    auto const& redone = *session.find_scene(level)->document;
    require(redone.size() == original_size + 2 && child(redone, duplicate, "Point Light") == duplicate_child &&
                redone.active_camera == camera,
            "Redo restores the same subtree with its original copied identities and parent relationships.");
    session.restore(HistoryDirection::Undo);
    auto       branched = *session.find_scene(level)->document;
    auto const branch_copy = duplicate_entity(branched, root);
    require(branch_copy >= high_water && child(branched, branch_copy, "Point Light") >= high_water,
            "A new history branch must never reuse the discarded duplicate's persistent IDs.");
    session.commit({.scene = level, .document = std::move(branched)});
    require(!session.can_redo() && !session.find_scene(level)->document->contains(duplicate),
            "A new duplication branch replaces Redo without reviving the discarded subtree.");
    auto const text = encode_scene(level, "Duplicate history", *session.find_scene(level)->document);
    auto const reopened = decode_scene(text);
    require(reopened.contains(branch_copy) && !reopened.contains(duplicate) && reopened.next_entity_id > high_water,
            "Saving and reopening a branched duplicate retains the non-reused identities.");
}
} // namespace

TEST(SceneEntityDuplication, LocalHierarchyPreservesAffineDataAndResources) { local_hierarchy_preserves_affine_data_and_resources(); }

TEST(SceneEntityDuplication, LinkedCopiesRetainSourceAndIndependentOverrides) { linked_copies_retain_source_and_independent_overrides(); }

TEST(SceneEntityDuplication, RejectedDuplicationPreservesOriginalWorld) { rejected_duplication_preserves_original_world(); }

TEST(SceneEntityDuplication, HistoryRestoresSubtreeAndNeverReusesBranchIds) { history_restores_subtree_and_never_reuses_branch_ids(); }
