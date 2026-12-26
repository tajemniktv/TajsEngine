#include "engine/runtime/play_session.h"
#include "engine/assets/primitive_mesh.h"
#include "engine/scene/world_cells.h"
#include "engine/renderer/frame/frame_plan.h"

#include "engine/project/project_authoring_session.h"
#include "engine/runtime/play_preview.h"
#include "engine/scene/particles.h"
#include "engine/scene/scene_instances.h"
#include "tests/support/environment.h"
#include "tests/support/lab_fixture.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tajs::runtime {
namespace {
using namespace std::chrono_literals;
namespace fs = std::filesystem;

std::map<fs::path, std::string> project_files(fs::path const& root) {
    std::map<fs::path, std::string> files;
    for (auto const& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file()) {
            std::ifstream input(entry.path(), std::ios::binary);
            if (!input) {
                throw std::runtime_error("Cannot read test project file " + entry.path().string());
            }
            files.emplace(entry.path().lexically_relative(root), std::string(std::istreambuf_iterator<char>(input), {}));
        }
    }
    return files;
}

TEST(RuntimePlaySession, SlowReaderCrossesCellsWithoutAdvancingItsPredecessorDuringPreparation) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            west = scene::create_entity(level, database, scene::EntityTemplate::Terrain, {});
    auto const            east = scene::add_terrain_region(level, database, west, 1, 0);
    auto const            width = scene::terrain_data(level, database, west)->terrain->width_m;
    // Two distinct props each fit, but together exceed the Play streaming budget.
    for (auto cell : {west, east}) {
        auto mesh = std::make_shared<assets::MeshAsset>(*assets::primitive_mesh(assets::PrimitiveKind::Box));
        mesh->vertices.resize((scene::default_world_cell_budget / 2 + 1024) / sizeof(assets::MeshVertex));
        assets::StaticMeshAsset prop{.primitives = {{mesh, 0}},
                                     .slots = {{.name = "Surface", .material = {}, .id = "surface", .source_key = {}}}};
        auto const              id = scene::place_asset(level, database, database.create(cell == west ? "West" : "East", std::move(prop)));
        scene::reparent(level, id, cell);
    }
    auto const wall = level.insert({.name = "West collider",
                                    .position = {1, 2, 1},
                                    .components = {.collider = scene::ColliderComponent{.dimensions_m = {1, 1, 1}, .mesh = {}}}});
    scene::reparent(level, wall, west);
    auto const  cloth = scene::create_entity(level, database, scene::EntityTemplate::ClothPanel, {0, 5, 0});
    PlaySession play(level, database);
    auto        camera = play.world().camera;
    camera.position = {0, 2, 0};
    play.set_preview_camera(camera);
    auto const first = play.publish();
    auto const epoch = first.version.epoch;
    ASSERT_EQ(first.version.sequence, 1U);
    EXPECT_EQ(play.publish().version, first.version);
    auto const initial = first.snapshot();
    auto const pose = [cloth](auto const& world) {
        auto const part = std::ranges::find(world.sections, cloth, &scene::EvaluatedStaticMeshSection::id);
        return part == world.sections.end() ? nullptr : part->mesh;
    };
    ASSERT_TRUE(pose(initial));
    auto const rest = pose(initial)->vertices.back().position;
    PlayReader fast, slow;
    for (auto* reader : {&fast, &slow}) {
        ASSERT_TRUE(reader->prepare(first.version, epoch));
        EXPECT_EQ(reader->submit(first.version, epoch), 0U);
    }
    camera.position.x = width;
    play.set_preview_camera(camera);
    play.advance(20ms);
    auto const middle = play.publish();
    ASSERT_TRUE(fast.prepare(middle.version, epoch));
    EXPECT_EQ(fast.submit(middle.version, epoch), 0U);
    ASSERT_TRUE(slow.prepare(middle.version, epoch)); // Pipeline still pending.
    play.advance(40ms);
    auto const latest = play.publish();
    EXPECT_EQ(latest.version.tick, 3U);
    EXPECT_EQ(latest.version.sequence, 3U);
    auto const current = latest.snapshot();
    EXPECT_EQ(current.camera.position.x, width);
    EXPECT_TRUE(std::ranges::contains(current.excluded_cells, west));
    EXPECT_FALSE(std::ranges::contains(current.excluded_cells, east));
    ASSERT_TRUE(pose(current));
    auto const moved = pose(current)->vertices.back().position;
    EXPECT_TRUE(moved.x != rest.x || moved.y != rest.y || moved.z != rest.z);
    auto const retained = first.snapshot();
    EXPECT_EQ(retained.camera.position.x, 0.F);
    EXPECT_FALSE(std::ranges::contains(retained.excluded_cells, west));
    EXPECT_TRUE(std::ranges::contains(retained.excluded_cells, east));
    ASSERT_TRUE(pose(retained));
    EXPECT_EQ(pose(retained)->vertices.back().position.y, rest.y);
    ASSERT_TRUE(fast.prepare(latest.version, epoch));
    ASSERT_TRUE(slow.prepare(latest.version, epoch));
    EXPECT_FALSE(slow.submit(middle.version, epoch));
    EXPECT_FALSE(slow.prepare(middle.version, epoch));
    EXPECT_EQ(fast.submit(latest.version, epoch), 0U);
    EXPECT_EQ(slow.submit(latest.version, epoch), 1U);
    EXPECT_EQ(slow.submit(latest.version, epoch), 0U);

    PlaySession restart(level, database);
    camera.position.x = 0;
    restart.set_preview_camera(camera);
    auto const fresh = restart.publish();
    auto const active = fresh.version.epoch;
    EXPECT_NE(active, epoch);
    EXPECT_EQ(fresh.version.scene, first.version.scene);
    EXPECT_EQ(fresh.version.motion, first.version.motion);
    EXPECT_FALSE(fast.submit(latest.version, active));
    EXPECT_TRUE(fast.prepare(fresh.version, active));
    EXPECT_FALSE(fast.prepare(first.version, active));
    EXPECT_EQ(fast.submit(fresh.version, active), 0U);

    // Both cells cannot fit. A remote observer must load the east visuals
    // without unloading the west collider underneath the player.
    auto const& collision = restart.enable_physics();
    ASSERT_TRUE(collision.cast_segment({1, 3, 1}, {1, 1, 1}));
    camera.position.x = width;
    restart.set_observer_camera(camera);
    restart.advance(20ms);
    auto const observed = restart.publish();
    EXPECT_FLOAT_EQ(observed.camera.position.x, width);
    EXPECT_FLOAT_EQ(observed.listener.position.x, 0.F);
    auto const remote = observed.snapshot();
    EXPECT_TRUE(std::ranges::contains(remote.excluded_cells, west));
    EXPECT_FALSE(std::ranges::contains(remote.excluded_cells, east));
    EXPECT_TRUE(collision.cast_segment({1, 3, 1}, {1, 1, 1}));
    restart.set_observer_camera(std::nullopt);
    EXPECT_TRUE(std::ranges::contains(restart.publish().snapshot().excluded_cells, east));
}

TEST(RuntimePlaySession, CameraOnlyPublicationDetachesFromAuthoredCameraWithoutChangingThePriorView) {
    auto const  level = scene::create_default_scene();
    PlaySession play(level, {});
    auto const  first = play.publish();
    ASSERT_NE(level.active_camera, 0U);
    auto camera = first.camera;
    camera.position.x += 12.F;
    play.set_preview_camera(camera);
    auto const second = play.publish();
    EXPECT_EQ(second.version.scene, first.version.scene);
    EXPECT_EQ(second.version.tick, first.version.tick);
    EXPECT_EQ(second.version.sequence, first.version.sequence + 1);
    EXPECT_EQ(first.snapshot().camera_entity, level.active_camera);
    EXPECT_EQ(second.snapshot().camera_entity, 0U);
    EXPECT_EQ(second.snapshot().camera.position.x, camera.position.x);
    EXPECT_NE(first.snapshot().camera.position.x, camera.position.x);
}

TEST(RuntimePlaySession, WinterCourtyardRestoresSnowAndLightsButRestartsCloth) {
    constexpr scene::EntityId      wind_layer = 2, emitter = 3, west_banner = 4, east_banner = 5, west_lamp = 6;
    scene::ProjectAuthoringSession authoring;
    authoring.reset(std::make_unique<scene::NativeProject>(test::lab_directory / "Lab.tproject"));
    auto const  id = authoring.open_scene(test::lab_level("WinterCourtyard.tscene"));
    auto const  root = authoring.find_scene(id)->document;
    PlayPreview preview(id, root, authoring.database(), tajs::renderer::render_extraction(authoring.settings().values));
    auto const  sections = [&]() -> auto const& { return preview.session().world().sections; };
    auto const  snow = [&] {
        std::vector<std::array<float, 3>> positions;
        for (auto const& section : sections()) {
            if (section.id == emitter) {
                positions.push_back({section.transform._41, section.transform._42, section.transform._43});
            }
        }
        return positions;
    };
    auto const banner = [&] { return std::ranges::find(sections(), west_banner, &scene::EvaluatedStaticMeshSection::id); };
    ASSERT_EQ(preview.session().world().camera_entity, 1U);
    ASSERT_EQ(snow().size(), 192U);
    ASSERT_NE(banner(), sections().end());
    auto const rest = banner()->mesh->vertices.back().position.z;
    preview.session().set_light_intensity(west_lamp, 0.F);
    preview.session().advance(100ms);
    auto const saved = snow();
    ASSERT_NE(banner(), sections().end());
    EXPECT_LT(banner()->mesh->vertices.back().position.z, rest);
    preview.save();
    preview.session().set_light_intensity(west_lamp, 16.F);
    preview.session().advance(100ms);
    EXPECT_NE(snow(), saved);
    ASSERT_TRUE(preview.restore());
    EXPECT_EQ(snow(), saved);
    ASSERT_NE(banner(), sections().end());
    EXPECT_NEAR(banner()->mesh->vertices.back().position.z, rest, 1.e-5F);
    EXPECT_FLOAT_EQ(preview.session().level().get<scene::LightComponent>(west_lamp).properties.intensity, 0.F);
    EXPECT_FLOAT_EQ(root->get<scene::LightComponent>(west_lamp).properties.intensity, 8.F);

    auto calm = *root;
    ASSERT_TRUE(scene::set_layer_active(calm, wind_layer, false));
    PlaySession shelter(calm, *authoring.database());
    EXPECT_FALSE(std::ranges::any_of(
        shelter.world().sections, [](auto const& part) { return part.id == emitter || part.id == west_banner || part.id == east_banner; }));
    EXPECT_TRUE(
        std::ranges::any_of(shelter.world().sections, [](auto const& part) { return part.id >= scene::first_inherited_entity_id; }));
    EXPECT_TRUE(std::ranges::contains(shelter.world().lights, west_lamp, &scene::EvaluatedLight::entity));
}

TEST(RuntimePlaySession, ResolvesDraftsIntoOneWorldAndDiscardsLiveChangesOnStop) {
    test::TestDirectory   directory;
    auto const            project_path = directory.path() / L"Play.tproject";
    assets::AssetDatabase catalog;
    scene::SceneDocument  source;
    scene::EntityRecord   sky{.name = "Sky", .id = scene::allocate_entity_id(source)};
    sky.components.environment = scene::Environment{.texture = {},
                                                    .sky_clock = scene::SkyClock{.minutes_per_second = 60.F, .playing = true},
                                                    .source = scene::EnvironmentSource::ProceduralAtmosphere,
                                                    .procedural_sky = {.width = 32, .height = 16, .multiple_scattering = false}};
    source.active_environment = source.insert(std::move(sky));
    scene::EntityRecord lamp{.name = "Lamp", .id = scene::allocate_entity_id(source)};
    lamp.components.light = scene::LightComponent{};
    auto const source_lamp = source.insert(std::move(lamp));
    auto const source_sky = source.active_environment;
    auto const source_id = catalog.create("Linked Scene", assets::SceneAsset{std::move(source)});

    auto       root = scene::create_default_scene();
    auto const camera = root.active_camera;
    auto const placement = scene::place_scene_instance(root, catalog, source_id);
    auto const projected = scene::resolve_scene_instances(root, catalog);
    auto const sky_origin = std::ranges::find_if(projected.origins, [&](scene::SceneEntityOrigin const& origin) {
        return origin.instance == placement && projected.graph.has<scene::Environment>(origin.entity);
    });
    auto const lamp_origin = std::ranges::find_if(projected.origins, [&](scene::SceneEntityOrigin const& origin) {
        return origin.instance == placement && projected.graph.has<scene::LightComponent>(origin.entity);
    });
    ASSERT_NE(sky_origin, projected.origins.end());
    ASSERT_NE(lamp_origin, projected.origins.end());
    auto const linked_sky = sky_origin->entity;
    auto const linked_lamp = lamp_origin->entity;
    root.active_environment = linked_sky;
    auto const root_id = catalog.create("Startup", assets::SceneAsset{std::move(root)});

    scene::ProjectAuthoringSession authoring;
    authoring.reset(scene::NativeProject::create(project_path, "Play", catalog, root_id));
    ASSERT_EQ(authoring.open_scene(authoring.project()->startup_scene()), root_id);
    auto const* source_entry = authoring.project()->asset_store().find(source_id);
    ASSERT_NE(source_entry, nullptr);
    ASSERT_EQ(authoring.open_scene(source_entry->path), source_id);
    auto root_draft = *authoring.find_scene(root_id)->document;
    root_draft.patch<scene::TransformComponent>(camera, [](auto& transform) { transform.position.x = 5.F; });
    authoring.commit({.scene = root_id, .document = std::move(root_draft)});
    auto source_draft = *authoring.find_scene(source_id)->document;
    source_draft.patch<scene::Environment>(source_sky, [](auto& environment) { environment.sky_clock->hours = 8.F; });
    source_draft.patch<scene::LightComponent>(source_lamp, [](auto& light) { light.properties.intensity = 240.F; });
    authoring.commit({.scene = source_id, .document = std::move(source_draft)});

    auto const authored_root = authoring.find_scene(root_id)->document;
    auto const authored_source = authoring.find_scene(source_id)->document;
    auto const draft_catalog = authoring.database();
    auto const authored_clock = authored_source->get<scene::Environment>(source_sky).sky_clock.value();
    auto const authored_camera = authored_root->handle(camera);
    auto const authored_actions = authoring.unsaved_actions();
    auto const saved_files = project_files(directory.path());
    ASSERT_FALSE(saved_files.empty());
    ASSERT_TRUE(authoring.dirty({scene::DocumentKind::Scene, root_id}));
    ASSERT_TRUE(authoring.dirty({scene::DocumentKind::Scene, source_id}));

    ecs::Entity previous_live_camera;
    for (int attempt = 0; attempt < 2; ++attempt) {
        {
            PlaySession play(*authored_root, *draft_catalog, tajs::renderer::render_extraction(authoring.settings().values));
            auto const& live = play.level();
            auto const  live_camera = live.handle(camera);
            auto const  live_sky = live.handle(linked_sky);
            auto const  live_lamp = live.handle(linked_lamp);
            ASSERT_TRUE(live_camera && live_sky && live_lamp);
            EXPECT_EQ(live_camera.world, live_sky.world);
            EXPECT_EQ(live_camera.world, live_lamp.world);
            EXPECT_FALSE(live.registry().valid(authored_camera));
            EXPECT_FALSE(live.registry().valid(previous_live_camera));
            EXPECT_FALSE(authored_root->registry().valid(live_camera));
            previous_live_camera = live_camera;
            EXPECT_EQ(live.registry().count<scene::LinkedSceneInstance>(), 0U);
            EXPECT_EQ(live.active_environment, linked_sky);
            EXPECT_EQ(live.get<scene::Environment>(linked_sky).sky_clock, authored_clock);
            EXPECT_FLOAT_EQ(play.world().camera.position.x, 5.F);
            ASSERT_TRUE(play.world().environment.celestial);
            EXPECT_FLOAT_EQ(play.world().environment.celestial->clock.hours, authored_clock.hours);
            auto const light = std::ranges::find(play.world().lights, linked_lamp, &scene::EvaluatedLight::entity);
            ASSERT_NE(light, play.world().lights.end());
            EXPECT_FLOAT_EQ(light->properties.intensity, 240.F);

            play.input({.type = core::InputType::KeyDown, .key = 'W'});
            play.advance(20ms);
            EXPECT_GT(play.world().camera.position.z, 0.F);
            EXPECT_FLOAT_EQ(live.get<scene::Environment>(linked_sky).sky_clock->hours, 8.02F);
            play.set_light_intensity(linked_lamp, 17.F);
            play.advance(0ns);
            auto const bytes = play.save_state(root_id);
            auto       restored = PlaySession::restore_state(bytes, root_id, *authored_root, *draft_catalog,
                                                             tajs::renderer::render_extraction(authoring.settings().values));
            EXPECT_EQ(restored->save_state(root_id), bytes);
            EXPECT_FALSE(restored->level().registry().valid(live_lamp));
            EXPECT_FLOAT_EQ(restored->level().get<scene::LightComponent>(linked_lamp).properties.intensity, 17.F);
            auto const restored_light = std::ranges::find(restored->world().lights, linked_lamp, &scene::EvaluatedLight::entity);
            ASSERT_NE(restored_light, restored->world().lights.end());
            EXPECT_FLOAT_EQ(restored_light->properties.intensity, 17.F);
            EXPECT_FLOAT_EQ(restored->level().get<scene::Environment>(linked_sky).sky_clock->hours, 8.02F);
            ASSERT_TRUE(restored->world().environment.celestial);
            EXPECT_FLOAT_EQ(restored->world().environment.celestial->clock.hours, 8.02F);
            restored->advance(20ms);
            EXPECT_FLOAT_EQ(restored->world().camera.position.z, play.world().camera.position.z);
            EXPECT_FLOAT_EQ(restored->level().get<scene::Environment>(linked_sky).sky_clock->hours, 8.04F);
            EXPECT_FLOAT_EQ(authored_source->get<scene::LightComponent>(source_lamp).properties.intensity, 240.F);
            EXPECT_THROW((void)PlaySession::restore_state(bytes, source_id, *authored_root, *draft_catalog), std::invalid_argument);
            EXPECT_THROW((void)PlaySession::restore_state(bytes.substr(1), root_id, *authored_root, *draft_catalog), std::invalid_argument);
        }

        EXPECT_EQ(authoring.database(), draft_catalog);
        EXPECT_EQ(authoring.find_scene(root_id)->document, authored_root);
        EXPECT_EQ(authoring.find_scene(source_id)->document, authored_source);
        EXPECT_EQ(authored_source->get<scene::Environment>(source_sky).sky_clock, authored_clock);
        EXPECT_FLOAT_EQ(authored_root->get<scene::TransformComponent>(camera).position.z, 0.F);
        EXPECT_TRUE(authoring.dirty({scene::DocumentKind::Scene, root_id}));
        EXPECT_TRUE(authoring.dirty({scene::DocumentKind::Scene, source_id}));
        EXPECT_EQ(authoring.unsaved_actions(), authored_actions);
        EXPECT_EQ(project_files(directory.path()), saved_files);
    }

    ASSERT_TRUE(authoring.can_undo());
    authoring.restore(scene::HistoryDirection::Undo);
    EXPECT_TRUE(authoring.dirty({scene::DocumentKind::Scene, root_id}));
    EXPECT_FALSE(authoring.dirty({scene::DocumentKind::Scene, source_id}));
    EXPECT_TRUE(authoring.can_redo());
}

TEST(RuntimePlaySession, CollisionWalkUsesFixedPhysicsAndDiscardsCharacterOnStop) {
    auto       level = scene::create_default_scene(scene::Camera{.position = {0, 2, 0}, .pitch = .5F});
    auto const add_box = [&](DirectX::XMFLOAT3 center, DirectX::XMFLOAT3 dimensions) {
        scene::EntityRecord entity{.name = "Collider", .position = center};
        entity.components.collider = scene::ColliderComponent{.dimensions_m = dimensions, .mesh = {}};
        level.insert(std::move(entity));
    };
    add_box({0, -.5F, 0}, {20, 1, 20});
    add_box({0, 1, 2}, {4, 2, .02F});
    assets::AssetDatabase database;
    {
        PlaySession play(level, database);
        auto const  revision = play.camera_revision();
        auto const  scene_revision = play.scene_revision();
        auto&       world = play.enable_physics();
        auto const  trigger = world.create_trigger_box({0, 1, .8F}, {2, 2, .2F});
        play.enable_collision_walk();
        play.enable_collision_walk();
        EXPECT_EQ(&play.enable_physics(), &world);
        play.input({.type = core::InputType::KeyDown, .key = 'W'});
        play.input({.type = core::InputType::KeyDown, .key = 'E'});
        play.advance(19ms);
        EXPECT_EQ(play.camera_revision(), revision);
        play.advance(1ms);
        EXPECT_NEAR(play.world().camera.position.z, .08F, .01F);
        // A detached view must not teleport the walking player or its listener.
        auto observer = play.world().camera;
        observer.position = {200, 100, -200};
        play.set_observer_camera(observer);
        for (int i = 0; i < 10; ++i) {
            play.advance(100ms);
        }
        EXPECT_GT(play.camera_revision(), revision);
        EXPECT_EQ(play.scene_revision(), scene_revision);
        EXPECT_NEAR(play.world().camera.position.z, 1.69F, .08F);
        EXPECT_NEAR(play.world().camera.position.y, 1.62F, .08F);
        auto const detached = play.publish();
        EXPECT_FLOAT_EQ(detached.camera.position.z, -200.F);
        EXPECT_NEAR(detached.listener.position.z, 1.69F, .08F);
        play.set_observer_camera(std::nullopt);
        EXPECT_NEAR(play.publish().camera.position.z, 1.69F, .08F);
        EXPECT_FLOAT_EQ(detached.snapshot().camera.position.z, -200.F);
        auto const events = world.take_character_trigger_events();
        ASSERT_EQ(events.size(), 2U);
        EXPECT_EQ(events.front().trigger, trigger);
        EXPECT_TRUE(events.front().entered);
        EXPECT_FALSE(events.back().entered);
        auto const id = assets::new_asset_id();
        auto       restored = PlaySession::restore_state(play.save_state(id), id, level, database);
        EXPECT_NE(&restored->enable_physics(), &world);
        EXPECT_FLOAT_EQ(restored->world().camera.position.z, play.world().camera.position.z);
        restored->input({.type = core::InputType::KeyDown, .key = 'W'});
        restored->advance(100ms);
        EXPECT_NEAR(restored->world().camera.position.z, 1.69F, .08F);
    }
    PlaySession flight(level, database);
    EXPECT_FLOAT_EQ(flight.world().camera.position.z, 0.F);
    EXPECT_FLOAT_EQ(flight.world().camera.position.y, 2.F);
    flight.input({.type = core::InputType::KeyDown, .key = 'W'});
    for (int i = 0; i < 10; ++i) {
        flight.advance(100ms);
    }
    EXPECT_GT(flight.world().camera.position.z, 3.F);
    EXPECT_GT(flight.world().camera.position.y, 3.F);
}

TEST(RuntimePlaySession, PublishesCompactParticlesOnlyForOptedInRasterPlay) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            owner = level.insert(
        {.name = "Embers", .components = {.particle_emitter = scene::ParticleEmitterComponent{.rate = 20U, .prewarm = false}}});
    scene::RenderSettings settings;
    ASSERT_FALSE(settings.gpu_particle_instances);
    ASSERT_FALSE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    PlaySession control(level, database);
    settings.gpu_particle_instances = true;
    PlaySession compact(level, database, tajs::renderer::render_extraction(settings));
    settings.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    ASSERT_TRUE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    PlaySession ray_view(level, database, tajs::renderer::render_extraction(settings));

    auto const check = [&](unsigned count) {
        auto const& batch = compact.world().particle_batch;
        ASSERT_TRUE(batch);
        EXPECT_TRUE(compact.world().sections.empty());
        EXPECT_EQ(batch->prototype.id, owner);
        ASSERT_EQ(batch->count, count);
        for (auto const* play : {&control, &ray_view}) {
            EXPECT_FALSE(play->world().particle_batch);
            auto const& rows = play->world().sections;
            ASSERT_EQ(rows.size(), count);
            for (unsigned i = 0; i < count; ++i) {
                auto const row = std::ranges::find(rows, batch->primitive(i), &scene::EvaluatedStaticMeshSection::primitive);
                ASSERT_NE(row, rows.end());
                EXPECT_EQ(row->id, owner);
            }
        }
    };
    ASSERT_NO_FATAL_FAILURE(check(1U));
    auto const initial = compact.world().particle_batch;
    for (auto* play : {&control, &compact, &ray_view}) {
        play->advance(100ms);
    }
    ASSERT_NO_FATAL_FAILURE(check(3U));
    EXPECT_EQ(initial->count, 1U);
    EXPECT_EQ(compact.world().particle_batch->primitive(2), initial->primitive(0));
}

TEST(RuntimePlaySession, CheckpointRejectsMissingLightsAndRestoresParticlePhase) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            light = level.insert({.name = "Light", .components = {.light = scene::LightComponent{}}});
    level.insert({.name = "Embers", .components = {.particle_emitter = scene::ParticleEmitterComponent{}}});
    PlaySession play(level, database);
    auto const  id = assets::new_asset_id();
    EXPECT_THROW(play.set_light_intensity(light, -1), std::runtime_error);
    play.set_light_intensity(light, 33);
    play.advance(120ms);
    auto const bytes = play.save_state(id);
    auto       restored = PlaySession::restore_state(bytes, id, level, database);
    ASSERT_FALSE(play.world().sections.empty());
    ASSERT_EQ(restored->world().sections.size(), play.world().sections.size());
    EXPECT_EQ(restored->world().sections.front().primitive, play.world().sections.front().primitive);
    EXPECT_FLOAT_EQ(restored->world().sections.front().transform._42, play.world().sections.front().transform._42);
    auto changed = level;
    changed.remove<scene::LightComponent>(light);
    EXPECT_THROW((void)PlaySession::restore_state(bytes, id, changed, database), std::invalid_argument);
    EXPECT_EQ(play.save_state(id), bytes);
}

TEST(RuntimePlaySession, PreviewKeepsProjectedEntitiesAndHostCameraIsolated) {
    assets::AssetDatabase catalog;
    scene::SceneDocument  source;
    source.insert({.name = "Lamp", .components = {.light = scene::LightComponent{}}});
    auto const           id = catalog.create("Linked", assets::SceneAsset{std::move(source)});
    scene::SceneDocument root;
    scene::place_scene_instance(root, catalog, id);
    auto const projected = scene::instantiate_scene(root, catalog);
    ASSERT_EQ(projected.size(), 2U);
    ASSERT_TRUE(projected.scene_projection);
    auto const lamp = projected.entities().back();
    ASSERT_TRUE(projected.has<scene::LightComponent>(lamp));
    auto const  intensity = projected.get<scene::LightComponent>(lamp).properties.intensity;
    PlaySession play(projected, catalog);
    ASSERT_EQ(play.level().size(), projected.size());
    EXPECT_EQ(play.world().camera_entity, 0U);
    scene::Camera const camera{.position = {14, 2, -7}, .yaw = .75F};
    play.set_preview_camera(camera);
    play.set_light_intensity(lamp, intensity + 42.F);
    play.advance(20ms);
    EXPECT_EQ(play.completed_fixed_ticks(), 1U);
    EXPECT_EQ(play.world().camera_entity, 0U);
    EXPECT_FLOAT_EQ(play.world().camera.position.x, 14.F);
    EXPECT_FLOAT_EQ(play.world().camera.yaw, .75F);
    ASSERT_EQ(play.world().lights.size(), 1U);
    EXPECT_FLOAT_EQ(play.world().lights.front().properties.intensity, intensity + 42.F);
    EXPECT_FLOAT_EQ(projected.get<scene::LightComponent>(lamp).properties.intensity, intensity);
}

TEST(RuntimePlaySession, MovesFallbackCameraOnFixedTickWithoutRepublishingScene) {
    scene::RenderSettings const settings{.camera_near_m = .25F, .camera_far_m = 120.F};
    PlaySession                 play(scene::SceneDocument{}, assets::AssetDatabase{}, tajs::renderer::render_extraction(settings));
    auto const                  revision = play.scene_revision();
    auto const                  camera_revision = play.camera_revision();
    EXPECT_EQ(play.world().camera_entity, 0U);
    EXPECT_EQ(play.settings(), settings);
    EXPECT_FLOAT_EQ(play.world().camera.near_distance_m, settings.camera_near_m);
    EXPECT_FLOAT_EQ(play.world().camera.far_distance_m, settings.camera_far_m);

    play.controls().set_bindings({.forward = std::uint32_t{'I'}});
    play.input({.type = core::InputType::KeyDown, .key = 'I'});
    play.advance(10ms);
    EXPECT_EQ(play.completed_fixed_ticks(), 0U);
    EXPECT_FLOAT_EQ(play.world().camera.position.z, 0.F);
    EXPECT_EQ(play.camera_revision(), camera_revision);
    play.advance(10ms);
    EXPECT_EQ(play.completed_fixed_ticks(), 1U);
    EXPECT_GT(play.world().camera.position.z, 0.F);
    EXPECT_GT(play.camera_revision(), camera_revision);
    EXPECT_EQ(play.scene_revision(), revision);

    // The same input must never create a gameplay controller in a camera-less
    // session or in Simulate. Simulation still advances and observers can move.
    for (auto mode : {SessionMode::PlayWithoutPlayer, SessionMode::Simulate}) {
        PlaySession passive(scene::SceneDocument{}, assets::AssetDatabase{}, {}, mode);
        EXPECT_FALSE(passive.has_player());
        EXPECT_THROW(passive.enable_collision_walk(), std::logic_error);
        passive.input({.type = core::InputType::KeyDown, .key = 'W'});
        passive.advance(20ms);
        EXPECT_EQ(passive.completed_fixed_ticks(), 1U);
        EXPECT_FLOAT_EQ(passive.world().camera.position.z, 0.F);
        EXPECT_EQ(passive.level().size(), 0U);
        passive.set_observer_camera(scene::Camera{.position = {2, 4, 8}});
        EXPECT_FLOAT_EQ(passive.publish().camera.position.z, 8.F);
        EXPECT_FLOAT_EQ(passive.publish().listener.position.z, 8.F);
        EXPECT_FLOAT_EQ(passive.world().camera.position.z, 0.F);
    }
}
} // namespace
} // namespace tajs::runtime
