#include "engine/scene/authoring.h"
#include "engine/scene/authoring_history.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/evaluated_world.h"
#include "engine/scene/native_level.h"
#include "engine/scene/components.h"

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
    satin.overridden.set(static_cast<unsigned>(scene::MaterialProperty::Roughness));
    const auto satin_id = database.create("Satin", satin);
    const auto seat = triangle(0);
    const auto frame = triangle(2);
    const auto mesh_id = database.create("Chair", assets::StaticMeshAsset{{{seat, 0}, {frame, 1}}, {{"Seat", oak_id}, {"Frame", oak_id}}});

    scene::LevelDocument scene_doc;
    const auto           first = scene::place_mesh(scene_doc, mesh_id, "Chair 1");
    const auto           second = scene::place_mesh(scene_doc, mesh_id, "Chair 2", {5, 0, 0});
    const auto           child = scene::place_mesh(scene_doc, mesh_id, "Child", {0, 1, 0}, first);
    const auto           placements = scene::evaluate_world(scene_doc, database);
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
    auto& parts = scene_doc.objects[0].components;
    expect(scene::apply_property_edit(scene_doc, {first, "transform.position.y", "2 m"}) &&
               scene::apply_property_edit(scene_doc, {first, "camera.fov", "37"}),
           "Camera optics and the owning entity's pose are separately authored");
    bool duplicate_camera_rejected = false;
    try {
        scene::edit_entity_component(scene_doc, first, scene::ComponentOperation::Attach, "camera");
    } catch (const std::invalid_argument&) {
        duplicate_camera_rejected = true;
    }
    expect(duplicate_camera_rejected && close(parts.camera->vertical_fov_degrees, 37),
           "attaching a duplicate Camera preserves its existing settings");
    parts.environment->strength = .8f;
    parts.collider = scene::ColliderComponent{scene::ColliderComponent::Kind::Mesh, {1, 1, 1}, mesh_id};
    const auto published = scene::evaluate_world(scene_doc, database);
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
    const auto updated = scene::evaluate_world(scene_doc, database);
    expect(close(updated.sections[0].material.roughness, .24f) && close(updated.sections[1].material.roughness, .68f) &&
               close(updated.sections[2].material.roughness, .8f) && close(updated.sections[5].material.roughness, .68f),
           "the material edit reaches inherited users and preserves explicit overrides on material instances");

    const auto saved = scene::encode_native_level({assets::new_asset_id(), "Chairs", 1, scene_doc});
    auto       restored = scene::decode_native_level(saved).document;
    expect(restored.active_camera == first && restored.active_environment == first && restored.objects[2].parent == first &&
               restored.objects[2].id == child && restored.objects[0].components.collider->mesh == mesh_id &&
               restored.objects[0].components.script.has_value() && close(scene::scene_environment(restored).strength, .8f),
           "components, hierarchy, and active selectors round-trip");
    expect(close(scene::evaluate_world(restored, database).sections[0].material.roughness, .24f),
           "restored material slots are resolved from the same native assets");

    const auto composition = scene::capture_composition(restored, first);
    const auto roots = scene::instantiate_composition(restored, composition, database, second, {8, 0, 0});
    expect(roots.size() == 1 && roots.front() != first && restored.objects.size() == 5 && restored.objects[3].id == roots.front() &&
               restored.objects[3].parent == second && restored.objects[4].parent == roots.front() && restored.objects[4].id != child,
           "composition placements remap every ID and internal parent, then attach by stable ID");
    expect(restored.objects[3].components.static_mesh->mesh == mesh_id && close(restored.objects[3].position.x, 8),
           "composition placements share the same authored mesh and apply the requested root offset");

    scene::edit_entity_component(restored, first, scene::ComponentOperation::Remove, "camera");
    expect(restored.active_camera == 0 && !restored.objects[0].components.camera && restored.objects[0].components.static_mesh.has_value(),
           "removing an active Camera clears the active selector and keeps the entity's other components");
    scene::remove_entity(restored, first);
    expect(restored.active_environment == 0, "deleting the active Environment's owner restores the world default");

    scene::LevelDocument bulk;
    bulk.objects.reserve(10000);
    for (unsigned i = 0; i < 10000; ++i)
        scene::place_mesh(bulk, mesh_id, "Chair");
    const auto reused = scene::evaluate_world(bulk, database);
    expect(reused.sections.size() == 20000 &&
               std::ranges::all_of(reused.sections,
                                   [&](const auto& section) { return section.mesh == (section.primitive == 0 ? seat : frame); }),
           "10,000 ordinary placements share immutable primitive geometry");
    const auto new_seat = triangle(-1);
    database.replace(mesh_id, assets::StaticMeshAsset{{{new_seat, 0}, {frame, 1}}, {{"Seat", oak_id}, {"Frame", oak_id}}});
    const auto refreshed = scene::evaluate_world(bulk, database);
    expect(refreshed.sections.size() == reused.sections.size() &&
               std::ranges::all_of(refreshed.sections,
                                   [&](const auto& section) { return section.mesh == (section.primitive == 0 ? new_seat : frame); }),
           "a geometry revision updates every existing placement by stable asset ID");
}

void shared_authoring() {
    using namespace scene;
    auto                     database = std::make_shared<assets::AssetDatabase>();
    auto                     level = create_default_level();
    const auto               camera = level.active_camera;
    const auto               original_name = level.objects.front().name;
    scene::AuthoringSnapshot current;
    AuthoringHistory         history;
    history.reset(current, {.document = std::move(level), .selection = {camera}, .database = database});
    const auto saved_revision = current.revision;

    const std::array invalid{PropertyEdit{camera, "name", "Temporary"}, PropertyEdit{camera, "transform.position.x", "invalid"}};
    bool             rejected = false;
    try {
        apply_property_edits(current.document, invalid);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    expect(rejected && current.document.objects.front().name == original_name && !history.can_undo(),
           "A rejected property batch must not publish its first edit.");

    auto       draft = current;
    auto       changed_assets = std::make_shared<assets::AssetDatabase>(*database);
    const auto mesh_entity = create_entity(draft.document, *changed_assets, EntityTemplate::Box, {});
    draft.selection = {mesh_entity};
    draft.database = changed_assets;
    history.commit(current, std::move(draft), true);
    const auto placed_revision = current.revision;
    const auto next_entity = current.document.next_entity_id;
    expect(evaluate_world(current.document, *current.database).sections.size() == 1 && placed_revision != saved_revision,
           "Authoring must publish a placement and its asset as one edit.");

    rejected = false;
    try {
        history.restore(current, HistoryDirection::Undo, [](const auto&) { throw std::runtime_error("Cannot publish."); });
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected && current.revision == placed_revision && history.can_undo() && !history.can_redo(),
           "Failure to publish an undo must leave its history and authored state available for retry.");
    expect(history.restore(current, HistoryDirection::Undo) && current.revision == saved_revision && current.database == database &&
               current.selection.id == camera && current.document.next_entity_id == next_entity,
           "Undo must restore both snapshots and the saved revision while preserving entity ID allocation.");
    expect(history.restore(current, HistoryDirection::Redo) && current.revision == placed_revision && current.database == changed_assets &&
               current.selection.id == mesh_entity,
           "Redo must restore the exact asset and Level revision plus focus.");

    auto before_drag = current;
    set_world_position(current.document, mesh_entity, {1, 0, 0});
    set_world_position(current.document, mesh_entity, {2, 0, 0});
    history.commit_preview(current, std::move(before_drag));
    expect(history.restore(current, HistoryDirection::Undo) && current.revision == placed_revision &&
               close(current.document.objects.back().position.x, 0),
           "Many gesture previews must restore their starting placement in one undo.");

    auto replacement = current;
    expect(apply_property_edits(replacement.document, std::array{PropertyEdit{mesh_entity, "name", "Fixture"}}),
           "Valid shared property values must update a draft.");
    history.commit(current, std::move(replacement), true);
    expect(!history.can_redo() && current.document.objects.back().name == "Fixture", "A new edit after undo must replace the redo branch.");
}

void project_history() {
    using namespace scene;
    auto              assets_before = std::make_shared<assets::AssetDatabase>();
    AuthoringHistory  history;
    AuthoringSnapshot active;
    const auto        first = assets::new_asset_id();
    const auto        second = assets::new_asset_id();
    const auto        third = assets::new_asset_id();
    history.reset(active, {.document = create_default_level(), .database = assets_before, .level = first});

    auto       draft = active;
    auto       assets_after = std::make_shared<assets::AssetDatabase>(*assets_before);
    const auto box = create_entity(draft.document, *assets_after, EntityTemplate::Box, {});
    draft.database = assets_after;
    draft.selection = {box};
    history.commit(active, std::move(draft), true);
    const auto first_revision = active.revision;

    history.visit(active, {.document = create_default_level(), .level = second});
    expect(history.can_undo() && active.database == assets_after && history.parked_level(first)->revision == first_revision,
           "Visiting another Level must retain its sibling draft and the shared project catalog.");
    draft = active;
    set_entity_name(draft.document, draft.document.active_camera, "Second Level camera");
    history.commit(active, std::move(draft), true);

    history.visit(active, {.document = create_default_level(), .level = third});
    auto stale_active = active;
    stale_active.level = first;
    bool rejected = false;
    try {
        history.restore(stale_active, HistoryDirection::Undo);
    } catch (const std::logic_error&) {
        rejected = true;
    }
    const auto* parked = history.parked_level(first);
    expect(rejected && parked && parked->revision == first_revision && history.can_undo() && !history.can_redo(),
           "Undo must preserve a parked Level when the caller's active ID is stale.");
    expect(history.restore(active, HistoryDirection::Undo) && active.level == second &&
               active.document.objects.front().name != "Second Level camera",
           "Project undo must navigate to the last edited Level.");
    expect(history.restore(active, HistoryDirection::Undo) && active.level == first && active.database == assets_before &&
               history.parked_level(third),
           "Undo must restore the matching asset snapshot and retain unrelated Level drafts.");
    expect(history.restore(active, HistoryDirection::Redo) && active.level == first && active.selection.id == box &&
               active.database == assets_after,
           "Redo must restore the placement and asset together.");
    expect(history.restore(active, HistoryDirection::Redo) && active.level == second &&
               active.document.objects.front().name == "Second Level camera",
           "Redo must replay project edits across Levels in order.");
}
} // namespace

int main() try {
    native_scene();
    shared_authoring();
    project_history();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
