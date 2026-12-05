#include "engine/renderer/emitters/lights.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
using namespace tajs;

void expect(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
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
    const auto oak_id = database.create("Oak", oak);
    assets::MaterialInstanceAsset satin;
    satin.parent = oak_id;
    satin.overrides.surface.roughness = .24f;
    satin.overridden.set(static_cast<unsigned>(scene::MaterialProperty::Roughness));
    const auto satin_id = database.create("Satin", satin);
    const auto seat = triangle(0);
    const auto frame = triangle(2);
    const auto mesh_id = database.create("Chair", assets::StaticMeshAsset{{{seat, 0}, {frame, 1}},
                                                                         {{"Seat", oak_id}, {"Frame", oak_id}}});

    scene::SceneDocument scene_doc;
    const auto first = scene::place_mesh(scene_doc, mesh_id, "Chair 1");
    const auto second = scene::place_mesh(scene_doc, mesh_id, "Chair 2", {5, 0, 0});
    const auto child = scene::place_mesh(scene_doc, mesh_id, "Child", {0, 1, 0}, first);
    scene::resolve_scene_assets(scene_doc, database);
    expect(scene_doc.objects[0].resolved_primitives == scene_doc.objects[1].resolved_primitives,
           "ordinary placements share resolved mesh resources");
    expect(scene_doc.objects[0].mesh == seat, "native primitive geometry is shared by address");

    scene::set_material_slot(scene_doc, first, "Seat", satin_id);
    scene::set_material_roughness(scene_doc, second, .8f);
    auto &parts = scene_doc.objects[0].components;
    parts.light.emplace();
    parts.camera.emplace();
    parts.camera->position = {0, 2, 0};
    parts.camera->vertical_fov_degrees = 37;
    parts.environment = scene::Environment{};
    parts.environment->strength = .8f;
    parts.collider = scene::ColliderComponent{scene::ColliderComponent::Kind::Mesh, {1, 1, 1}, mesh_id};
    parts.script = scene::ScriptComponent{std::filesystem::absolute("chair.script")};
    scene_doc.active_camera = first;
    scene_doc.active_environment = first;
    scene::resolve_scene_assets(scene_doc, database);
    const auto published = renderer::build_scene(scene_doc);
    expect(published.instances.size() == 6 && published.instances[1].id == first && published.instances[1].primitive == 1,
           "all native primitives publish with common entity ID and separate surface identity");
    expect(published.instances[0].mesh == published.instances[2].mesh &&
           published.instances[1].mesh == published.instances[3].mesh, "publication keeps one geometry object per primitive");
    expect(close(published.instances[0].material.roughness, .24f) && close(published.instances[1].material.roughness, .42f),
           "a material slot override leaves the other slot inherited");
    expect(close(published.instances[2].material.roughness, .8f) && close(published.instances[3].material.roughness, .8f),
           "explicit entity overrides are applied across the entity's slots");
    expect(renderer::build_lights(scene_doc).size() == 2, "a mesh entity can have a point light component");
    expect(close(scene::evaluate_scene_camera(scene_doc).position.y, 2) &&
           close(scene::evaluate_scene_camera(scene_doc).vertical_fov_degrees, 37), "camera component is selected and transformed");

    oak.surface.roughness = .68f;
    database.replace(oak_id, oak);
    scene::resolve_scene_assets(scene_doc, database);
    const auto updated = renderer::build_scene(scene_doc);
    expect(close(updated.instances[0].material.roughness, .24f) && close(updated.instances[1].material.roughness, .68f) &&
           close(updated.instances[2].material.roughness, .8f) && close(updated.instances[5].material.roughness, .68f),
           "the material edit reaches inherited users and preserves inherited-instance and entity overrides");

    std::ostringstream saved;
    scene::write_scene(saved, scene_doc);
    std::istringstream restored_source(saved.str());
    auto restored = scene::parse_scene(restored_source, {}, &database);
    expect(restored.active_camera == first && restored.active_environment == first &&
           restored.objects[2].parent == first && restored.objects[2].id == child &&
           restored.objects[0].components.collider->mesh == mesh_id && restored.objects[0].components.script.has_value() &&
           close(scene::scene_environment(restored).strength, .8f), "components, hierarchy, and active selectors round-trip");
    expect(close(renderer::build_scene(restored).instances[0].material.roughness, .24f),
           "restored material slots are resolved from the same native assets");

    const auto prefab = scene::capture_prefab(restored, first);
    const auto roots = scene::instantiate_prefab(restored, prefab, database, second, {8, 0, 0});
    expect(roots.size() == 1 && roots.front() != first && restored.objects.size() == 5 &&
           restored.objects[3].id == roots.front() && restored.objects[3].parent == second &&
           restored.objects[4].parent == roots.front() && restored.objects[4].id != child,
           "prefab placements remap every ID and internal parent, then attach by stable ID");
    expect(restored.objects[3].mesh == seat && close(restored.objects[3].position.x, 8),
           "prefab placements share the same authored mesh and apply the requested root offset");

    scene::remove_entity(restored, first);
    expect(restored.active_camera == 0 && restored.active_environment == 0,
           "deleting an active component's owner restores the world default");

    scene::SceneDocument bulk;
    bulk.objects.reserve(10000);
    for (unsigned i = 0; i < 10000; ++i) scene::place_mesh(bulk, mesh_id, "Chair");
    scene::resolve_scene_assets(bulk, database);
    const auto reused = bulk.objects.front().resolved_primitives;
    expect(std::ranges::all_of(bulk.objects, [&](const auto &object) { return object.resolved_primitives == reused; }),
           "10,000 ordinary placements share a resolved primitive array");
    const auto new_seat = triangle(-1);
    database.replace(mesh_id, assets::StaticMeshAsset{{{new_seat, 0}, {frame, 1}}, {{"Seat", oak_id}, {"Frame", oak_id}}});
    scene::resolve_scene_assets(bulk, database);
    const auto refreshed = bulk.objects.front().resolved_primitives;
    expect(refreshed != reused && std::ranges::all_of(bulk.objects, [&](const auto &object) {
               return object.resolved_primitives == refreshed && object.mesh == new_seat;
           }), "a geometry revision updates every existing placement by stable asset ID");
}
} // namespace

int main() try {
    native_scene();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
