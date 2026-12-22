#include "engine/scene/scene_instances.h"
#include "tests/native/scene/scene_fixture.h"
#include "tests/support/environment.h"
#include "engine/scene/authoring.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/render_world.h"
#include "engine/scene/document.h"
#include "engine/scene/components.h"
#include "engine/project/project_authoring_session.h"
#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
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
    const auto mesh_id =
        database.create("Chair", assets::StaticMeshAsset{{{seat, 0}, {frame, 1}},
                                                         {{.name = "Seat", .material = oak_id}, {.name = "Frame", .material = oak_id}}});

    scene::SceneDocument scene_doc;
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
    expect(std::ranges::count_if(published.lights,
                                 [&](auto const& light) { return light.kind == scene::LightKind::Point && light.entity == first; }) == 1,
           "a mesh entity can have a point light component");
    expect(close(scene::evaluate_scene_camera(scene_doc).position.y, 2) &&
               close(scene::evaluate_scene_camera(scene_doc).vertical_fov_degrees, 37),
           "camera component is selected and transformed");

    oak.surface.roughness = .68f;
    database.replace(oak_id, oak);
    const auto updated = scene::extract_render_world(scene_doc, database);
    expect(close(updated.sections[0].material.roughness, .24f) && close(updated.sections[1].material.roughness, .68f) &&
               close(updated.sections[2].material.roughness, .8f) && close(updated.sections[5].material.roughness, .68f),
           "the material edit reaches inherited users and preserves explicit overrides on material instances");

    const auto saved = tajs::test::scene_bytes(assets::new_asset_id(), "Chairs", scene_doc);
    auto       restored = tajs::test::scene_from_bytes(saved);
    expect(restored.active_camera == first && restored.active_environment == first && restored.record_at(2).parent == first &&
               restored.record_at(2).id == child && restored.record_at(0).components.collider->mesh == mesh_id &&
               restored.record_at(0).components.script.has_value() && close(scene::scene_environment(restored).strength, .8f),
           "components, hierarchy, and active selectors round-trip");
    expect(close(scene::extract_render_world(restored, database).sections[0].material.roughness, .24f),
           "restored material slots are resolved from the same native assets");

    const auto captured = scene::capture_scene(restored, first);
    const auto composition_id = database.create("Chair assembly", captured);
    auto       graph = captured.graph;
    expect(scene::apply_property_edit(graph, {first, "name", "Reusable chair"}) &&
               scene::apply_property_edit(graph, {child, "transform.position.y", "4 cm"}),
           "the same property operations edit reusable entities");
    scene::edit_entity_component(graph, first, scene::ComponentOperation::Remove, "camera");
    scene::reparent(graph, child, 0);
    scene::replace_scene_graph(database, composition_id, std::move(graph));
    auto const& edited = database.find(composition_id)->get<assets::SceneAsset>()->graph;
    expect(edited.record_at(0).name == "Reusable chair" && !edited.record_at(0).components.camera && edited.record_at(1).id == child &&
               edited.record_at(1).parent == 0 && restored.active_camera == first && restored.record_at(0).components.camera,
           "composition edits preserve graph identity and do not alter the source Level");
    auto const  captured_id = database.create("Captured chair", captured);
    auto const  placement = scene::place_scene_instance(restored, database, captured_id, {8, 0, 0}, second);
    auto const  resolved = scene::resolve_scene_instances(restored, database);
    auto const& world = resolved.graph;
    auto const  member = std::ranges::find_if(
        resolved.origins, [&](auto const& origin) { return origin.instance == placement && origin.path.back().entity == first; });
    ASSERT_NE(member, resolved.origins.end());
    expect(restored.size() == 4 && world.size() == 6 && world.record(placement).parent == second &&
               world.record(member->entity).parent == placement && world.record(member->entity).components.static_mesh->mesh == mesh_id &&
               close(restored.record(placement).position.x, 8),
           "A placement keeps its pose and parents the inherited hierarchy.");
    EXPECT_TRUE(std::ranges::any_of(resolved.origins, [&](auto const& origin) {
        return origin.instance == placement && origin.path.back().entity == child && world.record(origin.entity).parent == member->entity;
    }));

    scene::edit_entity_component(restored, first, scene::ComponentOperation::Remove, "camera");
    expect(restored.active_camera == 0 && !restored.record_at(0).components.camera &&
               restored.record_at(0).components.static_mesh.has_value(),
           "removing an active Camera clears the active selector and keeps the entity's other components");
    scene::remove_entity(restored, first);
    expect(restored.active_environment == 0, "deleting the active Environment's owner restores the world default");

    scene::SceneDocument bulk;
    bulk.reserve(10000);
    for (unsigned i = 0; i < 10000; ++i)
        scene::place_mesh(bulk, mesh_id, "Chair");
    const auto reused = scene::extract_render_world(bulk, database);
    expect(reused.sections.size() == 20000 &&
               std::ranges::all_of(reused.sections,
                                   [&](const auto& section) { return section.mesh == (section.primitive == 0 ? seat : frame); }),
           "10,000 ordinary placements share immutable primitive geometry");
    const auto new_seat = triangle(-1);
    database.replace(mesh_id, assets::StaticMeshAsset{{{new_seat, 0}, {frame, 1}},
                                                      {{.name = "Seat", .material = oak_id}, {.name = "Frame", .material = oak_id}}});
    const auto refreshed = scene::extract_render_world(bulk, database);
    expect(refreshed.sections.size() == reused.sections.size() &&
               std::ranges::all_of(refreshed.sections,
                                   [&](const auto& section) { return section.mesh == (section.primitive == 0 ? new_seat : frame); }),
           "a geometry revision updates every existing placement by stable asset ID");
}

void shared_authoring() {
    using namespace scene;
    ProjectAuthoringSession session;
    auto                    level = create_default_scene();
    const auto              camera = level.active_camera;
    const auto              original_name = level.record_at(0).name;
    const auto              id = session.add_scene(std::move(level), "Test", {}, {}, true);
    const DocumentKey       key{DocumentKind::Scene, id};
    const auto              document = [&]() -> SceneDocument const& { return *session.find_scene(id)->document; };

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
    auto const asset = assets->duplicate(staged.get<StaticMeshComponent>(entity).mesh, "Project box");
    staged.patch<StaticMeshComponent>(entity, [&](auto& component) { component.mesh = asset; });
    const auto next_entity = staged.next_entity_id;
    rejected = false;
    try {
        session.commit({.scene = id, .document = staged});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    expect(rejected && !session.can_undo() && !session.dirty(key) && session.database()->find(asset) == nullptr,
           "An invalid dependency must leave the project drafts and history unchanged.");
    auto result = session.commit({.scene = id, .document = std::move(staged), .database = assets});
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
    session.commit({.scene = id, .document = std::move(staged)});
    session.restore(HistoryDirection::Undo);
    expect(close(document().record(document().entities().back()).position.x, 0), "Undo must recover the placement before its move.");

    staged = document();
    expect(apply_property_edits(staged, std::array{PropertyEdit{entity, "name", "Fixture"}}),
           "Valid shared property values must update a draft.");
    session.commit({.scene = id, .document = std::move(staged)});
    expect(!session.can_redo() && document().record(document().entities().back()).name == "Fixture",
           "A new edit after undo replaces the redo branch.");
}

void camera_medium() {
    scene::Camera camera;
    camera.position = {1.0F, 2.0F, -3.0F};
    camera.medium_absorption = {0.1F, 0.25F, 0.5F};
    camera.medium_scattering = {0.01F, 0.02F, 0.03F};
    camera.medium_anisotropy = -0.35F;
    auto       level = scene::create_default_scene(camera);
    auto const id = level.active_camera;
    auto const original = level.get<scene::CameraComponent>(id);
    expect(close(original.medium_absorption.x, camera.medium_absorption.x) &&
               close(original.medium_scattering.z, camera.medium_scattering.z) &&
               close(original.medium_anisotropy, camera.medium_anisotropy),
           "Creating a Level from a camera must preserve its initial participating medium.");
    std::array const edits{
        scene::PropertyEdit{id, "camera.medium_absorption.r", "0.2"},  scene::PropertyEdit{id, "camera.medium_absorption.g", "0.4"},
        scene::PropertyEdit{id, "camera.medium_absorption.b", "0.6"},  scene::PropertyEdit{id, "camera.medium_scattering.r", "0.03"},
        scene::PropertyEdit{id, "camera.medium_scattering.g", "0.02"}, scene::PropertyEdit{id, "camera.medium_scattering.b", "0.01"},
        scene::PropertyEdit{id, "camera.medium_anisotropy", "0.45"},   scene::PropertyEdit{id, "transform.scale.x", "2"}};
    expect(scene::apply_property_edits(level, edits), "Every camera-medium channel must be authorable through shared properties.");
    auto const authored = level.get<scene::CameraComponent>(id);
    expect(authored != original && close(authored.medium_absorption.x, 0.2F) && close(authored.medium_absorption.y, 0.4F) &&
               close(authored.medium_absorption.z, 0.6F) && close(authored.medium_scattering.x, 0.03F) &&
               close(authored.medium_scattering.y, 0.02F) && close(authored.medium_scattering.z, 0.01F) &&
               close(authored.medium_anisotropy, 0.45F),
           "Camera component equality and property edits must retain independent RGB coefficients and phase anisotropy.");
    auto const encoded = tajs::test::scene_bytes(assets::new_asset_id(), "Camera medium", level);
    auto const restored = tajs::test::scene_from_bytes(encoded);
    expect(restored.get<scene::CameraComponent>(id) == authored, "Native Level camera media must round-trip without losing coefficients.");
    auto const evaluated = scene::evaluate_scene_camera(restored);
    expect(close(evaluated.medium_absorption.x, 0.2F) && close(evaluated.medium_absorption.y, 0.4F) &&
               close(evaluated.medium_absorption.z, 0.6F) && close(evaluated.medium_scattering.x, 0.03F) &&
               close(evaluated.medium_scattering.y, 0.02F) && close(evaluated.medium_scattering.z, 0.01F) &&
               close(evaluated.medium_anisotropy, 0.45F),
           "Camera transform evaluation must preserve world-distance medium coefficients instead of scaling them with the camera entity.");

    auto const expect_rejected = [](auto const& operation, char const* message) {
        bool rejected = false;
        try {
            operation();
        } catch (std::exception const&) {
            rejected = true;
        }
        expect(rejected, message);
    };
    std::array const invalid_edits{
        scene::PropertyEdit{id, "camera.medium_absorption.r", "-0.1"}, scene::PropertyEdit{id, "camera.medium_scattering.g", "-0.1"},
        scene::PropertyEdit{id, "camera.medium_absorption.b", "nan"},  scene::PropertyEdit{id, "camera.medium_scattering.b", "inf"},
        scene::PropertyEdit{id, "camera.medium_anisotropy", "-1"},     scene::PropertyEdit{id, "camera.medium_anisotropy", "1"}};
    for (auto const& edit : invalid_edits) {
        expect_rejected([&] { static_cast<void>(scene::apply_property_edit(level, edit)); },
                        "Invalid camera-medium property values must be rejected.");
        expect(level.get<scene::CameraComponent>(id) == authored, "A rejected medium edit must preserve all authored camera values.");
    }
    std::array const invalid_batch{scene::PropertyEdit{id, "camera.medium_absorption.r", "0.9"},
                                   scene::PropertyEdit{id, "camera.medium_anisotropy", "1"}};
    expect_rejected([&] { static_cast<void>(scene::apply_property_edits(level, invalid_batch)); },
                    "Invalid medium batches must reject the entire transaction.");
    expect(level.get<scene::CameraComponent>(id) == authored, "A rejected medium batch must roll back its earlier valid coefficients.");

    auto  encoded_json = nlohmann::json::parse(encoded);
    auto& optics = encoded_json["payload"]["graph"]["entities"][0]["components"]["camera"];
    expect(encoded_json["payload"]["graph"]["entities"][0]["id"] == id, "The fixture must address its active camera record.");
    for (auto const* field : {"medium_absorption", "medium_scattering", "medium_anisotropy"}) {
        optics.erase(field);
    }
    auto const legacy = tajs::test::scene_from_bytes(encoded_json.dump());
    auto const vacuum = scene::evaluate_scene_camera(legacy);
    expect(vacuum.medium_absorption.x == 0.0F && vacuum.medium_absorption.y == 0.0F && vacuum.medium_absorption.z == 0.0F &&
               vacuum.medium_scattering.x == 0.0F && vacuum.medium_scattering.y == 0.0F && vacuum.medium_scattering.z == 0.0F &&
               vacuum.medium_anisotropy == 0.0F,
           "Older native cameras without medium fields must remain vacuum cameras.");
    optics["medium_absorption"] = {-0.1F, 0.0F, 0.0F};
    expect_rejected([&] { static_cast<void>(tajs::assets::decode_native_asset(encoded_json.dump(), {})); },
                    "Native decoding must reject negative camera extinction.");
    optics["medium_absorption"] = {std::numeric_limits<float>::max(), 0.0F, 0.0F};
    optics["medium_scattering"] = {std::numeric_limits<float>::max(), 0.0F, 0.0F};
    expect_rejected([&] { static_cast<void>(tajs::assets::decode_native_asset(encoded_json.dump(), {})); },
                    "Finite coefficients whose total extinction overflows must be rejected before GPU publication.");
    auto invalid = evaluated;
    invalid.medium_scattering.z = std::numeric_limits<float>::infinity();
    expect_rejected([&] { scene::validate_camera_clip(invalid); },
                    "Direct camera publication must reject nonfinite scattering coefficients.");
    invalid = evaluated;
    invalid.medium_anisotropy = 1.0F;
    expect_rejected([&] { scene::validate_camera_clip(invalid); },
                    "Direct camera publication must reject singular HG anisotropy endpoints.");
}
} // namespace

TEST(SceneNativeComponents, NativeScene) { native_scene(); }

TEST(SceneNativeComponents, SharedAuthoring) { shared_authoring(); }

TEST(SceneNativeComponents, CameraMedium) { camera_medium(); }

TEST(SceneNativeComponents, ComponentClipboardPreservesBindingsAndRoles) {
    using namespace tajs;
    using scene::ComponentKind;
    using scene::ComponentOperation;

    scene::SceneDocument world;
    auto const           source = world.insert({.name = "Source"});
    auto const           target = world.insert({.name = "Target"});
    scene::edit_entity_component(world, source, ComponentOperation::Attach, "point-light");
    scene::edit_entity_component(world, target, ComponentOperation::Attach, "directional-light");
    EXPECT_THROW(scene::edit_entity_component(world, target, ComponentOperation::Activate, "directional-light"), std::invalid_argument);
    auto const point = scene::copy_component_values(world.record(source).components, ComponentKind::PointLight);
    ASSERT_TRUE(point);
    auto const before_mismatch = world.registry().cursor();
    EXPECT_THROW(scene::set_component_values(world, target, "directional-light", &*point), std::invalid_argument);
    EXPECT_FALSE(world.registry().changed_since(before_mismatch));
    EXPECT_EQ(world.get<scene::LightComponent>(target).kind, scene::LightKind::Directional);
    EXPECT_FALSE(scene::copy_component_values(world.record(target).components, ComponentKind::PointLight));

    auto const source_mesh = assets::new_asset_id();
    auto const target_mesh = assets::new_asset_id();
    scene::edit_entity_component(world, source, ComponentOperation::Attach, "static-mesh", source_mesh);
    scene::edit_entity_component(world, target, ComponentOperation::Attach, "static-mesh", target_mesh);
    world.patch<scene::StaticMeshComponent>(source, [](auto& mesh) {
        mesh.visible = false;
        mesh.anchor_height_m = 2.F;
    });
    world.patch<scene::StaticMeshComponent>(target, [](auto& mesh) {
        mesh.terrain_region = scene::TerrainRegion{1, 2};
        mesh.anchor_height_m = 3.F;
    });
    auto const mesh = scene::copy_component_values(world.record(source).components, ComponentKind::StaticMesh);
    ASSERT_TRUE(mesh);
    scene::set_component_values(world, target, "static-mesh", &*mesh);
    auto const pasted = world.get<scene::StaticMeshComponent>(target);
    EXPECT_EQ(pasted.mesh, source_mesh);
    EXPECT_FALSE(pasted.visible);
    EXPECT_EQ(pasted.anchor_height_m, 3.F);
    EXPECT_EQ(pasted.terrain_region, (scene::TerrainRegion{1, 2}));
    scene::set_component_values(world, target, "static-mesh", nullptr);
    auto const reset = world.get<scene::StaticMeshComponent>(target);
    EXPECT_EQ(reset.mesh, source_mesh);
    EXPECT_TRUE(reset.visible);
    EXPECT_EQ(reset.anchor_height_m, pasted.anchor_height_m);
    EXPECT_EQ(reset.terrain_region, pasted.terrain_region);

    auto const before_geometry_conflict = world.registry().cursor();
    EXPECT_THROW(scene::edit_entity_component(world, target, ComponentOperation::Attach, "terrain", target_mesh), std::invalid_argument);
    EXPECT_FALSE(world.registry().changed_since(before_geometry_conflict));

    scene::edit_entity_component(world, source, ComponentOperation::Remove, "static-mesh");
    scene::edit_entity_component(world, target, ComponentOperation::Remove, "static-mesh");
    scene::edit_entity_component(world, source, ComponentOperation::Attach, "terrain", source_mesh);
    scene::edit_entity_component(world, target, ComponentOperation::Attach, "terrain", target_mesh);
    world.patch<scene::TerrainComponent>(source, [](auto& terrain) { terrain.surface.visible = false; });
    auto const terrain = scene::copy_component_values(world.record(source).components, ComponentKind::Terrain);
    ASSERT_TRUE(terrain);
    scene::set_component_values(world, target, "terrain", &*terrain);
    EXPECT_EQ(world.get<scene::TerrainComponent>(target).surface.mesh, target_mesh);
    EXPECT_FALSE(world.get<scene::TerrainComponent>(target).surface.visible);
    scene::set_component_values(world, target, "terrain", nullptr);
    EXPECT_EQ(world.get<scene::TerrainComponent>(target).surface.mesh, target_mesh);
    EXPECT_TRUE(world.get<scene::TerrainComponent>(target).surface.visible);
    EXPECT_EQ(world.get<scene::LightComponent>(target).kind, scene::LightKind::Directional);
#ifdef TAJS_SCENE_TEST_COMPONENT
    EXPECT_FALSE(scene::component_descriptor(ComponentKind::TestLink).show_in_inspector);
#endif
}
