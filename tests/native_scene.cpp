#include "engine/scene/authoring.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/render_world.h"
#include "engine/scene/native_level.h"
#include "engine/scene/components.h"
#include "engine/project/project_authoring_session.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

bool close(float left, float right) { return std::abs(left - right) < 1e-5f; }

std::shared_ptr<const assets::MeshAsset> triangle(float x) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {{{x, 0, 0}, {0, 0, -1}}, {{x + 1, 0, 0}, {0, 0, -1}}, {{x, 1, 0}, {0, 0, -1}}};
    mesh->indices = {0, 1, 2};
    mesh->min = {x, 0, 0};
    mesh->max = {x + 1, 1, 0};
    return mesh;
}

void native_scene() {
    assets::AssetDatabase database;
    assets::MaterialAsset oak;
    oak.surface.roughness = .42f;
    const auto                    oak_id = database.create("Oak", oak);
    assets::MaterialInstanceAsset satin;
    satin.parent = oak_id;
    satin.overrides.surface.roughness = .24f;
    satin.overridden.set(static_cast<unsigned>(assets::MaterialProperty::Roughness));
    const auto satin_id = database.create("Satin", satin);
    const auto seat = triangle(0);
    const auto frame = triangle(2);
    const auto mesh_id = database.create("Chair", assets::StaticMeshAsset{{{seat, 0}, {frame, 1}}, {{"Seat", oak_id}, {"Frame", oak_id}}});

    scene::LevelDocument scene_doc;
    const auto           first = scene::place_mesh(scene_doc, mesh_id, "Chair 1");
    const auto           second = scene::place_mesh(scene_doc, mesh_id, "Chair 2", {5, 0, 0});
    const auto           child = scene::place_mesh(scene_doc, mesh_id, "Child", {0, 1, 0}, first);
    const auto           placements = scene::extract_render_world(scene_doc, database);
    expect(placements.sections[0].mesh == seat && placements.sections[2].mesh == seat,
           "ordinary placements share immutable geometry by address");

    scene::set_material_slot(scene_doc, first, "Seat", satin_id);
    const auto rough = database.create("Rough", assets::MaterialInstanceAsset{.parent = oak_id});
    database.set_material_parameter(rough, "roughness", "0.8");
    scene::set_material_slot(scene_doc, second, "Seat", rough);
    scene::set_material_slot(scene_doc, second, "Frame", rough);
    scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Attach, "point-light");
    scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Attach, "camera");
    scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Activate, "camera");
    scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Attach, "environment");
    scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Activate, "environment");
    scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Attach, "collider");
    scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Attach, "script", {}, "chair.script");
    expect(scene::apply_property_edit(scene_doc, {first, "transform.position.y", "2 m"}) &&
               scene::apply_property_edit(scene_doc, {first, "camera.fov", "37"}),
           "Camera optics and the owning entity's pose are separately authored");
    bool duplicate_camera_rejected = false;
    try {
        scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Attach, "camera");
    } catch (const std::invalid_argument&) {
        duplicate_camera_rejected = true;
    }
    expect(duplicate_camera_rejected && close(scene_doc.get<scene::CameraComponent>(first).vertical_fov_degrees, 37),
           "attaching a duplicate Camera preserves its existing settings");
    scene_doc.patch<scene::Environment>(first, [](auto& environment) { environment.strength = .8f; });
    scene_doc.set<scene::ColliderComponent>(first, {scene::ColliderComponent::Kind::Mesh, {1, 1, 1}, mesh_id});
    const auto published = scene::extract_render_world(scene_doc, database);
    expect(published.sections.size() == 6 && published.sections[1].id == first && published.sections[1].primitive == 1,
           "all native primitives publish with common entity ID and separate surface identity");
    expect(published.sections[0].mesh == published.sections[2].mesh && published.sections[1].mesh == published.sections[3].mesh,
           "publication keeps one geometry object per primitive");
    expect(close(published.sections[0].material.roughness, .24f) && close(published.sections[1].material.roughness, .42f),
           "a material slot override leaves the other slot inherited");
    expect(close(published.sections[2].material.roughness, .8f) && close(published.sections[3].material.roughness, .8f),
           "explicit slot assignments can share a material instance");
    expect(published.local_lights.size() == 1, "a mesh entity can have a point light component");
    expect(close(scene::evaluate_scene_camera(scene_doc).position.y, 2) &&
               close(scene::evaluate_scene_camera(scene_doc).vertical_fov_degrees, 37),
           "camera component is selected and transformed");

    oak.surface.roughness = .68f;
    database.replace(oak_id, oak);
    const auto updated = scene::extract_render_world(scene_doc, database);
    expect(close(updated.sections[0].material.roughness, .24f) && close(updated.sections[1].material.roughness, .68f) &&
               close(updated.sections[2].material.roughness, .8f) && close(updated.sections[5].material.roughness, .68f),
           "the material edit reaches inherited users and preserves explicit overrides on material instances");

    const auto saved = scene::encode_native_level({assets::new_asset_id(), "Chairs", 1, scene_doc});
    auto       restored = scene::decode_native_level(saved).document;
    expect(restored.active_camera == first && restored.active_environment == first && restored.record_at(2).parent == first &&
               restored.record_at(2).id == child && restored.record_at(0).components.collider->mesh == mesh_id &&
               restored.record_at(0).components.script.has_value() && close(scene::scene_environment(restored).strength, .8f),
           "components, hierarchy, and active selectors round-trip");
    expect(close(scene::extract_render_world(restored, database).sections[0].material.roughness, .24f),
           "restored material slots are resolved from the same native assets");

    const auto captured = scene::capture_composition(restored, first);
    const auto composition_id = database.create("Chair assembly", captured);
    auto       graph = captured.graph;
    expect(scene::apply_property_edit(graph, {first, "name", "Reusable chair"}) &&
               scene::apply_property_edit(graph, {child, "transform.position.y", "4 cm"}),
           "the same property operations edit reusable entities");
    scene::edit_entity_component(graph, first, scene::ComponentOperation::Remove, "camera");
    scene::reparent(graph, child, 0);
    scene::replace_composition_graph(database, composition_id, std::move(graph));
    auto const& edited = database.find(composition_id)->get<assets::CompositionAsset>()->graph;
    expect(edited.record_at(0).name == "Reusable chair" && !edited.record_at(0).components.camera && edited.record_at(1).id == child &&
               edited.record_at(1).parent == 0 && restored.active_camera == first && restored.record_at(0).components.camera,
           "composition edits preserve graph identity and do not alter the source Level");
    const auto& composition = captured;
    const auto  roots = scene::instantiate_composition(restored, composition, database, second, {8, 0, 0});
    expect(roots.size() == 1 && roots.front() != first && restored.size() == 5 && restored.record_at(3).id == roots.front() &&
               restored.record_at(3).parent == second && restored.record_at(4).parent == roots.front() && restored.record_at(4).id != child,
           "composition placements remap every ID and internal parent, then attach by stable ID");
    expect(restored.record_at(3).components.static_mesh->mesh == mesh_id && close(restored.record_at(3).position.x, 8),
           "composition placements share the same authored mesh and apply the requested root offset");

    scene::edit_entity_component(restored, first, scene::ComponentOperation::Remove, "camera");
    expect(restored.active_camera == 0 && !restored.record_at(0).components.camera &&
               restored.record_at(0).components.static_mesh.has_value(),
           "removing an active Camera clears the active selector and keeps the entity's other components");
    scene::remove_entity(restored, first);
    expect(restored.active_environment == 0, "deleting the active Environment's owner restores the world default");

    scene::LevelDocument bulk;
    bulk.reserve(10000);
    for (unsigned i = 0; i < 10000; ++i)
        scene::place_mesh(bulk, mesh_id, "Chair");
    const auto reused = scene::extract_render_world(bulk, database);
    expect(reused.sections.size() == 20000 &&
               std::ranges::all_of(reused.sections,
                                   [&](const auto& section) { return section.mesh == (section.primitive == 0 ? seat : frame); }),
           "10,000 ordinary placements share immutable primitive geometry");
    const auto new_seat = triangle(-1);
    database.replace(mesh_id, assets::StaticMeshAsset{{{new_seat, 0}, {frame, 1}}, {{"Seat", oak_id}, {"Frame", oak_id}}});
    const auto refreshed = scene::extract_render_world(bulk, database);
    expect(refreshed.sections.size() == reused.sections.size() &&
               std::ranges::all_of(refreshed.sections,
                                   [&](const auto& section) { return section.mesh == (section.primitive == 0 ? new_seat : frame); }),
           "a geometry revision updates every existing placement by stable asset ID");
}

void shared_authoring() {
    using namespace scene;
    ProjectAuthoringSession session;
    auto                    level = create_default_level();
    const auto              camera = level.active_camera;
    const auto              original_name = level.record_at(0).name;
    const auto              id = session.add_level(std::move(level), "Test", {}, {}, true);
    const DocumentKey       key{DocumentKind::Level, id};
    const auto              document = [&]() -> LevelDocument const& { return *session.find_level(id)->document; };

    const std::array invalid{PropertyEdit{camera, "name", "Temporary"}, PropertyEdit{camera, "transform.position.x", "invalid"}};
    bool             rejected = false;
    auto             staged = document();
    try {
        apply_property_edits(staged, invalid);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    expect(rejected && staged.record_at(0).name == original_name && !session.can_undo(),
           "A rejected property batch must not publish its first edit.");

    auto       assets = std::make_shared<assets::AssetDatabase>(*session.database());
    const auto entity = create_entity(staged, *assets, EntityTemplate::Box, {});
    const auto asset = staged.record(staged.entities().back()).components.static_mesh->mesh;
    const auto next_entity = staged.next_entity_id;
    rejected = false;
    try {
        session.commit({.level = id, .document = staged});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    expect(rejected && !session.can_undo() && !session.dirty(key) && session.database()->find(asset) == nullptr,
           "An invalid dependency must leave the project drafts and history unchanged.");
    auto result = session.commit({.level = id, .document = std::move(staged), .database = assets});
    expect(std::ranges::contains(result.documents, key) &&
               std::ranges::contains(result.documents, DocumentKey{DocumentKind::Asset, asset}) &&
               extract_render_world(document(), *session.database()).sections.size() == 1 && session.dirty(key),
           "Authoring must publish a placement and its asset as one edit.");
    session.restore(HistoryDirection::Undo);
    expect(!session.dirty(key) && session.database()->find(asset) == nullptr && document().next_entity_id == next_entity,
           "Undo must restore the saved Level and catalog while preserving entity ID allocation.");
    session.restore(HistoryDirection::Redo);
    expect(session.dirty(key) && session.database()->find(asset) != nullptr && document().record(document().entities().back()).id == entity,
           "Redo must restore the asset and Level together.");

    staged = document();
    set_world_position(staged, entity, {2, 0, 0});
    session.commit({.level = id, .document = std::move(staged)});
    session.restore(HistoryDirection::Undo);
    expect(close(document().record(document().entities().back()).position.x, 0), "Undo must recover the placement before its move.");

    staged = document();
    expect(apply_property_edits(staged, std::array{PropertyEdit{entity, "name", "Fixture"}}),
           "Valid shared property values must update a draft.");
    session.commit({.level = id, .document = std::move(staged)});
    expect(!session.can_redo() && document().record(document().entities().back()).name == "Fixture",
           "A new edit after undo replaces the redo branch.");
}
} // namespace

int main() try {
    native_scene();
    shared_authoring();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
