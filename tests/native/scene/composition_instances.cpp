#include "tests/support/environment.h"
#include "engine/scene/authoring.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/document_validation.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/scene/render_world.h"
#include "engine/project/project_authoring_session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using namespace tajs::scene;
namespace fs = std::filesystem;

void expect(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Operation> void rejects(Operation operation, char const* message) {
    try {
        operation();
    } catch (std::exception const&) {
        return;
    }
    throw std::runtime_error(message);
}

bool close(float first, float second) { return std::abs(first - second) < 0.0001F; }

EntityRecord entity(EntityWorld const& graph, EntityId id) {
    if (!graph.contains(id)) {
        throw std::runtime_error("Expected fixture entity was not resolved.");
    }
    return graph.record(id);
}

EntityId child(EntityWorld const& graph, EntityId parent, std::string_view name) {
    auto const found = std::ranges::find_if(graph.entities(), [&](EntityId id) {
        return graph.get<ParentComponent>(id).entity == parent && graph.get<NameComponent>(id).value == name;
    });
    if (found == graph.entities().end()) {
        throw std::runtime_error("Expected fixture child was not resolved.");
    }
    return *found;
}

EntityId lamp_part(EntityWorld const& graph, EntityId placement, std::string_view name) {
    return child(graph, child(graph, placement, "Lamp"), name);
}

SceneDocument round_trip_scene(SceneDocument const& document) {
    assets::AssetRecord const record{.id = assets::new_asset_id(),
                                     .name = "Linked fixture",
                                     .payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{document})};
    return assets::decode_native_asset(assets::encode_native_asset(record, {}), {}).get<assets::SceneAsset>()->graph;
}

void edit_instance(EntityWorld& graph, assets::AssetDatabase const& database, PropertyEdit const& edit) {
    auto const before = resolve_scene_instances(graph, database);
    auto       changed = before.graph;
    expect(apply_property_edit(changed, edit), "Fixture property edit must change the evaluated entity.");
    expect(store_scene_edits(graph, before, changed), "A changed evaluated entity must produce an authored edit.");
}

struct Lamp {
    Lamp() {
        EntityWorld graph;
        root = create_entity(graph, database, EntityTemplate::Group, {});
        set_entity_name(graph, root, "Lamp");
        body = create_entity(graph, database, EntityTemplate::Box, {});
        set_entity_name(graph, body, "Body");
        reparent(graph, body, root);
        bulb = create_entity(graph, database, EntityTemplate::PointLight, {0, 2, 0});
        set_entity_name(graph, bulb, "Bulb");
        reparent(graph, bulb, root);
        material = database.create("Brass", assets::MaterialAsset{});
        mesh = entity(graph, body).components.static_mesh->mesh;
        auto const& slots = database.find(mesh)->get<assets::StaticMeshAsset>()->slots;
        set_material_slot(graph, body, slots.front().identifier(), material);
        source = database.create("Lamp", assets::SceneAsset{scene::SceneDocument{std::move(graph)}});
    }

    void edit(PropertyEdit const& edit) {
        auto graph = database.find(source)->get<assets::SceneAsset>()->graph;
        expect(apply_property_edit(graph, edit), "Fixture source edit must change its graph.");
        replace_scene_graph(database, source, std::move(graph));
    }

    assets::AssetDatabase database;
    assets::AssetId       source, material, mesh;
    EntityId              root = 0, body = 0, bulb = 0;
};

void source_updates_and_local_overrides() {
    Lamp          lamp;
    SceneDocument level;
    auto const    first = place_scene_instance(level, lamp.database, lamp.source, {-3, 0, 0});
    auto const    second = place_scene_instance(level, lamp.database, lamp.source, {3, 0, 0});
    auto          before = resolve_scene_instances(level, lamp.database);
    auto const    first_bulb = lamp_part(before.graph, first, "Bulb");
    auto const    second_bulb = lamp_part(before.graph, second, "Bulb");
    auto const    first_body = lamp_part(before.graph, first, "Body");
    expect(first != second && first_bulb != second_bulb && level.size() == 2 && before.graph.size() == 8,
           "Two linked placements retain independent identities while storing only their authored roots.");
    auto const world = extract_render_world(level, lamp.database);
    expect(world.sections.size() == 2 && world.lights.size() == 2 && world.sections[0].mesh == world.sections[1].mesh,
           "The renderer resolves linked members while keeping the mesh geometry shared.");

    edit_instance(level, lamp.database, {first_bulb, "light.intensity", "250"});
    edit_instance(level, lamp.database, {first_bulb, "transform.position.x", "0.25"});
    lamp.edit({lamp.bulb, "light.intensity", "180"});
    lamp.edit({lamp.bulb, "light.color.b", "0.5"});
    lamp.edit({lamp.bulb, "transform.position.y", "3"});
    auto resolved = resolve_scene_instances(level, lamp.database);
    expect(lamp_part(resolved.graph, first, "Bulb") == first_bulb && lamp_part(resolved.graph, second, "Bulb") == second_bulb &&
               lamp_part(resolved.graph, first, "Body") == first_body,
           "Source property edits preserve all resolved member identities.");
    auto const& overridden = entity(resolved.graph, first_bulb);
    auto const& inherited = entity(resolved.graph, second_bulb);
    expect(close(overridden.components.light->properties.intensity, 250) && close(inherited.components.light->properties.intensity, 180) &&
               close(overridden.components.light->properties.color.z, .5F) && close(inherited.components.light->properties.color.z, .5F),
           "A local intensity override preserves its value while source color changes reach both lights.");
    expect(close(overridden.position.x, .25F) && close(overridden.position.y, 3) && close(entity(resolved.graph, first).position.x, -3),
           "A local translation axis override leaves the other axes inherited and the instance placement independent.");

    lamp.edit({lamp.bulb, "light.intensity", "250"});
    lamp.edit({lamp.bulb, "light.intensity", "300"});
    resolved = resolve_scene_instances(level, lamp.database);
    expect(close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 250),
           "An explicit override survives the source temporarily matching its value.");
    auto restored = round_trip_scene(level);
    resolved = resolve_scene_instances(restored, lamp.database);
    expect(lamp_part(resolved.graph, first, "Bulb") == first_bulb &&
               close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 250),
           "Saving and reopening retains linked member identity and explicit override intent.");
    expect(revert_scene_overrides(restored, lamp.database, first_bulb), "Revert must remove the selected member's overrides.");
    resolved = resolve_scene_instances(restored, lamp.database);
    expect(close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 300) &&
               close(entity(resolved.graph, first_bulb).position.x, 0) && close(entity(resolved.graph, first).position.x, -3),
           "Revert restores source properties while preserving instance placement.");

    expect(detach_scene_instance(restored, lamp.database, first), "Detach must turn a linked instance into editable local entities.");
    resolved = resolve_scene_instances(restored, lamp.database);
    auto const detached_bulb = lamp_part(resolved.graph, first, "Bulb");
    expect(!entity(restored, first).composition && detached_bulb < first_inherited_entity_id &&
               entity(restored, second).composition.has_value(),
           "Detach retains the root ID, allocates authored child IDs, and leaves sibling instances linked.");
    lamp.edit({lamp.bulb, "light.intensity", "400"});
    resolved = resolve_scene_instances(restored, lamp.database);
    expect(close(entity(resolved.graph, detached_bulb).components.light->properties.intensity, 300) &&
               close(entity(resolved.graph, second_bulb).components.light->properties.intensity, 400),
           "Detached entities keep their values while linked instances continue following the source.");
    auto const detached_world = extract_render_world(restored, lamp.database);
    expect(detached_world.sections[0].mesh == detached_world.sections[1].mesh, "Detaching the assembly retains shared mesh references.");
}

void nesting_and_structure() {
    Lamp        lamp;
    EntityWorld fixture;
    auto const  root = create_entity(fixture, lamp.database, EntityTemplate::Group, {});
    set_entity_name(fixture, root, "Fixture");
    auto const left = place_scene_instance(fixture, lamp.database, lamp.source, {-2, 0, 0}, root);
    auto const right = place_scene_instance(fixture, lamp.database, lamp.source, {2, 0, 0}, root);
    set_entity_name(fixture, left, "Left lamp");
    set_entity_name(fixture, right, "Right lamp");
    auto const    fixture_source = lamp.database.create("Twin fixture", assets::SceneAsset{scene::SceneDocument{fixture}});
    SceneDocument level;
    auto const    placed = place_scene_instance(level, lamp.database, fixture_source, {0, 0, 5});
    auto          resolved = resolve_scene_instances(level, lamp.database);
    auto const    fixture_root = child(resolved.graph, placed, "Fixture");
    auto const    placed_left = child(resolved.graph, fixture_root, "Left lamp");
    auto const    placed_right = child(resolved.graph, fixture_root, "Right lamp");
    auto const    left_bulb = lamp_part(resolved.graph, placed_left, "Bulb");
    auto const    right_bulb = lamp_part(resolved.graph, placed_right, "Bulb");
    edit_instance(level, lamp.database, {left_bulb, "light.intensity", "90"});
    lamp.edit({lamp.bulb, "light.intensity", "200"});
    resolved = resolve_scene_instances(level, lamp.database);
    expect(close(entity(resolved.graph, left_bulb).components.light->properties.intensity, 90) &&
               close(entity(resolved.graph, right_bulb).components.light->properties.intensity, 200),
           "Nested source changes propagate through a fixture while outer per-member overrides remain local.");

    auto       source = lamp.database.find(lamp.source)->get<assets::SceneAsset>()->graph;
    auto const added = create_entity(source, lamp.database, EntityTemplate::PointLight, {0, 1, 0});
    set_entity_name(source, added, "Accent");
    reparent(source, added, lamp.root);
    std::vector<EntityId> order(source.entities().begin(), source.entities().end());
    std::ranges::reverse(order);
    source.reorder(order);
    replace_scene_graph(lamp.database, lamp.source, source);
    resolved = resolve_scene_instances(level, lamp.database);
    expect(lamp_part(resolved.graph, placed_left, "Bulb") == left_bulb && lamp_part(resolved.graph, placed_right, "Bulb") == right_bulb &&
               lamp_part(resolved.graph, placed_left, "Accent") != lamp_part(resolved.graph, placed_right, "Accent"),
           "Source additions and storage reordering preserve existing nested identities and give each new member its own identity.");
    remove_entity(source, added);
    replace_scene_graph(lamp.database, lamp.source, std::move(source));
    resolved = resolve_scene_instances(level, lamp.database);
    expect(std::ranges::none_of(resolved.graph.entities(),
                                [&](EntityId id) { return resolved.graph.get<NameComponent>(id).value == "Accent"; }) &&
               lamp_part(resolved.graph, placed_left, "Bulb") == left_bulb,
           "Removing a source member updates all instances without changing surviving identities.");

    auto invalid = resolved.graph;
    static_cast<void>(invalid.erase(left_bulb));
    auto const before = encode_native_graph(level);
    rejects([&] { store_scene_edits(level, resolved, invalid); }, "Deleting inherited structure requires source editing or detach.");
    expect(encode_native_graph(level) == before, "Rejected structural edits preserve the entire authored instance.");
    rejects([&] { place_scene_instance(level, lamp.database, lamp.material); }, "A linked source must be a Composition asset.");
    expect(encode_native_graph(level) == before, "Rejected placement preserves authored entities and their allocator.");

    auto cyclic = lamp.database;
    auto cyclic_graph = cyclic.find(lamp.source)->get<assets::SceneAsset>()->graph;
    place_scene_instance(cyclic_graph, cyclic, fixture_source, {}, lamp.root);
    rejects(
        [&] {
            cyclic.replace(lamp.source, assets::SceneAsset{scene::SceneDocument{cyclic_graph}});
            cyclic.validate();
            static_cast<void>(resolve_scene_instances(level, cyclic));
        },
        "Cycles through nested Composition sources must be rejected.");

    auto replacement = lamp.database.find(lamp.source)->get<assets::SceneAsset>()->graph;
    apply_property_edit(replacement, {lamp.bulb, "light.intensity", "600"});
    auto const replacement_source =
        lamp.database.create("Replacement lamp", assets::SceneAsset{scene::SceneDocument{std::move(replacement)}});
    auto replaced_fixture = fixture;
    replaced_fixture.patch<LinkedSceneInstance>(left, [&](auto& instance) { instance.source = replacement_source; });
    replace_scene_graph(lamp.database, fixture_source, std::move(replaced_fixture));
    resolved = resolve_scene_instances(level, lamp.database);
    auto const new_left = child(resolved.graph, fixture_root, "Left lamp");
    auto const new_bulb = lamp_part(resolved.graph, new_left, "Bulb");
    expect(new_left == placed_left && new_bulb != left_bulb &&
               close(entity(resolved.graph, new_bulb).components.light->properties.intensity, 600) &&
               lamp_part(resolved.graph, placed_right, "Bulb") == right_bulb,
           "Replacing a nested source keeps the placement ID and gives its new members independent identities and overrides.");
    replace_scene_graph(lamp.database, fixture_source, fixture);
    resolved = resolve_scene_instances(level, lamp.database);
    expect(lamp_part(resolved.graph, placed_left, "Bulb") == left_bulb &&
               close(entity(resolved.graph, left_bulb).components.light->properties.intensity, 90),
           "Restoring the previous nested source recovers its stable identity and dormant override intent.");
}

void source_root_pose() {
    Lamp lamp;
    auto source = lamp.database.find(lamp.source)->get<assets::SceneAsset>()->graph;
    apply_property_edit(source, {lamp.root, "transform.position.x", "2"});
    apply_property_edit(source, {lamp.root, "transform.rotation.y", "30"});
    apply_property_edit(source, {lamp.root, "transform.scale.z", "-2"});
    auto const pose = entity(source, lamp.root);
    replace_scene_graph(lamp.database, lamp.source, std::move(source));
    EntityWorld graph;
    auto const  instance = place_scene_instance(graph, lamp.database, lamp.source, {3, 0, 0});
    auto const  resolved = resolve_scene_instances(graph, lamp.database);
    auto const  placed = entity(resolved.graph, instance);
    auto const  root = child(resolved.graph, instance, "Lamp");
    auto const  member = entity(resolved.graph, root);
    bool        same_basis = true;
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            same_basis = same_basis && close(member.local_basis.m[row][column], pose.local_basis.m[row][column]);
        }
    }
    auto const transforms = EntityTransforms(resolved.graph);
    expect(close(placed.position.x, 3) && close(member.position.x, 2) && close(transforms.position(*transforms.index(root)).x, 5) &&
               same_basis && member.authored_rotation_degrees && close(member.authored_rotation_degrees->y, 30),
           "Initial placement keeps the source root's affine transform and Euler hint under the authored offset.");

    auto       more_roots = lamp.database.find(lamp.source)->get<assets::SceneAsset>()->graph;
    auto const second = create_entity(more_roots, lamp.database, EntityTemplate::Group, {});
    set_entity_name(more_roots, second, "Second root");
    replace_scene_graph(lamp.database, lamp.source, std::move(more_roots));
    auto const expanded = resolve_scene_instances(graph, lamp.database);
    EXPECT_EQ(child(expanded.graph, instance, "Lamp"), root);
    EXPECT_NE(child(expanded.graph, instance, "Second root"), root);

    auto const empty = lamp.database.create("Empty source", assets::SceneAsset{});
    auto const empty_placement = place_scene_instance(graph, lamp.database, empty, {0, 0, 9});
    auto const with_empty = resolve_scene_instances(graph, lamp.database);
    EXPECT_TRUE(with_empty.graph.contains(empty_placement));
    EXPECT_EQ(with_empty.graph.size(), expanded.graph.size() + 1U);
}

TEST(SceneCompositionInstances, RootSceneOwnsRuntimeSelections) {
    assets::AssetDatabase database;
    SceneDocument         source;
    source.active_camera = create_entity(source, database, EntityTemplate::Camera, {0, 3, 0});
    source.active_environment = create_entity(source, database, EntityTemplate::Environment, {});
    create_entity(source, database, EntityTemplate::DirectionalLight, {});
    source.navigation = NavigationSettings{.bounds = {{-1, -1, -1}, {1, 1, 1}}};
    source.patch<Environment>(source.active_environment, [](auto& value) {
        value.source = EnvironmentSource::SolidColor;
        value.strength = 2;
    });
    auto const asset = database.create("Source selections", assets::SceneAsset{source});

    SceneDocument containing;
    auto const    idle = extract_render_world(containing, database);
    auto const    placement = place_asset(containing, database, asset, {3, 0, 0});
    auto const    standalone = extract_render_world(source, database);
    EXPECT_EQ(standalone.camera_entity, source.active_camera);
    EXPECT_EQ(standalone.environment.strength, 2.F);
    auto const nested = extract_render_world(containing, database);
    EXPECT_EQ(nested.camera_entity, 0U);
    EXPECT_EQ(nested.environment.strength, idle.environment.strength);
    EXPECT_FALSE(nested.environment.encoded);
    EXPECT_EQ(nested.lights.size(), 1U);
    EXPECT_FALSE(containing.navigation.has_value());

    auto const expanded = resolve_scene_instances(containing, database);
    for (auto const& origin : expanded.origins) {
        if (origin.instance == placement && origin.path == std::vector{SceneEntityKey{asset, source.active_camera}}) {
            containing.active_camera = origin.entity;
        }
    }
    ASSERT_NE(containing.active_camera, 0U);
    EXPECT_EQ(extract_render_world(containing, database).camera_entity, containing.active_camera);
}

void direct_components_and_active_camera() {
    assets::AssetDatabase database;
    EntityWorld           source;
    auto const            fixture = create_entity(source, database, EntityTemplate::Box, {});
    set_entity_name(source, fixture, "Fixture");
    edit_entity_component(source, fixture, ComponentOperation::Attach, "point-light");
    auto const camera = create_entity(source, database, EntityTemplate::Camera, {0, 4, -2});
    set_entity_name(source, camera, "Camera");
    reparent(source, camera, fixture);
    apply_property_edit(source, {camera, "camera.fov", "37"});
    auto const    definition = database.create("Mesh and light", assets::SceneAsset{scene::SceneDocument{source}});
    SceneDocument level;
    auto const    instance = place_scene_instance(level, database, definition, {3, 0, 1});
    auto          resolved = resolve_scene_instances(level, database);
    auto const    member = child(resolved.graph, instance, "Fixture");
    expect(entity(resolved.graph, member).components.static_mesh && entity(resolved.graph, member).components.light &&
               !entity(resolved.graph, instance).components.static_mesh && !entity(resolved.graph, instance).components.light,
           "A source root keeps its mesh and light on the inherited entity, beneath the separate placement.");
    edit_instance(level, database, {member, "light.intensity", "65"});
    apply_property_edit(source, {fixture, "light.intensity", "180"});
    apply_property_edit(source, {fixture, "light.color.r", "0.4"});
    replace_scene_graph(database, definition, source);
    resolved = resolve_scene_instances(level, database);
    expect(close(entity(resolved.graph, member).components.light->properties.intensity, 65) &&
               close(entity(resolved.graph, member).components.light->properties.color.x, .4F) &&
               close(entity(resolved.graph, instance).position.x, 3),
           "Editing an instance root component preserves its local placement and other inherited component properties.");
    auto const inherited_camera = child(resolved.graph, member, "Camera");
    level.active_camera = inherited_camera;
    validate_authored_scene(level, database);
    auto       restored = round_trip_scene(level);
    auto const before = extract_render_world(restored, database).camera;
    expect(restored.active_camera == inherited_camera && close(before.vertical_fov_degrees, 37) && close(before.position.x, 3) &&
               close(before.position.y, 4) && close(before.position.z, -1),
           "A linked child camera can be the saved Level camera and resolves its source optics and world placement.");
    detach_scene_instance(restored, database, instance);
    auto const after = extract_render_world(restored, database).camera;
    expect(restored.active_camera != inherited_camera && restored.active_camera < first_inherited_entity_id &&
               entity(restored, restored.active_camera).components.camera &&
               close(after.vertical_fov_degrees, before.vertical_fov_degrees) && close(after.position.x, before.position.x) &&
               close(after.position.y, before.position.y) && close(after.position.z, before.position.z),
           "Detaching remaps the active camera to its baked entity while preserving the Level's camera view.");
    remove_entity(source, camera);
    replace_scene_graph(database, definition, std::move(source));
    rejects([&] { validate_authored_scene(level, database); }, "A source change cannot silently remove the selected Level camera.");
}

void deleting_instance_updates_level_selections() {
    assets::AssetDatabase database;
    EntityWorld           source;
    auto const            root = create_entity(source, database, EntityTemplate::Group, {});
    set_entity_name(source, root, "View rig");
    auto const add = [&](EntityTemplate kind, std::string_view name) {
        auto const id = create_entity(source, database, kind, {});
        set_entity_name(source, id, name);
        reparent(source, id, root);
    };
    add(EntityTemplate::Camera, "Camera");
    add(EntityTemplate::Environment, "Environment");
    add(EntityTemplate::DirectionalLight, "Sun");
    auto const    definition = database.create("View and lighting", assets::SceneAsset{scene::SceneDocument{std::move(source)}});
    SceneDocument level;
    auto const    first = place_scene_instance(level, database, definition, {7, 0, 0});
    auto const    second = place_scene_instance(level, database, definition, {3, 0, 0});
    auto const    local_environment = create_entity(level, database, EntityTemplate::Environment, {});
    auto const    resolved = resolve_scene_instances(level, database);
    auto const    first_rig = child(resolved.graph, first, "View rig");
    auto const    second_rig = child(resolved.graph, second, "View rig");
    level.active_camera = child(resolved.graph, first_rig, "Camera");
    level.active_environment = child(resolved.graph, first_rig, "Environment");
    auto const second_camera = child(resolved.graph, second_rig, "Camera");
    auto const erase_first = [&](SceneDocument& authored) {
        auto const before = resolve_scene_instances(authored, database);
        auto       edited = authored;
        static_cast<EntityWorld&>(edited) = before.graph;
        remove_entity(edited, first);
        expect(store_scene_edits(authored, before, edited), "Deleting a linked instance must change its owning Level.");
        validate_authored_scene(authored, database);
    };

    auto       all_owned = level;
    auto       attached = resolved.graph;
    auto const child_id = attached.insert({.name = "Tripod", .position = {2, 0, 0}, .parent = first_rig});
    expect(store_scene_edits(all_owned, resolved, attached), "Attaching a child must update the containing Scene.");
    erase_first(all_owned);
    expect(all_owned.bindings.empty() && child(all_owned, 0, "Tripod") == child_id && close(all_owned.record(child_id).position.x, 9),
           "Removing a linked placement promotes local attachments in place, keeping their identity.");
    expect(all_owned.active_camera == 0 && all_owned.active_environment == 0 && entity(all_owned, second).composition.has_value(),
           "Deleting an instance clears active camera and environment selections owned by its inherited members.");
    auto mixed = level;
    mixed.active_environment = local_environment;
    erase_first(mixed);
    expect(mixed.active_camera == 0 && mixed.active_environment == local_environment,
           "Deleting one instance preserves unrelated local and other-instance active selections.");

    auto edited = level;
    static_cast<EntityWorld&>(edited) = resolved.graph;
    edited.active_camera = second_camera;
    expect(store_scene_edits(level, resolved, edited) && level.active_camera == second_camera,
           "The Level-aware edit path also preserves explicit active component selection changes.");
    validate_authored_scene(level, database);
}

struct ProjectFixture {
    explicit ProjectFixture(fs::path const& root)
        : directory(fs::absolute(root) / assets::asset_id_string(assets::new_asset_id())), path(directory / L"Linked.tproject") {
        SceneDocument document;
        first = place_scene_instance(document, lamp.database, lamp.source, {-3, 0, 0});
        second = place_scene_instance(document, lamp.database, lamp.source, {3, 0, 0});
        auto database = lamp.database;
        level_id = database.create("Main", assets::SceneAsset{std::move(document)});
        create_native_project(path, "Linked", database, level_id);
    }

    ~ProjectFixture() {
        std::error_code error;
        static_cast<void>(fs::remove_all(directory, error));
    }

    Lamp            lamp;
    fs::path        directory, path;
    assets::AssetId level_id;
    EntityId        first = 0, second = 0;
};

void project_history_and_saving(fs::path const& root) {
    ProjectFixture          fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.path));
    auto const        id = session.open_scene(session.project()->startup_scene());
    DocumentKey const level_key{DocumentKind::Scene, id};
    DocumentKey const source_key{DocumentKind::Scene, fixture.lamp.source};
    auto              document = *session.find_scene(id)->document;
    auto const        initial = resolve_scene_instances(document, *session.database());
    auto const        first_bulb = lamp_part(initial.graph, fixture.first, "Bulb");
    auto const        second_bulb = lamp_part(initial.graph, fixture.second, "Bulb");
    edit_instance(document, *session.database(), {first_bulb, "light.intensity", "75"});
    session.commit({.scene = id, .document = std::move(document)});
    session.save(level_key);
    auto const saved_level =
        assets::encode_native_asset(session.project()->read_scene(session.project()->startup_scene()), fixture.directory);

    auto changed = std::make_shared<assets::AssetDatabase>(*session.database());
    auto source = changed->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph;
    apply_property_edit(source, {fixture.lamp.bulb, "light.intensity", "240"});
    replace_scene_graph(*changed, fixture.lamp.source, std::move(source));
    auto const result = session.commit({.database = changed});
    expect(result.documents == std::vector{source_key} && std::ranges::contains(result.render_inputs, source_key) &&
               session.dirty(source_key) && !session.dirty(level_key),
           "Source edits invalidate their render input without dirtying dependent Level documents.");
    auto resolved = resolve_scene_instances(*session.find_scene(id)->document, *session.database());
    expect(close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 75) &&
               close(entity(resolved.graph, second_bulb).components.light->properties.intensity, 240),
           "Open Level views resolve the current source draft while retaining their saved local overrides.");
    session.restore(HistoryDirection::Undo);
    resolved = resolve_scene_instances(*session.find_scene(id)->document, *session.database());
    expect(close(entity(resolved.graph, second_bulb).components.light->properties.intensity, 120) && !session.dirty(level_key),
           "Undo restores source-derived values without adding a Level transaction.");
    session.restore(HistoryDirection::Redo);
    session.save(source_key);
    expect(assets::encode_native_asset(session.project()->read_scene(session.project()->startup_scene()), fixture.directory) == saved_level,
           "Saving a Composition source must not rewrite its dependent Levels.");

    ProjectAuthoringSession closed;
    closed.reset(std::make_unique<NativeProject>(fixture.path));
    auto newer = std::make_shared<assets::AssetDatabase>(*closed.database());
    source = newer->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph;
    apply_property_edit(source, {fixture.lamp.bulb, "light.intensity", "320"});
    replace_scene_graph(*newer, fixture.lamp.source, std::move(source));
    closed.commit({.database = newer});
    closed.save(source_key);
    auto const reopened = closed.open_scene(closed.project()->startup_scene());
    resolved = resolve_scene_instances(*closed.find_scene(reopened)->document, *closed.database());
    expect(lamp_part(resolved.graph, fixture.first, "Bulb") == first_bulb &&
               close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 75) &&
               close(entity(resolved.graph, second_bulb).components.light->properties.intensity, 320) && !closed.dirty(),
           "Source-only saves reach unopened Levels on their next open and preserve their explicit overrides.");

    rejects([&] { closed.delete_scene(fixture.lamp.source); }, "A source still used by a Scene cannot be removed.");
    expect(closed.database()->find(fixture.lamp.source) && !closed.dirty(), "A rejected source deletion preserves drafts and saved state.");
}

void targeted_save_preserves_source_ownership(fs::path const& root) {
    ProjectFixture          fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.path));
    auto const        id = session.open_scene(session.project()->startup_scene());
    DocumentKey const containing_key{DocumentKind::Scene, id};
    DocumentKey const source_key{DocumentKind::Scene, fixture.lamp.source};
    auto const        original = session.project()->read_scene(session.project()->startup_scene()).revision;
    auto              changed = std::make_shared<assets::AssetDatabase>(*session.database());
    auto              source = changed->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph;
    auto const        accent = create_entity(source, *changed, EntityTemplate::PointLight, {0, 1, 0});
    set_entity_name(source, accent, "Accent");
    reparent(source, accent, fixture.lamp.root);
    replace_scene_graph(*changed, fixture.lamp.source, std::move(source));
    auto const unrelated = changed->create("Unrelated material", assets::MaterialAsset{});
    session.commit({.database = changed});
    auto       document = *session.find_scene(id)->document;
    auto const resolved = resolve_scene_instances(document, *session.database());
    auto const inherited = lamp_part(resolved.graph, fixture.first, "Accent");
    edit_instance(document, *session.database(), {inherited, "light.intensity", "85"});
    session.commit({.scene = id, .document = std::move(document)});
    rejects([&] { session.save(containing_key); }, "Save the source before publishing an override targeting a new source entity.");
    expect(session.dirty(containing_key) && session.dirty(source_key) &&
               session.project()->read_scene(session.project()->startup_scene()).revision == original,
           "A rejected containing Scene save leaves both drafts and the saved revision intact.");
    expect(session.save(source_key).documents == std::vector{source_key} && session.dirty(containing_key),
           "The source can be saved without publishing the containing Scene.");
    expect(session.save(containing_key).documents == std::vector{containing_key} && !session.dirty(containing_key) &&
               session.dirty({DocumentKind::Asset, unrelated}),
           "The containing Scene publishes its override while an unrelated asset remains dirty.");

    changed = std::make_shared<assets::AssetDatabase>(*session.database());
    source = changed->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph;
    apply_property_edit(source, {accent, "light.intensity", "220"});
    replace_scene_graph(*changed, fixture.lamp.source, std::move(source));
    session.commit({.database = changed});
    document = *session.find_scene(id)->document;
    edit_instance(document, *session.database(), {inherited, "light.intensity", "95"});
    session.commit({.scene = id, .document = std::move(document)});
    expect(session.save(containing_key).documents == std::vector{containing_key} && session.dirty(source_key),
           "An override to a saved member can be saved while unrelated edits in its source remain dirty.");
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.path));
    auto const level = reopened.open_scene(reopened.project()->startup_scene());
    auto const reloaded = resolve_scene_instances(*reopened.find_scene(level)->document, *reopened.database());
    expect(lamp_part(reloaded.graph, fixture.first, "Accent") == inherited &&
               close(entity(reloaded.graph, inherited).components.light->properties.intensity, 95) &&
               close(entity(reloaded.graph, lamp_part(reloaded.graph, fixture.second, "Accent")).components.light->properties.intensity,
                     120) &&
               !reopened.database()->find(unrelated),
           "Reopening restores the saved source and local override without the unsaved source or material edits.");
}

void source_identity_survives_history_branches(fs::path const& root) {
    ProjectFixture          fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.path));
    auto const        level = session.open_scene(session.project()->startup_scene());
    DocumentKey const source_key{DocumentKind::Scene, fixture.lamp.source};
    auto const        add_source_child = [&](std::string_view name) {
        auto       changed = std::make_shared<assets::AssetDatabase>(*session.database());
        auto       source = changed->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph;
        auto const added = create_entity(source, *changed, EntityTemplate::PointLight, {0, 1, 0});
        set_entity_name(source, added, name);
        reparent(source, added, fixture.lamp.root);
        replace_scene_graph(*changed, fixture.lamp.source, std::move(source));
        session.commit({.database = changed});
        return added;
    };

    auto const transient = add_source_child("Transient");
    session.restore(HistoryDirection::Undo);
    expect(!session.dirty(source_key) &&
               session.database()->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph.next_entity_id > transient,
           "Undo restores the saved source while retaining its allocated identity high-water mark.");
    session.restore(HistoryDirection::Redo);
    auto        resolved = resolve_scene_instances(*session.find_scene(level)->document, *session.database());
    auto const  transient_member = lamp_part(resolved.graph, fixture.first, "Transient");
    auto const* transient_origin = scene_origin(resolved, transient_member);
    expect(transient_origin && transient_origin->path.back().entity == transient,
           "Redo restores the original source identity instead of allocating a replacement.");
    session.restore(HistoryDirection::Undo);

    auto const accent = add_source_child("Accent");
    expect(accent > transient, "A new source history branch must never reuse an undone entity ID.");
    auto document = *session.find_scene(level)->document;
    resolved = resolve_scene_instances(document, *session.database());
    auto const accent_member = lamp_part(resolved.graph, fixture.first, "Accent");
    edit_instance(document, *session.database(), {accent_member, "light.intensity", "85"});
    session.commit({.scene = level, .document = std::move(document)});
    session.discard(source_key);
    resolved = resolve_scene_instances(*session.find_scene(level)->document, *session.database());
    expect(!session.dirty(source_key) && session.dirty({DocumentKind::Scene, level}) && !resolved.graph.contains(accent_member),
           "Discarding the source leaves the Level's override dormant and restores a clean source document.");
    session.restore(HistoryDirection::Undo);
    resolved = resolve_scene_instances(*session.find_scene(level)->document, *session.database());
    expect(lamp_part(resolved.graph, fixture.first, "Accent") == accent_member &&
               close(entity(resolved.graph, accent_member).components.light->properties.intensity, 85),
           "Undoing source discard restores the same member and reactivates its original override.");
    session.restore(HistoryDirection::Redo);
    expect(!session.dirty(source_key), "Redoing source discard preserves its clean saved state.");

    session.save({DocumentKind::Scene, level});
    session.reset(std::make_unique<NativeProject>(fixture.path));
    expect(session.open_scene(session.project()->startup_scene()) == level,
           "Saving dormant overrides and reopening must preserve the Level identity.");
    expect(session.database()->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph.next_entity_id > accent,
           "Saving a Level with dormant overrides persists its source's identity high-water mark even when the source is clean.");

    auto const replacement = add_source_child("Replacement");
    resolved = resolve_scene_instances(*session.find_scene(level)->document, *session.database());
    auto const replacement_member = lamp_part(resolved.graph, fixture.first, "Replacement");
    expect(replacement > accent && replacement_member != accent_member &&
               close(entity(resolved.graph, replacement_member).components.light->properties.intensity, 120) &&
               !entity(*session.find_scene(level)->document, fixture.first).composition->overrides.empty(),
           "A replacement source entity cannot inherit a dormant override from a discarded history branch.");
    session.save_all();

    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.path));
    auto const reopened_level = reopened.open_scene(reopened.project()->startup_scene());
    resolved = resolve_scene_instances(*reopened.find_scene(reopened_level)->document, *reopened.database());
    auto       source = reopened.database()->find(fixture.lamp.source)->get<assets::SceneAsset>()->graph;
    auto       database = *reopened.database();
    auto const next = create_entity(source, database, EntityTemplate::PointLight, {});
    expect(lamp_part(resolved.graph, fixture.first, "Replacement") == replacement_member &&
               close(entity(resolved.graph, replacement_member).components.light->properties.intensity, 120) && next > replacement,
           "Saving and reopening preserves the non-reused source identities and the dormant override remains isolated.");
}
} // namespace

TEST(SceneCompositionInstances, SourceUpdatesAndLocalOverrides) { source_updates_and_local_overrides(); }

TEST(SceneCompositionInstances, LocalChildrenSuppressionAndMissingMembers) {
    Lamp lamp;
    auto source = lamp.database.find(lamp.source)->get<assets::SceneAsset>()->graph;
    source.set<DataLayerComponent>(lamp.bulb, {true});
    replace_scene_graph(lamp.database, lamp.source, source);
    SceneDocument scene;
    auto const    first = place_scene_instance(scene, lamp.database, lamp.source);
    auto const    second = place_scene_instance(scene, lamp.database, lamp.source);
    auto const    before = resolve_scene_instances(scene, lamp.database);
    auto const    bulb = lamp_part(before.graph, first, "Bulb");
    auto const    body = lamp_part(before.graph, second, "Body");
    auto          edited = before.graph;
    auto const    local = edited.insert({.name = "Shade", .parent = bulb});
    ASSERT_TRUE(edited.remove<LightComponent>(bulb));
    set_entity_name(edited, bulb, "My bulb");
    ASSERT_TRUE(assign_data_layer(edited, local, bulb));
    ASSERT_TRUE(assign_data_layer(edited, body, bulb));
    ASSERT_TRUE(store_scene_edits(scene, before, edited));
    scene = round_trip_scene(scene);
    ASSERT_EQ(scene.size(), 3U);
    ASSERT_EQ(scene.bindings.size(), 3U);
    auto resolved = resolve_scene_instances(scene, lamp.database);
    EXPECT_EQ(child(resolved.graph, bulb, "Shade"), local);
    EXPECT_EQ(resolved.graph.get<LayerMembershipComponent>(body).layer, bulb);
    EXPECT_FALSE(resolved.graph.has<LightComponent>(bulb));
    EXPECT_TRUE(resolved.graph.has<LightComponent>(lamp_part(resolved.graph, second, "Bulb")));

    lamp.edit({lamp.bulb, "light.intensity", "517"});
    ASSERT_TRUE(revert_scene_overrides(scene, lamp.database, bulb, "/components/light"));
    resolved = resolve_scene_instances(scene, lamp.database);
    EXPECT_EQ(resolved.graph.get<NameComponent>(bulb).value, "My bulb");
    EXPECT_EQ(resolved.graph.get<LightComponent>(bulb).properties.intensity, 517);
    EXPECT_EQ(resolved.graph.get<LayerMembershipComponent>(local).layer, bulb);
    auto       copy = scene;
    auto const third = duplicate_entity(copy, first);
    auto const copies = resolve_scene_instances(copy, lamp.database);
    auto const copied_bulb = lamp_part(copies.graph, third, "My bulb");
    auto const copied_child = child(copies.graph, copied_bulb, "Shade");
    EXPECT_NE(copied_child, local);
    EXPECT_EQ(copies.graph.get<LayerMembershipComponent>(copied_child).layer, copied_bulb);

    // A layer can disappear while its entity remains a perfectly good parent.
    // Repair must redirect only the broken field, not the attachment or name.
    auto without_layer = lamp.database;
    auto updated = source;
    updated.remove<DataLayerComponent>(lamp.bulb);
    auto const spare = updated.insert({.name = "Spare", .parent = lamp.root});
    updated.set<DataLayerComponent>(spare, {true});
    replace_scene_graph(without_layer, lamp.source, updated);
    auto       bound = scene;
    auto const missing_layer = resolve_scene_instances(bound, without_layer);
    ASSERT_EQ(missing_layer.unresolved.size(), 1U);
    auto const next_layer = lamp_part(missing_layer.graph, first, "Spare");
    ASSERT_TRUE(repair_scene_member(bound, without_layer, missing_layer.unresolved.front(), next_layer));
    auto const rebound = resolve_scene_instances(bound, without_layer);
    EXPECT_EQ(child(rebound.graph, bulb, "Shade"), local);
    EXPECT_EQ(rebound.graph.get<NameComponent>(bulb).value, "My bulb");
    EXPECT_EQ(rebound.graph.get<LayerMembershipComponent>(local).layer, next_layer);

    auto invalid = scene;
    invalid.bindings.push_back(invalid.bindings.front());
    EXPECT_THROW(encode_native_graph(invalid), std::invalid_argument);
    invalid = scene;
    invalid.bindings.front().field = "/components/light/intensity";
    EXPECT_THROW(encode_native_graph(invalid), std::invalid_argument);
    invalid = scene;
    invalid.bindings.front().target.path.front().entity = 0;
    EXPECT_THROW(encode_native_graph(invalid), std::invalid_argument);

    auto const original = lamp.database;
    remove_entity(source, lamp.bulb);
    auto const fresh = create_entity(source, lamp.database, EntityTemplate::PointLight, {});
    set_entity_name(source, fresh, "Bulb");
    reparent(source, fresh, lamp.root);
    source.set<DataLayerComponent>(fresh, {true});
    replace_scene_graph(lamp.database, lamp.source, std::move(source));
    scene = round_trip_scene(scene);
    auto const dormant = resolve_scene_instances(scene, lamp.database);
    auto const replacement = lamp_part(dormant.graph, first, "Bulb");
    EXPECT_NE(replacement, bulb);
    EXPECT_EQ(child(dormant.graph, first, "Shade"), local);
    EXPECT_FALSE(dormant.graph.has<LayerMembershipComponent>(local));
    EXPECT_FALSE(dormant.graph.has<LayerMembershipComponent>(body));
    ASSERT_EQ(dormant.unresolved.size(), 1U);
    auto const unchanged = encode_native_graph(scene);
    EXPECT_THROW(detach_scene_instance(scene, lamp.database, first), std::invalid_argument);
    EXPECT_THROW(repair_scene_member(scene, lamp.database, dormant.unresolved.front(), lamp_part(dormant.graph, first, "Body")),
                 std::invalid_argument);
    EXPECT_EQ(encode_native_graph(scene), unchanged);

    // A deeply nested missing parent must not be baked into the local
    // hierarchy as the temporary placement root. Other branches still detach.
    auto const    room = lamp.database.create("Room", assets::SceneAsset{scene});
    SceneDocument building;
    auto const    inside = place_scene_instance(building, lamp.database, room);
    auto const    floor = lamp.database.create("Building", assets::SceneAsset{building});
    SceneDocument campus;
    auto const    outside = place_scene_instance(campus, lamp.database, floor);
    auto const    independent = place_scene_instance(campus, lamp.database, lamp.source);
    ASSERT_TRUE(detach_scene_instance(campus, lamp.database, independent));
    auto const campus_before = encode_native_graph(campus);
    auto       rejected = campus;
    EXPECT_THROW(detach_scene_instance(rejected, lamp.database, outside), std::invalid_argument);
    EXPECT_EQ(encode_native_graph(rejected), campus_before);

    auto const returned = resolve_scene_instances(scene, original);
    EXPECT_EQ(child(returned.graph, bulb, "Shade"), local);
    EXPECT_EQ(returned.graph.get<LayerMembershipComponent>(body).layer, bulb);
    EXPECT_EQ(returned.graph.get<NameComponent>(bulb).value, "My bulb");
    EXPECT_THROW(repair_scene_member(scene, original, dormant.unresolved.front(), replacement), std::invalid_argument);
    ASSERT_TRUE(repair_scene_member(scene, lamp.database, dormant.unresolved.front(), replacement));
    auto const repaired = resolve_scene_instances(round_trip_scene(scene), lamp.database);
    EXPECT_TRUE(repaired.unresolved.empty());
    EXPECT_EQ(child(repaired.graph, replacement, "Shade"), local);
    EXPECT_EQ(repaired.graph.get<LayerMembershipComponent>(body).layer, replacement);
    EXPECT_EQ(repaired.graph.get<NameComponent>(replacement).value, "My bulb");
    replace_scene_graph(lamp.database, room, scene);
    ASSERT_TRUE(detach_scene_instance(campus, lamp.database, outside));
    auto const local_room = child(campus, outside, building.get<NameComponent>(inside).value);
    auto const local_lamp = child(campus, local_room, scene.get<NameComponent>(first).value);
    auto const local_bulb = lamp_part(campus, local_lamp, "My bulb");
    EXPECT_EQ(campus.get<LayerMembershipComponent>(child(campus, local_bulb, "Shade")).layer, local_bulb);
}

TEST(SceneCompositionInstances, RepairChangesOnlyTheFailedEndpoint) {
    Lamp lamp;
    auto source = lamp.database.find(lamp.source)->get<assets::SceneAsset>()->graph;
    source.set<DataLayerComponent>(lamp.body, {true});
    auto const spare = create_entity(source, lamp.database, EntityTemplate::PointLight, {});
    set_entity_name(source, spare, "Spare");
    reparent(source, spare, lamp.root);
    replace_scene_graph(lamp.database, lamp.source, source);
    SceneDocument scene;
    auto const    first = place_scene_instance(scene, lamp.database, lamp.source);
    auto const    second = place_scene_instance(scene, lamp.database, lamp.source);
    auto const    before = resolve_scene_instances(scene, lamp.database);
    auto const    owner = lamp_part(before.graph, first, "Bulb");
    auto const    replacement = lamp_part(before.graph, first, "Spare");
    auto const    layer = lamp_part(before.graph, second, "Body");
    auto          edited = before.graph;
    ASSERT_TRUE(assign_data_layer(edited, owner, layer));
    ASSERT_TRUE(apply_property_edit(edited, {owner, "light.intensity", "64"}));
    ASSERT_TRUE(store_scene_edits(scene, before, edited));

    // Both endpoints survive. Repairing the bulb's missing Light must leave
    // its connection to the separately missing Data Layer on the same bulb.
    source.remove<LightComponent>(lamp.bulb);
    source.remove<DataLayerComponent>(lamp.body);
    replace_scene_graph(lamp.database, lamp.source, source);
    auto const dormant = resolve_scene_instances(scene, lamp.database);
    ASSERT_EQ(dormant.unresolved.size(), 2U);
    SceneEntityAddress const address{first, {{lamp.source, lamp.bulb}}};
    auto                     discard = scene;
    ASSERT_TRUE(repair_scene_member(discard, lamp.database, address, 0));
    EXPECT_EQ(discard.bindings, scene.bindings);
    ASSERT_TRUE(repair_scene_member(scene, lamp.database, address, replacement));
    source.set<DataLayerComponent>(lamp.body, {true});
    replace_scene_graph(lamp.database, lamp.source, std::move(source));
    auto const restored = resolve_scene_instances(round_trip_scene(scene), lamp.database);
    EXPECT_TRUE(restored.unresolved.empty());
    EXPECT_EQ(restored.graph.get<LayerMembershipComponent>(owner).layer, layer);
    EXPECT_FALSE(restored.graph.has<LayerMembershipComponent>(replacement));
    EXPECT_EQ(restored.graph.get<LightComponent>(replacement).properties.intensity, 64);
}

TEST(SceneCompositionInstances, NestingAndStructure) { nesting_and_structure(); }

TEST(SceneCompositionInstances, SourceRootPose) { source_root_pose(); }

TEST(SceneCompositionInstances, DirectComponentsAndActiveCamera) { direct_components_and_active_camera(); }

TEST(SceneCompositionInstances, DeletingInstanceUpdatesLevelSelections) { deleting_instance_updates_level_selections(); }

TEST(SceneCompositionInstances, ProjectHistoryAndSaving) {
    tajs::test::TestDirectory temp;
    project_history_and_saving(temp.path());
}

TEST(SceneCompositionInstances, DetachRemapsIncomingPathsAndOutboundLinksInOneTransaction) {
    test::TestDirectory   scratch;
    auto const            project = scratch.path() / L"Linked.tproject";
    assets::AssetDatabase catalog;
    SceneDocument         room;
    auto const            layer = room.insert({.name = "Layer"});
    room.set<DataLayerComponent>(layer, {true});
    room.insert({.name = "Prop"});
    auto const eye = create_entity(room, catalog, EntityTemplate::Camera, {});
    set_entity_name(room, eye, "Eye");
    auto const    source = catalog.create("Room", assets::SceneAsset{room});
    SceneDocument building;
    auto const    left = place_scene_instance(building, catalog, source);
    auto const    right = place_scene_instance(building, catalog, source);
    set_entity_name(building, left, "Left");
    set_entity_name(building, right, "Right");
    auto const rooms = resolve_scene_instances(building, catalog);
    auto const left_layer = child(rooms.graph, left, "Layer");
    auto const right_layer = child(rooms.graph, right, "Layer");
    auto const right_prop = child(rooms.graph, right, "Prop");
    auto       floor_edit = rooms.graph;
    auto const local = floor_edit.insert({.name = "Shade", .parent = left_layer});
    assign_data_layer(floor_edit, local, left_layer);
    assign_data_layer(floor_edit, child(rooms.graph, left, "Prop"), right_layer);
    assign_data_layer(floor_edit, right_prop, left_layer);
    ASSERT_TRUE(store_scene_edits(building, rooms, floor_edit));
    building.active_camera = child(rooms.graph, left, "Eye");
    auto const    building_id = catalog.create("Building", assets::SceneAsset{building});
    SceneDocument campus;
    auto const    placement = place_scene_instance(campus, catalog, building_id);
    auto const    before = resolve_scene_instances(campus, catalog);
    auto const    door = child(before.graph, placement, "Left");
    auto const    target = child(before.graph, door, "Layer");
    auto          edit = before.graph;
    auto const    panel = edit.insert({.name = "Panel", .parent = target});
    assign_data_layer(edit, panel, target);
    set_entity_name(edit, target, "Campus layer");
    ASSERT_TRUE(store_scene_edits(campus, before, edit));
    campus.active_camera = child(before.graph, door, "Eye");
    auto const    campus_id = catalog.create("Campus", assets::SceneAsset{campus});
    SceneDocument viewer;
    auto const    view = place_scene_instance(viewer, catalog, building_id);
    auto const    watched = resolve_scene_instances(viewer, catalog);
    viewer.active_camera = child(watched.graph, child(watched.graph, view, "Left"), "Eye");
    auto const viewer_id = catalog.create("Viewer", assets::SceneAsset{viewer});
    create_native_project(project, "Linked", catalog, campus_id);
    DocumentKey const       host{DocumentKind::Scene, campus_id};
    DocumentKey const       owner{DocumentKind::Scene, building_id};
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(project));
    ASSERT_EQ(session.open_scene(session.project()->startup_scene()), campus_id);

    auto malformed = campus;
    malformed.patch<LinkedSceneInstance>(placement, [](auto& link) { link.overrides.front().path.back().entity = 99999; });
    session.commit({.scene = campus_id, .document = malformed});
    auto const snapshot = session.database();
    EXPECT_THROW(session.detach_scene(building_id, left), std::invalid_argument);
    EXPECT_EQ(session.database(), snapshot);
    session.restore(HistoryDirection::Undo, host);
    auto const action = session.detach_scene(building_id, left);
    ASSERT_EQ(action.documents.size(), 3U);
    EXPECT_TRUE(std::ranges::contains(action.documents, DocumentKey{DocumentKind::Scene, viewer_id}));
    EXPECT_THROW(session.save(host), std::invalid_argument);
    EXPECT_THROW(session.save(owner), std::invalid_argument);
    EXPECT_THROW(session.save(std::array{host, owner}), std::invalid_argument);
    session.save_all();
    ASSERT_EQ(session.restore(HistoryDirection::Undo, host).documents.size(), 3U);
    EXPECT_TRUE(session.database()->find(building_id)->get<assets::SceneAsset>()->graph.has<LinkedSceneInstance>(left));
    EXPECT_EQ(session.find_scene(campus_id)->document->active_camera, campus.active_camera);
    EXPECT_THROW(session.save(owner), std::invalid_argument);
    ASSERT_EQ(session.restore(HistoryDirection::Redo, owner).documents.size(), 3U);

    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(project));
    ASSERT_EQ(reopened.open_scene(reopened.project()->startup_scene()), campus_id);
    auto const& saved = *reopened.find_scene(campus_id)->document;
    auto const& database = *reopened.database();
    auto const& detached = database.find(building_id)->get<assets::SceneAsset>()->graph;
    ASSERT_FALSE(detached.has<LinkedSceneInstance>(left));
    EXPECT_TRUE(detached.has<LinkedSceneInstance>(right));
    auto const local_layer = child(detached, left, "Layer");
    EXPECT_EQ(child(detached, local_layer, "Shade"), local);
    EXPECT_EQ(detached.get<LayerMembershipComponent>(local).layer, local_layer);
    EXPECT_EQ(detached.active_camera, child(detached, left, "Eye"));
    auto const floor = resolve_scene_instances(detached, database);
    EXPECT_EQ(floor.graph.get<LayerMembershipComponent>(right_prop).layer, local_layer);
    EXPECT_EQ(floor.graph.get<LayerMembershipComponent>(child(detached, left, "Prop")).layer, right_layer);
    auto const outer = resolve_scene_instances(saved, database);
    EXPECT_TRUE(outer.unresolved.empty());
    auto const new_target = child(outer.graph, door, "Campus layer");
    EXPECT_NE(new_target, target);
    EXPECT_EQ(child(outer.graph, new_target, "Panel"), panel);
    EXPECT_EQ(outer.graph.get<LayerMembershipComponent>(panel).layer, new_target);
    EXPECT_EQ(saved.active_camera, child(outer.graph, door, "Eye"));
}

TEST(SceneCompositionInstances, DetachKeepsIncomingEditsTogetherAfterRemovingOrReusingPlacement) {
    assets::AssetDatabase catalog;
    SceneDocument         lamp;
    lamp.insert({.name = "Shade"});
    auto const    lamp_id = catalog.create("Lamp", assets::SceneAsset{lamp});
    SceneDocument room;
    auto const    placement = place_scene_instance(room, catalog, lamp_id);
    auto const    room_id = catalog.create("Room", assets::SceneAsset{room});
    SceneDocument campus;
    auto const    room_root = place_scene_instance(campus, catalog, room_id);
    auto const    before = resolve_scene_instances(campus, catalog);
    auto const    shade = lamp_part(before.graph, room_root, "Shade");
    auto          edit = before.graph;
    set_entity_name(edit, shade, "Campus shade");
    ASSERT_TRUE(store_scene_edits(campus, before, edit));
    auto const        campus_id = catalog.create("Campus", assets::SceneAsset{campus});
    DocumentKey const owner{DocumentKind::Scene, room_id};
    DocumentKey const host{DocumentKind::Scene, campus_id};

    for (bool reuse : {false, true}) {
        SCOPED_TRACE(reuse);
        test::TestDirectory scratch;
        auto const          project = scratch.path() / L"Linked.tproject";
        create_native_project(project, "Linked", catalog, campus_id);
        ProjectAuthoringSession session;
        session.reset(std::make_unique<NativeProject>(project));
        ASSERT_EQ(session.open_scene(session.project()->startup_scene()), campus_id);

        // A plain deletion leaves the saved override intact for the returning member.
        auto removed = room;
        remove_entity(removed, placement);
        session.commit({.scene = room_id, .document = removed});
        ASSERT_EQ(session.save(owner).documents, std::vector{owner});
        EXPECT_FALSE(session.dirty(host));
        ASSERT_EQ(resolve_scene_instances(campus, *session.database()).unresolved.size(), 1U);
        session.restore(HistoryDirection::Undo, owner);
        session.save(owner);

        // A single-document edit such as --detach-instance has no transaction
        // spanning the host. An in-place save still has to protect its path.
        auto standalone = room;
        ASSERT_TRUE(detach_scene_instance(standalone, *session.database(), placement));
        session.commit({.scene = room_id, .document = standalone});
        ASSERT_THROW(session.save(owner), std::invalid_argument);
        session.restore(HistoryDirection::Undo, owner);

        ASSERT_EQ(session.detach_scene(room_id, placement).documents.size(), 2U);
        auto       detached = session.database()->find(room_id)->get<assets::SceneAsset>()->graph;
        auto const local = child(detached, placement, "Shade");
        if (reuse) {
            // The old path would still resolve, but to a different copy of the shade.
            detached.set<LinkedSceneInstance>(placement, {.source = lamp_id});
        } else {
            remove_entity(detached, placement);
            ASSERT_EQ(child(detached, 0, "Shade"), local);
        }
        session.commit({.scene = room_id, .document = detached});
        if (reuse) {
            // Run past the bounded Undo history. The unsaved remap still matters.
            for (int i = 0; i < 70; ++i) {
                set_entity_name(detached, local, "Local shade " + std::to_string(i));
                session.commit({.scene = room_id, .document = detached});
            }
        }
        auto queued = session.stage_save(session.freeze_save());
        ASSERT_THROW(queued.save(owner), std::invalid_argument);
        ASSERT_THROW(session.save(owner), std::invalid_argument);
        EXPECT_TRUE(session.dirty(owner));
        EXPECT_TRUE(session.dirty(host));

        // A successor queued before Save All finishes must see the remap as
        // published. Later unrelated edits can again be saved independently.
        auto first = session.freeze_save();
        set_entity_name(detached, local, "Room shade");
        session.commit({.scene = room_id, .document = detached});
        auto later = *session.find_scene(campus_id)->document;
        set_entity_name(later, room_root, "Unpublished room");
        session.commit({.scene = campus_id, .document = later});
        auto       second = session.freeze_save(first.ticket());
        auto       writer = session.stage_save(std::move(first));
        auto const published = writer.save_all();
        session.accept_save(std::move(writer), published);
        auto       next = session.stage_save(std::move(second));
        auto const receipt = next.save(owner);
        session.accept_save(std::move(next), receipt);
        EXPECT_FALSE(session.dirty(owner));
        EXPECT_TRUE(session.dirty(host));

        ProjectAuthoringSession reopened;
        reopened.reset(std::make_unique<NativeProject>(project));
        ASSERT_EQ(reopened.open_scene(reopened.project()->startup_scene()), campus_id);
        auto const& saved = *reopened.find_scene(campus_id)->document;
        EXPECT_EQ(saved.get<NameComponent>(room_root).value, "Room");
        auto const resolved = resolve_scene_instances(saved, *reopened.database());
        ASSERT_TRUE(resolved.unresolved.empty());
        auto const  parent = reuse ? child(resolved.graph, room_root, "Lamp") : room_root;
        auto const* origin = scene_origin(resolved, child(resolved.graph, parent, "Campus shade"));
        ASSERT_NE(origin, nullptr);
        EXPECT_EQ(origin->path, (std::vector<SceneEntityKey>{{room_id, local}}));
        if (reuse)
            EXPECT_EQ(lamp_part(resolved.graph, room_root, "Shade"), shade);
    }
}

TEST(SceneCompositionInstances, SharedDetachParticipantsDoNotBlockAnIndependentGroup) {
    assets::AssetDatabase catalog;
    SceneDocument         lamp;
    lamp.insert({.name = "Shade"});
    auto const    lamp_id = catalog.create("Lamp", assets::SceneAsset{lamp});
    SceneDocument room;
    auto const    placement = place_scene_instance(room, catalog, lamp_id);
    auto const    make_room = [&](char const* name) {
        return DocumentKey{DocumentKind::Scene, catalog.create(name, assets::SceneAsset{room})};
    };
    auto const east = make_room("East");
    auto const west = make_room("West");
    auto const annex = make_room("Annex");
    auto const make_host = [&](char const* name, std::initializer_list<DocumentKey> rooms) {
        SceneDocument host;
        for (auto key : rooms) {
            auto const root = place_scene_instance(host, catalog, key.id);
            auto const before = resolve_scene_instances(host, catalog);
            auto       edit = before.graph;
            set_entity_name(edit, lamp_part(before.graph, root, "Shade"), "Custom shade");
            EXPECT_TRUE(store_scene_edits(host, before, edit));
        }
        return DocumentKey{DocumentKind::Scene, catalog.create(name, assets::SceneAsset{host})};
    };
    auto const shared = make_host("Campus", {east, west});
    auto const independent = make_host("Extension", {annex});

    test::TestDirectory scratch;
    auto const          project = scratch.path() / L"Groups.tproject";
    create_native_project(project, "Groups", catalog, shared.id);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(project));
    ASSERT_EQ(session.open_scene(session.project()->startup_scene()), shared.id);
    for (auto owner : {east, west, annex}) {
        ASSERT_EQ(session.detach_scene(owner.id, placement).documents.size(), 2U);
        auto detached = session.database()->find(owner.id)->get<assets::SceneAsset>()->graph;
        remove_entity(detached, placement);
        session.commit({.scene = owner.id, .document = std::move(detached)});
    }
    ASSERT_EQ(session.save(std::array{annex, independent}).documents.size(), 2U);
    ASSERT_THROW(session.save(std::array{east, west}), std::invalid_argument);
    for (auto owner : {east, west}) {
        ASSERT_TRUE(session.dirty(owner));
        EXPECT_THROW(session.save(std::array{owner, shared}), std::invalid_argument);
    }
    EXPECT_EQ(session.save(std::array{east, west, shared}).documents.size(), 3U);
    EXPECT_FALSE(session.dirty());
}

TEST(SceneCompositionInstances, TargetedSavePreservesSourceOwnership) {
    tajs::test::TestDirectory temp;
    targeted_save_preserves_source_ownership(temp.path());
}

TEST(SceneCompositionInstances, SourceIdentitySurvivesHistoryBranches) {
    tajs::test::TestDirectory temp;
    source_identity_survives_history_branches(temp.path());
}

TEST(SceneCompositionInstances, LevelEditsPreserveAllocatedEntityIds) {
    assets::AssetDatabase database;
    SceneDocument         level;
    auto const            entity = create_entity(level, database, EntityTemplate::Group, {});
    auto const            stale_next = level.next_entity_id;
    level.next_entity_id += 20;
    auto const expected_next = level.next_entity_id;
    auto const before = resolve_scene_instances(level, database);
    auto       edited = level;
    edited.next_entity_id = stale_next;
    set_entity_name(edited, entity, "Changed name");
    ASSERT_TRUE(store_scene_edits(level, before, edited));
    EXPECT_EQ(level.get<NameComponent>(entity).value, "Changed name");
    EXPECT_EQ(level.next_entity_id, expected_next);
}
