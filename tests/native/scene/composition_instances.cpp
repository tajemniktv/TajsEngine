#include "tests/support/environment.h"
#include "engine/scene/authoring.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/scene/composition.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/native_level.h"
#include "engine/scene/render_world.h"
#include "engine/project/project_authoring_session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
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

void edit_instance(EntityWorld& graph, assets::AssetDatabase const& database, PropertyEdit const& edit) {
    auto const before = resolve_compositions(graph, database);
    auto       changed = before.graph;
    expect(apply_property_edit(changed, edit), "Fixture property edit must change the evaluated entity.");
    expect(store_composition_edits(graph, before, changed), "A changed evaluated entity must produce an authored edit.");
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
        source = database.create("Lamp", assets::CompositionAsset{scene::SceneDocument{std::move(graph)}});
    }

    void edit(PropertyEdit const& edit) {
        auto graph = database.find(source)->get<assets::CompositionAsset>()->graph;
        expect(apply_property_edit(graph, edit), "Fixture source edit must change its graph.");
        replace_composition_graph(database, source, std::move(graph));
    }

    assets::AssetDatabase database;
    assets::AssetId       source, material, mesh;
    EntityId              root = 0, body = 0, bulb = 0;
};

void source_updates_and_local_overrides() {
    Lamp          lamp;
    LevelDocument level;
    auto const    first = place_composition_instance(level, lamp.database, lamp.source, {-3, 0, 0});
    auto const    second = place_composition_instance(level, lamp.database, lamp.source, {3, 0, 0});
    auto          before = resolve_compositions(level, lamp.database);
    auto const    first_bulb = child(before.graph, first, "Bulb");
    auto const    second_bulb = child(before.graph, second, "Bulb");
    auto const    first_body = child(before.graph, first, "Body");
    expect(first != second && first_bulb != second_bulb && level.size() == 2 && before.graph.size() == 6,
           "Two linked placements retain independent identities while storing only their authored roots.");
    auto const world = extract_render_world(level, lamp.database);
    expect(world.sections.size() == 2 && world.lights.size() == 2 && world.sections[0].mesh == world.sections[1].mesh,
           "The renderer resolves linked members while keeping the mesh geometry shared.");

    edit_instance(level, lamp.database, {first_bulb, "light.intensity", "250"});
    edit_instance(level, lamp.database, {first_bulb, "transform.position.x", "0.25"});
    lamp.edit({lamp.bulb, "light.intensity", "180"});
    lamp.edit({lamp.bulb, "light.color.b", "0.5"});
    lamp.edit({lamp.bulb, "transform.position.y", "3"});
    auto resolved = resolve_compositions(level, lamp.database);
    expect(child(resolved.graph, first, "Bulb") == first_bulb && child(resolved.graph, second, "Bulb") == second_bulb &&
               child(resolved.graph, first, "Body") == first_body,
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
    resolved = resolve_compositions(level, lamp.database);
    expect(close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 250),
           "An explicit override survives the source temporarily matching its value.");
    auto const encoded = encode_native_level({assets::new_asset_id(), "Linked lamps", 1, level});
    auto       restored = decode_native_level(encoded).document;
    resolved = resolve_compositions(restored, lamp.database);
    expect(child(resolved.graph, first, "Bulb") == first_bulb &&
               close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 250),
           "Saving and reopening retains linked member identity and explicit override intent.");
    expect(revert_composition_overrides(restored, lamp.database, first_bulb), "Revert must remove the selected member's overrides.");
    resolved = resolve_compositions(restored, lamp.database);
    expect(close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 300) &&
               close(entity(resolved.graph, first_bulb).position.x, 0) && close(entity(resolved.graph, first).position.x, -3),
           "Revert restores source properties while preserving instance placement.");

    expect(detach_composition_instance(restored, lamp.database, first), "Detach must turn a linked instance into editable local entities.");
    resolved = resolve_compositions(restored, lamp.database);
    auto const detached_bulb = child(resolved.graph, first, "Bulb");
    expect(!entity(restored, first).composition && detached_bulb < first_composition_entity_id &&
               entity(restored, second).composition.has_value(),
           "Detach retains the root ID, allocates authored child IDs, and leaves sibling instances linked.");
    lamp.edit({lamp.bulb, "light.intensity", "400"});
    resolved = resolve_compositions(restored, lamp.database);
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
    auto const left = place_composition_instance(fixture, lamp.database, lamp.source, {-2, 0, 0}, root);
    auto const right = place_composition_instance(fixture, lamp.database, lamp.source, {2, 0, 0}, root);
    set_entity_name(fixture, left, "Left lamp");
    set_entity_name(fixture, right, "Right lamp");
    auto const    fixture_source = lamp.database.create("Twin fixture", assets::CompositionAsset{scene::SceneDocument{fixture}});
    LevelDocument level;
    auto const    placed = place_composition_instance(level, lamp.database, fixture_source, {0, 0, 5});
    auto          resolved = resolve_compositions(level, lamp.database);
    auto const    placed_left = child(resolved.graph, placed, "Left lamp");
    auto const    placed_right = child(resolved.graph, placed, "Right lamp");
    auto const    left_bulb = child(resolved.graph, placed_left, "Bulb");
    auto const    right_bulb = child(resolved.graph, placed_right, "Bulb");
    edit_instance(level, lamp.database, {left_bulb, "light.intensity", "90"});
    lamp.edit({lamp.bulb, "light.intensity", "200"});
    resolved = resolve_compositions(level, lamp.database);
    expect(close(entity(resolved.graph, left_bulb).components.light->properties.intensity, 90) &&
               close(entity(resolved.graph, right_bulb).components.light->properties.intensity, 200),
           "Nested source changes propagate through a fixture while outer per-member overrides remain local.");

    auto       source = lamp.database.find(lamp.source)->get<assets::CompositionAsset>()->graph;
    auto const added = create_entity(source, lamp.database, EntityTemplate::PointLight, {0, 1, 0});
    set_entity_name(source, added, "Accent");
    reparent(source, added, lamp.root);
    std::vector<EntityId> order(source.entities().begin(), source.entities().end());
    std::ranges::reverse(order);
    source.reorder(order);
    replace_composition_graph(lamp.database, lamp.source, source);
    resolved = resolve_compositions(level, lamp.database);
    expect(child(resolved.graph, placed_left, "Bulb") == left_bulb && child(resolved.graph, placed_right, "Bulb") == right_bulb &&
               child(resolved.graph, placed_left, "Accent") != child(resolved.graph, placed_right, "Accent"),
           "Source additions and storage reordering preserve existing nested identities and give each new member its own identity.");
    remove_entity(source, added);
    replace_composition_graph(lamp.database, lamp.source, std::move(source));
    resolved = resolve_compositions(level, lamp.database);
    expect(std::ranges::none_of(resolved.graph.entities(),
                                [&](EntityId id) { return resolved.graph.get<NameComponent>(id).value == "Accent"; }) &&
               child(resolved.graph, placed_left, "Bulb") == left_bulb,
           "Removing a source member updates all instances without changing surviving identities.");

    auto invalid = resolved.graph;
    static_cast<void>(invalid.erase(left_bulb));
    auto const before = encode_native_graph(level);
    rejects([&] { store_composition_edits(level, resolved, invalid); }, "Deleting inherited structure requires source editing or detach.");
    expect(encode_native_graph(level) == before, "Rejected structural edits preserve the entire authored instance.");
    rejects([&] { place_composition_instance(level, lamp.database, lamp.material); }, "A linked source must be a Composition asset.");
    expect(encode_native_graph(level) == before, "Rejected placement preserves authored entities and their allocator.");

    auto cyclic = lamp.database;
    auto cyclic_graph = cyclic.find(lamp.source)->get<assets::CompositionAsset>()->graph;
    place_composition_instance(cyclic_graph, cyclic, fixture_source, {}, lamp.root);
    rejects(
        [&] {
            cyclic.replace(lamp.source, assets::CompositionAsset{scene::SceneDocument{cyclic_graph}});
            cyclic.validate();
            static_cast<void>(resolve_compositions(level, cyclic));
        },
        "Cycles through nested Composition sources must be rejected.");

    auto replacement = lamp.database.find(lamp.source)->get<assets::CompositionAsset>()->graph;
    apply_property_edit(replacement, {lamp.bulb, "light.intensity", "600"});
    auto const replacement_source =
        lamp.database.create("Replacement lamp", assets::CompositionAsset{scene::SceneDocument{std::move(replacement)}});
    auto replaced_fixture = fixture;
    replaced_fixture.patch<CompositionInstance>(left, [&](auto& instance) { instance.source = replacement_source; });
    replace_composition_graph(lamp.database, fixture_source, std::move(replaced_fixture));
    resolved = resolve_compositions(level, lamp.database);
    auto const new_left = child(resolved.graph, placed, "Left lamp");
    auto const new_bulb = child(resolved.graph, new_left, "Bulb");
    expect(new_left != placed_left && new_bulb != left_bulb &&
               close(entity(resolved.graph, new_bulb).components.light->properties.intensity, 600) &&
               child(resolved.graph, placed_right, "Bulb") == right_bulb,
           "Replacing a nested source with matching local IDs gives it new identities and cannot inherit the old source's overrides.");
    replace_composition_graph(lamp.database, fixture_source, fixture);
    resolved = resolve_compositions(level, lamp.database);
    expect(child(resolved.graph, placed_left, "Bulb") == left_bulb &&
               close(entity(resolved.graph, left_bulb).components.light->properties.intensity, 90),
           "Restoring the previous nested source recovers its stable identity and dormant override intent.");
}

void source_root_pose() {
    Lamp lamp;
    auto source = lamp.database.find(lamp.source)->get<assets::CompositionAsset>()->graph;
    apply_property_edit(source, {lamp.root, "transform.position.x", "2"});
    apply_property_edit(source, {lamp.root, "transform.rotation.y", "30"});
    apply_property_edit(source, {lamp.root, "transform.scale.z", "-2"});
    auto const pose = entity(source, lamp.root);
    replace_composition_graph(lamp.database, lamp.source, std::move(source));
    EntityWorld graph;
    auto const  instance = place_composition_instance(graph, lamp.database, lamp.source, {3, 0, 0});
    auto const  resolved = resolve_compositions(graph, lamp.database);
    auto const& placed = entity(resolved.graph, instance);
    bool        same_basis = true;
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            same_basis = same_basis && close(placed.local_basis.m[row][column], pose.local_basis.m[row][column]);
        }
    }
    expect(close(placed.position.x, 5) && same_basis && placed.authored_rotation_degrees && close(placed.authored_rotation_degrees->y, 30),
           "Initial placement preserves the source root's affine transform and Euler hint while adding the requested offset.");
}

void direct_components_and_active_camera() {
    assets::AssetDatabase database;
    EntityWorld           source;
    auto const            fixture = create_entity(source, database, EntityTemplate::Box, {});
    edit_entity_component(source, fixture, ComponentOperation::Attach, "point-light");
    auto const camera = create_entity(source, database, EntityTemplate::Camera, {0, 4, -2});
    set_entity_name(source, camera, "Camera");
    reparent(source, camera, fixture);
    apply_property_edit(source, {camera, "camera.fov", "37"});
    auto const    definition = database.create("Mesh and light", assets::CompositionAsset{scene::SceneDocument{source}});
    LevelDocument level;
    auto const    instance = place_composition_instance(level, database, definition, {3, 0, 1});
    auto          resolved = resolve_compositions(level, database);
    expect(entity(resolved.graph, instance).components.static_mesh && entity(resolved.graph, instance).components.light,
           "A source with mesh and light components exposes both directly on the selected instance root.");
    edit_instance(level, database, {instance, "light.intensity", "65"});
    apply_property_edit(source, {fixture, "light.intensity", "180"});
    apply_property_edit(source, {fixture, "light.color.r", "0.4"});
    replace_composition_graph(database, definition, source);
    resolved = resolve_compositions(level, database);
    expect(close(entity(resolved.graph, instance).components.light->properties.intensity, 65) &&
               close(entity(resolved.graph, instance).components.light->properties.color.x, .4F) &&
               close(entity(resolved.graph, instance).position.x, 3),
           "Editing an instance root component preserves its local placement and other inherited component properties.");
    auto const inherited_camera = child(resolved.graph, instance, "Camera");
    level.active_camera = inherited_camera;
    validate_authored_level(level, database);
    auto       restored = decode_native_level(encode_native_level({assets::new_asset_id(), "Camera fixture", 1, level})).document;
    auto const before = extract_render_world(restored, database).camera;
    expect(restored.active_camera == inherited_camera && close(before.vertical_fov_degrees, 37) && close(before.position.x, 3) &&
               close(before.position.y, 4) && close(before.position.z, -1),
           "A linked child camera can be the saved Level camera and resolves its source optics and world placement.");
    detach_composition_instance(restored, database, instance);
    auto const after = extract_render_world(restored, database).camera;
    expect(restored.active_camera != inherited_camera && restored.active_camera < first_composition_entity_id &&
               entity(restored, restored.active_camera).components.camera &&
               close(after.vertical_fov_degrees, before.vertical_fov_degrees) && close(after.position.x, before.position.x) &&
               close(after.position.y, before.position.y) && close(after.position.z, before.position.z),
           "Detaching remaps the active camera to its baked entity while preserving the Level's camera view.");
    remove_entity(source, camera);
    replace_composition_graph(database, definition, std::move(source));
    rejects([&] { validate_authored_level(level, database); }, "A source change cannot silently remove the selected Level camera.");
}

void deleting_instance_updates_level_selections() {
    assets::AssetDatabase database;
    EntityWorld           source;
    auto const            root = create_entity(source, database, EntityTemplate::Group, {});
    auto const            add = [&](EntityTemplate kind, std::string_view name) {
        auto const id = create_entity(source, database, kind, {});
        set_entity_name(source, id, name);
        reparent(source, id, root);
    };
    add(EntityTemplate::Camera, "Camera");
    add(EntityTemplate::Environment, "Environment");
    add(EntityTemplate::DirectionalLight, "Sun");
    auto const    definition = database.create("View and lighting", assets::CompositionAsset{scene::SceneDocument{std::move(source)}});
    LevelDocument level;
    auto const    first = place_composition_instance(level, database, definition);
    auto const    second = place_composition_instance(level, database, definition, {3, 0, 0});
    auto const    local_environment = create_entity(level, database, EntityTemplate::Environment, {});
    auto const    resolved = resolve_compositions(level, database);
    level.active_camera = child(resolved.graph, first, "Camera");
    level.active_environment = child(resolved.graph, first, "Environment");
    level.active_sun = child(resolved.graph, first, "Sun");
    auto const second_camera = child(resolved.graph, second, "Camera");
    auto const second_sun = child(resolved.graph, second, "Sun");
    auto const erase_first = [&](LevelDocument& authored) {
        auto const before = resolve_compositions(authored, database);
        auto       edited = authored;
        static_cast<EntityWorld&>(edited) = before.graph;
        remove_entity(edited, first);
        expect(store_composition_edits(authored, before, edited), "Deleting a linked instance must change its owning Level.");
        validate_authored_level(authored, database);
    };

    auto all_owned = level;
    erase_first(all_owned);
    expect(all_owned.active_camera == 0 && all_owned.active_environment == 0 && all_owned.active_sun == 0 &&
               entity(all_owned, second).composition.has_value(),
           "Deleting an instance clears active camera, environment, and sun selections owned by its inherited members.");
    auto mixed = level;
    mixed.active_environment = local_environment;
    mixed.active_sun = second_sun;
    erase_first(mixed);
    expect(mixed.active_camera == 0 && mixed.active_environment == local_environment && mixed.active_sun == second_sun,
           "Deleting one instance preserves unrelated local and other-instance active selections.");

    auto edited = level;
    static_cast<EntityWorld&>(edited) = resolved.graph;
    edited.active_camera = second_camera;
    expect(store_composition_edits(level, resolved, edited) && level.active_camera == second_camera,
           "The Level-aware edit path also preserves explicit active component selection changes.");
    validate_authored_level(level, database);
}

struct ProjectFixture {
    explicit ProjectFixture(fs::path const& root)
        : directory(fs::absolute(root) / assets::asset_id_string(assets::new_asset_id())), path(directory / L"Linked.tproject") {
        LevelDocument document;
        first = place_composition_instance(document, lamp.database, lamp.source, {-3, 0, 0});
        second = place_composition_instance(document, lamp.database, lamp.source, {3, 0, 0});
        create_native_project(path, "Linked", {.id = level_id, .name = "Main", .document = std::move(document)}, lamp.database);
    }

    ~ProjectFixture() {
        std::error_code error;
        static_cast<void>(fs::remove_all(directory, error));
    }

    Lamp            lamp;
    fs::path        directory, path;
    assets::AssetId level_id = assets::new_asset_id();
    EntityId        first = 0, second = 0;
};

void project_history_and_saving(fs::path const& root) {
    ProjectFixture          fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.path));
    auto const        id = session.open_level(session.project()->startup_level());
    DocumentKey const level_key{DocumentKind::Level, id};
    DocumentKey const source_key{DocumentKind::Asset, fixture.lamp.source};
    auto              document = *session.find_level(id)->document;
    auto const        initial = resolve_compositions(document, *session.database());
    auto const        first_bulb = child(initial.graph, fixture.first, "Bulb");
    auto const        second_bulb = child(initial.graph, fixture.second, "Bulb");
    edit_instance(document, *session.database(), {first_bulb, "light.intensity", "75"});
    session.commit({.level = id, .document = std::move(document)});
    session.save(level_key);
    auto const saved_level = session.project()->read_level(session.project()->startup_level()).contents;

    auto changed = std::make_shared<assets::AssetDatabase>(*session.database());
    auto source = changed->find(fixture.lamp.source)->get<assets::CompositionAsset>()->graph;
    apply_property_edit(source, {fixture.lamp.bulb, "light.intensity", "240"});
    replace_composition_graph(*changed, fixture.lamp.source, std::move(source));
    auto const result = session.commit({.database = changed});
    expect(result.documents == std::vector{source_key} && std::ranges::contains(result.render_inputs, source_key) &&
               session.dirty(source_key) && !session.dirty(level_key),
           "Source edits invalidate their render input without dirtying dependent Level documents.");
    auto resolved = resolve_compositions(*session.find_level(id)->document, *session.database());
    expect(close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 75) &&
               close(entity(resolved.graph, second_bulb).components.light->properties.intensity, 240),
           "Open Level views resolve the current source draft while retaining their saved local overrides.");
    session.restore(HistoryDirection::Undo);
    resolved = resolve_compositions(*session.find_level(id)->document, *session.database());
    expect(close(entity(resolved.graph, second_bulb).components.light->properties.intensity, 120) && !session.dirty(level_key),
           "Undo restores source-derived values without adding a Level transaction.");
    session.restore(HistoryDirection::Redo);
    session.save(source_key);
    expect(session.project()->read_level(session.project()->startup_level()).contents == saved_level,
           "Saving a Composition source must not rewrite its dependent Levels.");

    ProjectAuthoringSession closed;
    closed.reset(std::make_unique<NativeProject>(fixture.path));
    auto newer = std::make_shared<assets::AssetDatabase>(*closed.database());
    source = newer->find(fixture.lamp.source)->get<assets::CompositionAsset>()->graph;
    apply_property_edit(source, {fixture.lamp.bulb, "light.intensity", "320"});
    replace_composition_graph(*newer, fixture.lamp.source, std::move(source));
    closed.commit({.database = newer});
    closed.save(source_key);
    auto const reopened = closed.open_level(closed.project()->startup_level());
    resolved = resolve_compositions(*closed.find_level(reopened)->document, *closed.database());
    expect(child(resolved.graph, fixture.first, "Bulb") == first_bulb &&
               close(entity(resolved.graph, first_bulb).components.light->properties.intensity, 75) &&
               close(entity(resolved.graph, second_bulb).components.light->properties.intensity, 320) && !closed.dirty(),
           "Source-only saves reach unopened Levels on their next open and preserve their explicit overrides.");

    auto removed = std::make_shared<assets::AssetDatabase>(*closed.database());
    removed->erase(fixture.lamp.source);
    rejects([&] { closed.commit({.database = removed}); }, "A Composition still used by a Level cannot be removed.");
    expect(closed.database()->find(fixture.lamp.source) && !closed.dirty(), "A rejected source deletion preserves drafts and saved state.");
}

void targeted_save_includes_source_closure(fs::path const& root) {
    ProjectFixture          fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.path));
    auto const id = session.open_level(session.project()->startup_level());
    auto       changed = std::make_shared<assets::AssetDatabase>(*session.database());
    auto       source = changed->find(fixture.lamp.source)->get<assets::CompositionAsset>()->graph;
    auto const accent = create_entity(source, *changed, EntityTemplate::PointLight, {0, 1, 0});
    set_entity_name(source, accent, "Accent");
    reparent(source, accent, fixture.lamp.root);
    replace_composition_graph(*changed, fixture.lamp.source, std::move(source));
    auto const unrelated = changed->create("Unrelated material", assets::MaterialAsset{});
    session.commit({.database = changed});
    auto       document = *session.find_level(id)->document;
    auto const resolved = resolve_compositions(document, *session.database());
    auto const inherited = child(resolved.graph, fixture.first, "Accent");
    edit_instance(document, *session.database(), {inherited, "light.intensity", "85"});
    session.commit({.level = id, .document = std::move(document)});
    auto const saved = session.save({DocumentKind::Level, id});
    expect(std::ranges::contains(saved.documents, DocumentKey{DocumentKind::Asset, fixture.lamp.source}) &&
               !session.dirty({DocumentKind::Level, id}) && !session.dirty({DocumentKind::Asset, fixture.lamp.source}) &&
               session.dirty({DocumentKind::Asset, unrelated}),
           "Saving a Level includes its changed Composition source closure while leaving unrelated drafts unsaved.");
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.path));
    auto const level = reopened.open_level(reopened.project()->startup_level());
    auto const reloaded = resolve_compositions(*reopened.find_level(level)->document, *reopened.database());
    expect(child(reloaded.graph, fixture.first, "Accent") == inherited &&
               close(entity(reloaded.graph, inherited).components.light->properties.intensity, 85) && !reopened.database()->find(unrelated),
           "The saved source and the override targeting its new child reopen together as a coherent state.");
}

void source_identity_survives_history_branches(fs::path const& root) {
    ProjectFixture          fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.path));
    auto const        level = session.open_level(session.project()->startup_level());
    DocumentKey const source_key{DocumentKind::Asset, fixture.lamp.source};
    auto const        add_source_child = [&](std::string_view name) {
        auto       changed = std::make_shared<assets::AssetDatabase>(*session.database());
        auto       source = changed->find(fixture.lamp.source)->get<assets::CompositionAsset>()->graph;
        auto const added = create_entity(source, *changed, EntityTemplate::PointLight, {0, 1, 0});
        set_entity_name(source, added, name);
        reparent(source, added, fixture.lamp.root);
        replace_composition_graph(*changed, fixture.lamp.source, std::move(source));
        session.commit({.database = changed});
        return added;
    };

    auto const transient = add_source_child("Transient");
    session.restore(HistoryDirection::Undo);
    expect(!session.dirty(source_key) &&
               session.database()->find(fixture.lamp.source)->get<assets::CompositionAsset>()->graph.next_entity_id > transient,
           "Undo restores the saved source while retaining its allocated identity high-water mark.");
    session.restore(HistoryDirection::Redo);
    auto        resolved = resolve_compositions(*session.find_level(level)->document, *session.database());
    auto const  transient_member = child(resolved.graph, fixture.first, "Transient");
    auto const* transient_origin = composition_origin(resolved, transient_member);
    expect(transient_origin && transient_origin->path.back().entity == transient,
           "Redo restores the original source identity instead of allocating a replacement.");
    session.restore(HistoryDirection::Undo);

    auto const accent = add_source_child("Accent");
    expect(accent > transient, "A new source history branch must never reuse an undone entity ID.");
    auto document = *session.find_level(level)->document;
    resolved = resolve_compositions(document, *session.database());
    auto const accent_member = child(resolved.graph, fixture.first, "Accent");
    edit_instance(document, *session.database(), {accent_member, "light.intensity", "85"});
    session.commit({.level = level, .document = std::move(document)});
    session.discard(source_key);
    resolved = resolve_compositions(*session.find_level(level)->document, *session.database());
    expect(!session.dirty(source_key) && session.dirty({DocumentKind::Level, level}) && !resolved.graph.contains(accent_member),
           "Discarding the source leaves the Level's override dormant and restores a clean source document.");
    session.restore(HistoryDirection::Undo);
    resolved = resolve_compositions(*session.find_level(level)->document, *session.database());
    expect(child(resolved.graph, fixture.first, "Accent") == accent_member &&
               close(entity(resolved.graph, accent_member).components.light->properties.intensity, 85),
           "Undoing source discard restores the same member and reactivates its original override.");
    session.restore(HistoryDirection::Redo);
    expect(!session.dirty(source_key), "Redoing source discard preserves its clean saved state.");

    session.save({DocumentKind::Level, level});
    session.reset(std::make_unique<NativeProject>(fixture.path));
    expect(session.open_level(session.project()->startup_level()) == level,
           "Saving dormant overrides and reopening must preserve the Level identity.");
    expect(session.database()->find(fixture.lamp.source)->get<assets::CompositionAsset>()->graph.next_entity_id > accent,
           "Saving a Level with dormant overrides persists its source's identity high-water mark even when the source is clean.");

    auto const replacement = add_source_child("Replacement");
    resolved = resolve_compositions(*session.find_level(level)->document, *session.database());
    auto const replacement_member = child(resolved.graph, fixture.first, "Replacement");
    expect(replacement > accent && replacement_member != accent_member &&
               close(entity(resolved.graph, replacement_member).components.light->properties.intensity, 120) &&
               !entity(*session.find_level(level)->document, fixture.first).composition->overrides.empty(),
           "A replacement source entity cannot inherit a dormant override from a discarded history branch.");
    session.save_all();

    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.path));
    auto const reopened_level = reopened.open_level(reopened.project()->startup_level());
    resolved = resolve_compositions(*reopened.find_level(reopened_level)->document, *reopened.database());
    auto       source = reopened.database()->find(fixture.lamp.source)->get<assets::CompositionAsset>()->graph;
    auto       database = *reopened.database();
    auto const next = create_entity(source, database, EntityTemplate::PointLight, {});
    expect(child(resolved.graph, fixture.first, "Replacement") == replacement_member &&
               close(entity(resolved.graph, replacement_member).components.light->properties.intensity, 120) && next > replacement,
           "Saving and reopening preserves the non-reused source identities and the dormant override remains isolated.");
}
} // namespace

TEST(SceneCompositionInstances, SourceUpdatesAndLocalOverrides) { source_updates_and_local_overrides(); }

TEST(SceneCompositionInstances, NestingAndStructure) { nesting_and_structure(); }

TEST(SceneCompositionInstances, SourceRootPose) { source_root_pose(); }

TEST(SceneCompositionInstances, DirectComponentsAndActiveCamera) { direct_components_and_active_camera(); }

TEST(SceneCompositionInstances, DeletingInstanceUpdatesLevelSelections) { deleting_instance_updates_level_selections(); }

TEST(SceneCompositionInstances, ProjectHistoryAndSaving) {
    tajs::test::TestDirectory temp;
    project_history_and_saving(temp.path());
}

TEST(SceneCompositionInstances, TargetedSaveIncludesSourceClosure) {
    tajs::test::TestDirectory temp;
    targeted_save_includes_source_closure(temp.path());
}

TEST(SceneCompositionInstances, SourceIdentitySurvivesHistoryBranches) {
    tajs::test::TestDirectory temp;
    source_identity_survives_history_branches(temp.path());
}

TEST(SceneCompositionInstances, LevelEditsPreserveAllocatedEntityIds) {
    assets::AssetDatabase database;
    LevelDocument         level;
    auto const            entity = create_entity(level, database, EntityTemplate::Group, {});
    auto const            stale_next = level.next_entity_id;
    level.next_entity_id += 20;
    auto const expected_next = level.next_entity_id;
    auto const before = resolve_compositions(level, database);
    auto       edited = level;
    edited.next_entity_id = stale_next;
    set_entity_name(edited, entity, "Changed name");
    ASSERT_TRUE(store_composition_edits(level, before, edited));
    EXPECT_EQ(level.get<NameComponent>(entity).value, "Changed name");
    EXPECT_EQ(level.next_entity_id, expected_next);
}
