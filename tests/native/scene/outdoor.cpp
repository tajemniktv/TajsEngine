#include "tests/support/primary_cases.h"
#include "tests/support/environment.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/platform/png.h"
#include "editor/scene_tools.h"

#include "engine/physics/physics_world.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/navigation.h"
#include "engine/scene/procedural_authoring.h"
#include "engine/scene/render_world.h"
#include "engine/scene/world_cells.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace {
using namespace tajs;
using namespace tajs::scene;
using namespace tajs::assets;
using namespace DirectX;

AssetId surface(AssetDatabase& db, std::string name, XMFLOAT3 color) {
    MaterialAsset material{};
    material.surface.base_color = color;
    material.surface.roughness = .83F;
    return db.create(std::move(name), std::move(material), L"Materials");
}

struct Facets {
    std::shared_ptr<MeshAsset> mesh = std::make_shared<MeshAsset>();
    void triangle(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c) {
        auto const u = XMLoadFloat3(&b) - XMLoadFloat3(&a);
        auto const v = XMLoadFloat3(&c) - XMLoadFloat3(&a);
        XMFLOAT3   normal;
        XMStoreFloat3(&normal, XMVector3Normalize(XMVector3Cross(u, v)));
        for (auto const& p : {a, b, c}) {
            if (mesh->vertices.empty()) {
                mesh->min = mesh->max = p;
            }
            XMStoreFloat3(&mesh->min, XMVectorMin(XMLoadFloat3(&mesh->min), XMLoadFloat3(&p)));
            XMStoreFloat3(&mesh->max, XMVectorMax(XMLoadFloat3(&mesh->max), XMLoadFloat3(&p)));
            mesh->indices.push_back(static_cast<unsigned>(mesh->vertices.size()));
            mesh->vertices.push_back({.position = p, .normal = normal});
        }
    }
    void quad(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c, XMFLOAT3 d) {
        triangle(a, b, c);
        triangle(a, c, d);
    }
    AssetId save(AssetDatabase& db, std::string name, AssetId material, SharedCollision collision) const {
        return db.create(std::move(name),
                         StaticMeshAsset{.primitives = {{.mesh = mesh}},
                                         .slots = {{.name = "Surface", .material = material, .id = "surface", .source_key = {}}},
                                         .collision = collision},
                         L"Meshes");
    }
};

AssetId cave_mesh(AssetDatabase& db, AssetId rock) {
    Facets cave;
    // The approach is a cutout, the back half runs below intact terrain.
    cave.quad({-3, 0, 0}, {-3, 0, 14}, {3, 0, 14}, {3, 0, 0});
    auto const point = [](int ring, int segment) {
        float const a = std::numbers::pi_v<float> * segment / 12.F;
        float const radius = 3.25F + .16F * std::sin(7.F * ring + 11.F * segment);
        return XMFLOAT3{radius * std::cos(a), segment == 0 || segment == 12 ? -.25F : radius * std::sin(a), ring * 2.F};
    };
    for (int i = 0; i < 12; ++i) {
        for (int z = 0; z < 7; ++z) {
            cave.quad(point(z, i), point(z + 1, i), point(z + 1, i + 1), point(z, i + 1));
        }
        auto const lip = [](XMFLOAT3 p) {
            float const roughness = std::sin(12.F * p.x + 3.F * p.y);
            return XMFLOAT3{p.x * (1.65F + .15F * roughness), p.y * (1.48F + .13F * roughness), p.z - .6F + .48F * roughness};
        };
        cave.quad(point(0, i), point(0, i + 1), lip(point(0, i + 1)), lip(point(0, i)));
        cave.triangle({0, 0, 14}, point(7, i + 1), point(7, i));
    }
    return cave.save(db, "Basalt passage", rock, SharedCollision::MeshTriangles);
}

AssetId pine_mesh(AssetDatabase& db) {
    Facets pine;
    for (int tier = 0; tier < 3; ++tier) {
        float const y = .4F + tier * .71F;
        auto const  base = [&](int i) {
            float const a = i * std::numbers::pi_v<float> / 4.F + tier * .3F;
            float const radius = .82F - .16F * tier;
            return XMFLOAT3{radius * std::cos(a), y, radius * std::sin(a)};
        };
        for (int i = 0; i < 8; ++i) {
            pine.triangle(base(i), {0, y + 1.62F, 0}, base(i + 1));
        }
    }
    auto const trunk = [](int i, float y) {
        float const a = i * std::numbers::pi_v<float> / 4.F;
        return XMFLOAT3{.112F * std::cos(a), y, .112F * std::sin(a)};
    };
    Facets bark;
    for (int i = 0; i < 8; ++i) {
        bark.quad(trunk(i, -.85F), trunk(i, 1.F), trunk(i + 1, 1.F), trunk(i + 1, -.85F));
    }
    auto const green = surface(db, "Pine needles", {.033F, .139F, .074F});
    auto const brown = surface(db, "Bark", {.175F, .085F, .035F});
    // Foliage scattering includes the mesh ID in its seed. Match the published Hillside project.
    return db.create_with_id(parse_asset_id("18e79354-43ff-41c4-80ab-fb580705aba9"), "Mountain pine",
                             StaticMeshAsset{.primitives = {{.mesh = pine.mesh}, {.mesh = bark.mesh, .slot = 1}},
                                             .slots = {{.name = "Needles", .material = green, .id = "needles", .source_key = {}},
                                                       {.name = "Bark", .material = brown, .id = "bark", .source_key = {}}},
                                             .collision = SharedCollision::None},
                             L"Meshes");
}

struct Hillside {
    SceneDocument level = create_default_scene({.position = {.25F, 1.64F, -11.F}, .pitch = .045F});
    AssetDatabase db;
    EntityId      west = 0, east = 0, prop = 0;
    Hillside() {
        remove_entity(level, level.entities()[1]); // Daylight comes from the Environment.
        auto const rock = surface(db, "Weathered basalt", {.24F, .22F, .20F});
        auto const trail = surface(db, "Ochre trail", {.42F, .24F, .095F});
        auto const grass = surface(db, "Meadow", {.15F, .28F, .063F});
        west = create_entity(level, db, EntityTemplate::Terrain, {-16, 0, 0});
        auto mesh = *terrain_data(level, db, west);
        mesh.slots.front().material = grass;
        mesh.paint = PaintedMeshSurface{
            .material = rock, .columns = 65, .rows = 65, .slope_enabled = true, .slope_low_degrees = 19, .slope_high_degrees = 43};
        mesh.paint_layers.push_back({.material = trail, .columns = 65, .rows = 65});
        TerrainSource source{.width_m = 32, .depth_m = 32, .heights = {}, .chunk_cells = 16};
        rebuild_terrain_geometry(mesh, source);
        level.patch<TerrainComponent>(west, [&](auto& value) { value.local = std::make_shared<StaticMeshAsset const>(std::move(mesh)); });
        east = add_terrain_region(level, db, west, 1, 0);
        for (auto region : {west, east}) {
            auto next = *terrain_data(level, db, region);
            auto recipe = *next.terrain;
            recipe.cutout_cells.resize(64 * 64);
            for (int row = 0; row < 65; ++row) {
                for (int col = 0; col < 65; ++col) {
                    float const x = .5F * col - (region == west ? 32.F : 0.F), z = .5F * row - 16.F;
                    float const distance = std::abs(x);
                    float const shoulder = std::clamp((distance - 2.F) / 5.F, 0.F, 1.F);
                    float const hill = std::clamp((z + shoulder * 4.F) / 5.F, 0.F, 1.F);
                    float const height = hill * (5.6F + std::sin(x * .6F) * .56F + .46F * std::cos(z * .9F)) +
                                         shoulder * (.65F + .58F * std::sin(z * .56F + x * .68F) + .28F * std::cos(x * .79F - z * .2F));
                    recipe.heights.push_back(height / recipe.height_scale_m);
                    if (row < 64 && col < 64 && std::abs(x + .25F) < 3.F && z >= 0 && z < 5.F) {
                        recipe.cutout_cells[row * 64 + col] = 1;
                    }
                }
            }
            rebuild_terrain_geometry(next, recipe);
            level.patch<TerrainComponent>(region,
                                          [&](auto& value) { value.local = std::make_shared<StaticMeshAsset const>(std::move(next)); });
        }
        edit_terrain_regions(
            level, db,
            {.operation = AssetOperation::SculptTerrain,
             .entity = west,
             .terrain_brush = TerrainBrush{.mode = TerrainBrushMode::Paint, .radius_m = 1.85F, .paint_strength = .45F, .paint_layer = 1},
             .terrain_stroke = {{16, -16}, {15.45F, -9}, {16.5F, -5}, {16, 0}}});
        auto const pine = pine_mesh(db);
        for (float x : {-9.F, 9.F}) {
            std::array<TerrainStrokePoint, 2> points{{{16.F + x, -12.F}, {16.F + x, 12.F}}};
            edit_terrain_foliage(level, db,
                                 {.terrain = west, .mesh = pine, .radius_m = 5.F, .spacing_m = 2.1F, .erase = false, .points = points});
        }
        place_asset(level, db, cave_mesh(db, rock));
        prop = create_entity(level, db, EntityTemplate::Column, {-1.85F, 0, -3.F});
        level.patch<TransformComponent>(prop, [](auto& pose) { XMStoreFloat4x4(&pose.local_basis, XMMatrixScaling(.38F, .6F, .38F)); });
        set_entity_name(level, prop, "Trail marker");
        set_material_slot(level, prop, "surface", trail);
        set_terrain_anchor(level, db, prop, west);
        auto const light = create_entity(level, db, EntityTemplate::PointLight, {0, 2.1F, 8});
        level.patch<LightComponent>(light, [](auto& l) {
            l.properties.intensity = 8;
            l.properties.color = {1, .61F, .23F};
        });
        set_scene_environment(level, db, {.strength = .35F, .texture = create_sky_asset(db, "Mountain daylight")});
        level.navigation = NavigationSettings{.bounds = {{-5, -1, -14}, {5, 9, 15}}};
        static_cast<void>(ensure_navigation(level, db));
    }
};

TEST(SceneOutdoor, NewRegionGridLeavesReusableSourceAndOtherPlacementsUntouched) {
    auto          level = create_default_scene();
    AssetDatabase db;
    auto const    original = create_entity(level, db, EntityTemplate::Terrain, {});
    auto const    reusable = save_terrain_asset(level, db, original, "Reusable", {});
    auto const    first = place_asset(level, db, reusable, {100, 0, 0});
    auto const    second = place_asset(level, db, reusable, {300, 0, 0});
    auto const    shared = terrain_data(level, db, second);
    auto const    revision = db.find(reusable)->revision;
    auto const    neighbor = add_terrain_region(level, db, first, 1, 0);
    EXPECT_FALSE(level.get<TerrainComponent>(first).surface.mesh);
    EXPECT_EQ(level.get<TerrainComponent>(second).surface.mesh, reusable);
    EXPECT_FALSE(terrain_data(level, db, first)->terrain->halo[1].empty());
    EXPECT_FALSE(terrain_data(level, db, neighbor)->terrain->halo[0].empty());
    EXPECT_TRUE(terrain_data(level, db, second)->terrain->halo[1].empty());
    EXPECT_EQ(terrain_data(level, db, second), shared);
    EXPECT_EQ(db.find(reusable)->revision, revision);
}

TEST(SceneOutdoor, PlacementStrokeKeepsSharedTerrainAssetAndOtherPlacement) {
    auto          level = create_default_scene();
    AssetDatabase db;
    auto const    template_id = create_entity(level, db, EntityTemplate::Terrain, {});
    auto const    reusable = save_terrain_asset(level, db, template_id, "Reusable", {});
    auto const    first = place_asset(level, db, reusable, {100, 0, 0});
    auto const    second = place_asset(level, db, reusable, {300, 0, 0});
    auto const    shared = terrain_data(level, db, first);
    auto const    original = terrain_data(level, db, template_id);
    auto const    revision = db.find(reusable)->revision;
    ASSERT_TRUE(edit_terrain_regions(level, db,
                                     {.operation = AssetOperation::SculptTerrain,
                                      .asset = reusable,
                                      .entity = first,
                                      .terrain_brush = TerrainBrush{.mode = TerrainBrushMode::Raise},
                                      .terrain_stroke = {{0, 0}},
                                      .terrain_stroke_local = true})
                    .level_changed);
    EXPECT_FALSE(level.get<TerrainComponent>(first).surface.mesh);
    EXPECT_NE(terrain_data(level, db, first)->terrain->heights, shared->terrain->heights);
    EXPECT_EQ(terrain_data(level, db, second), shared);
    EXPECT_EQ(terrain_data(level, db, template_id), original);
    EXPECT_EQ(db.find(reusable)->revision, revision);
}

TEST(SceneOutdoor, RegionEdgesAnchorsAndResidency) {
    auto          level = create_default_scene();
    AssetDatabase db;
    auto const    first = create_entity(level, db, EntityTemplate::Terrain, {0, 2, 0});
    auto const    second = add_terrain_region(level, db, first, 1, 0);
    auto const    distant = add_terrain_region(level, db, first, -4, 2);
    EXPECT_THROW(move_terrain_region(level, db, second, -1, 0), std::invalid_argument);
    auto const prop = create_entity(level, db, EntityTemplate::Box, {31, 3, 0});
    auto const decoy = create_entity(level, db, EntityTemplate::Box, {-7, 9, 0});
    set_terrain_anchor(level, db, prop, first);
    auto const overlay = surface(db, "Mud", {.2F, .15F, .09F});
    edit_terrain_regions(level, db, {.operation = AssetOperation::SetTerrainPaintMaterial, .reference = overlay, .entity = first});
    auto const untouched = terrain_data(level, db, distant);
    auto const authored = db;
    auto const before_stroke = level;
    auto const stroke = [&](TerrainBrushMode mode) {
        return edit_terrain_regions(level, db,
                                    {.operation = AssetOperation::SculptTerrain,
                                     .entity = first,
                                     .terrain_brush = TerrainBrush{.mode = mode, .radius_m = 2, .strength_m = .1F},
                                     .terrain_stroke = {{30, 0}, {34, 0}}})
            .changed;
    };
    EXPECT_TRUE(stroke(TerrainBrushMode::Raise));
    EXPECT_TRUE(stroke(TerrainBrushMode::Paint));
    EXPECT_EQ(terrain_data(level, db, distant), untouched);
    auto const& left = *terrain_data(level, db, first);
    auto const& right = *terrain_data(level, db, second);
    for (unsigned row = 0; row < 65; ++row) {
        auto const  a = row * 65 + 64, b = row * 65;
        auto const& va = left.primitives[0].mesh->vertices[a];
        auto const& vb = right.primitives[0].mesh->vertices[b];
        EXPECT_FLOAT_EQ(va.position.y, vb.position.y);
        EXPECT_FLOAT_EQ(va.normal.x, vb.normal.x);
        EXPECT_FLOAT_EQ(va.normal.z, vb.normal.z);
        EXPECT_FLOAT_EQ(va.uv.x, vb.uv.x);
        EXPECT_EQ(left.paint->weights.at(a), right.paint->weights.at(b));
    }
    EXPECT_GT(left.paint->weights.at(32 * 65 + 64), 0);
    auto const check = [&](SceneDocument const& doc, AssetDatabase const& catalog) {
        auto copy = doc;
        evaluate_terrain_anchors(copy, catalog);
        EntityTransforms transforms(copy);
        EXPECT_FLOAT_EQ(transforms.position(*transforms.index(decoy)).y, 9.F);
        return transforms.position(*transforms.index(prop)).y;
    };
    auto const height = *terrain_surface_height(*left.terrain, 31, 0);
    EXPECT_GT(height, 0);
    EXPECT_FLOAT_EQ(check(level, db), 3 + height);
    ProjectAuthoringSession session;
    session.reset({}, std::make_shared<AssetDatabase>(authored));
    auto const scene = session.add_scene(before_stroke, "Valley");
    db.create_with_id(scene, "Valley", SceneAsset{before_stroke}, L"Scenes");
    session.commit({.scene = scene, .document = level, .database = std::make_shared<AssetDatabase>(db)});
    session.restore(HistoryDirection::Undo);
    EXPECT_FLOAT_EQ(check(*session.find_scene(scene)->document, *session.database()), 3.F);
    session.restore(HistoryDirection::Redo);
    EXPECT_FLOAT_EQ(check(*session.find_scene(scene)->document, *session.database()), 3 + height);
    auto const parent = level.get<ParentComponent>(first).entity;
    level.patch<TransformComponent>(parent, [](auto& pose) { pose.position.y += 4; });
    EXPECT_FLOAT_EQ(check(level, db), 7 + height);
    auto detached = level;
    set_terrain_anchor(detached, db, prop, 0);
    EXPECT_FLOAT_EQ(check(detached, authored), 7 + height);
    auto       world = extract_render_world(level, db);
    auto const index = index_world_cells(level, db);
    ASSERT_EQ(index.cells.size(), 3U);
    auto const budget = index.cells.front().bytes;
    EXPECT_EQ(index.cells.front().terrain_bytes, 402504U);
    EXPECT_GT(budget, index.cells.front().terrain_bytes);
    for (float x : {0.F, 64.F, 0.F}) {
        EXPECT_TRUE(stream_render_cells(world, {x, 10, 0}, budget));
        EXPECT_LE(world.resident_terrain_bytes, budget);
        EXPECT_EQ(std::ranges::count(world.sections, prop, &EvaluatedStaticMeshSection::id), x == 0.F ? 1 : 0);
        Camera camera{.position = {x, 14, -8}, .pitch = -.78539816F};
        EXPECT_EQ(editor::pick_object(world, camera, 50, 50, 101, 101), x == 0.F ? first : second);
        camera.position.x = 64 - x;
        EXPECT_EQ(editor::pick_object(world, camera, 50, 50, 101, 101), 0U);
    }
    EXPECT_TRUE(stroke(TerrainBrushMode::Cut));
    EXPECT_FLOAT_EQ(check(level, db), 7.F);
    move_terrain_region(level, db, second, 2, 0);
    EXPECT_FALSE(level.get<TerrainComponent>(second).surface.mesh);
    EXPECT_EQ(level.get<TerrainComponent>(second).surface.terrain_region->x, 3);
    auto const& moved = *terrain_data(level, db, second);
    EXPECT_FALSE(moved.terrain->cutout_cells.empty());
    EXPECT_FALSE(moved.paint->weights.empty());
    remove_entity(level, first);
    EXPECT_FALSE(level.get<StaticMeshComponent>(prop).anchor_height_m);
    EXPECT_FLOAT_EQ(check(level, db), 7.F);
}

TEST(SceneOutdoor, SignedRegionImportAndSharedCorner) {
    test::TestDirectory directory;
    auto                level = create_default_scene();
    AssetDatabase       db;
    auto const          root = create_entity(level, db, EntityTemplate::Terrain, {});
    auto const          across = add_terrain_region(level, db, root, -1, -1);
    auto const          north = add_terrain_region(level, db, root, 0, -1);
    auto const          west = add_terrain_region(level, db, root, -1, 0);
    auto const          isolated = add_terrain_region(level, db, root, 8, 2);
    auto const          mesh = [&](EntityId entity) -> StaticMeshAsset const& { return *terrain_data(level, db, entity); };
    auto const          paint = surface(db, "Mud", {.1F, .09F, .08F});
    edit_terrain_regions(level, db, {.operation = AssetOperation::SetTerrainPaintMaterial, .reference = paint, .entity = root});
    auto const stroke = [&](TerrainBrushMode mode, float x, float z) {
        return edit_terrain_regions(level, db,
                                    {.operation = AssetOperation::SculptTerrain,
                                     .entity = root,
                                     .terrain_brush = TerrainBrush{.mode = mode, .x_m = x, .z_m = z, .radius_m = 3.F},
                                     .terrain_stroke = {{x, z}}})
            .changed;
    };
    ASSERT_TRUE(stroke(TerrainBrushMode::Paint, 0, 0));
    ASSERT_TRUE(stroke(TerrainBrushMode::Cut, 3, 3));
    ASSERT_TRUE(stroke(TerrainBrushMode::Lower, -32, -32));
    auto const original = mesh(root);
    ASSERT_LT(original.terrain->heights.front(), 0.F);
    auto const path = directory.path() / "signed.exr";
    export_terrain_heightmap(mesh(root), path);
    ASSERT_TRUE(stroke(TerrainBrushMode::Raise, -32, -32));
    auto const unrelated = terrain_data(level, db, isolated);
    auto const utf8 = path.u8string();
    ASSERT_TRUE(edit_terrain_regions(
                    level, db,
                    {.operation = AssetOperation::ImportTerrainHeightmap, .value = std::string(utf8.begin(), utf8.end()), .entity = root})
                    .changed);
    EXPECT_EQ(mesh(root).terrain->heights, original.terrain->heights);
    EXPECT_EQ(mesh(root).terrain->cutout_cells, original.terrain->cutout_cells);
    EXPECT_EQ(mesh(root).paint->weights, original.paint->weights);
    auto const corner = original.terrain->heights.front();
    EXPECT_EQ(mesh(across).terrain->heights.back(), corner);
    EXPECT_EQ(mesh(north).terrain->heights[64 * 65], corner);
    EXPECT_EQ(mesh(west).terrain->heights[64], corner);
    EXPECT_EQ(terrain_data(level, db, isolated), unrelated);
    ASSERT_FALSE(mesh(root).terrain->halo[0].empty());
    unlink_terrain_region(level, db, west);
    remove_entity(level, west);
    EXPECT_TRUE(mesh(root).terrain->halo[0].empty());
}

TEST(SceneOutdoor, PublishedCaveWalkAndReturn) {
    test::TestDirectory directory;
    auto const          file = std::filesystem::absolute(directory.path()) / "Hillside" / "Hillside.tproject";
    create_native_project(file, "Hillside");
    Hillside sample;
    {
        ProjectAuthoringSession session;
        session.reset(std::make_unique<NativeProject>(file));
        auto const startup = session.project()->descriptor().startup_scene;
        auto       catalog = std::make_shared<AssetDatabase>(*session.database());
        for (auto const& record : sample.db.records()) {
            catalog->create_with_id(record.id, record.name, *record.payload_data(), record.folder);
        }
        session.commit({.scene = startup, .document = sample.level, .database = std::move(catalog)});
        session.save_all();
    }
    auto       reopened = open_scene(file);
    auto&      level = reopened.document;
    auto const west = terrain_data(level, reopened.assets, sample.west);
    auto const east = terrain_data(level, reopened.assets, sample.east);
    ASSERT_EQ(east->terrain->halo[0].size(), 65U);
    ASSERT_EQ(west->terrain->halo[1].size(), 65U);
    for (std::size_t row = 0; row < 65; ++row) {
        EXPECT_EQ(east->terrain->halo[0][row], west->terrain->heights[row * 65 + 63]);
        EXPECT_EQ(west->terrain->halo[1][row], east->terrain->heights[row * 65 + 1]);
    }
    EXPECT_EQ(level.foliage, sample.level.foliage);
    EXPECT_GT(level.foliage.size(), 40U);
    ASSERT_TRUE(level.navigation && level.navigation->bake);
    auto const key = level.navigation->bake->source_key;
    ASSERT_TRUE(current_navigation(level, reopened.assets));
    auto nav = ensure_navigation(level, reopened.assets);
    EXPECT_EQ(level.navigation->bake->source_key, key);
    XMFLOAT3 const start{.25F, 0, -11}, goal{.25F, 0, 9};
    EXPECT_FALSE(nav.path(start, goal).empty());
    EXPECT_FALSE(nav.path(goal, start).empty());
    auto world = extract_render_world(level, reopened.assets);
    EXPECT_EQ(std::ranges::count(world.lights, CelestialBody::Sun, &EvaluatedLight::celestial), 1);
    EXPECT_FALSE(std::ranges::any_of(
        world.lights, [](auto const& light) { return light.celestial == CelestialBody::None && light.kind == LightKind::Directional; }));
    for (auto const& pine : level.foliage) {
        auto const sections = std::ranges::count_if(world.sections, [&](auto const& section) {
            return section.foliage_owner == pine.terrain && section.id == pine.id && section.casts_shadows;
        });
        EXPECT_EQ(sections, 2) << "Missing needles or trunk for " << pine.id;
    }
    EXPECT_EQ(level.get<ParentComponent>(sample.prop).entity, sample.west);
    physics::PhysicsWorld simulation(level, reopened.assets, start);
    auto const            character = simulation.create_character({.25F, .02F, -11});
    for (float speed : {3.F, -3.F}) {
        simulation.set_character_velocity(character, {0, 0, speed});
        for (int i = 0; i < 400; ++i) {
            simulation.update_streaming(simulation.character_position(character));
            simulation.step(1.F / 60.F);
        }
        auto const feet = simulation.character_position(character);
        EXPECT_TRUE(simulation.character_grounded(character));
        EXPECT_NEAR(feet.y, 0.F, .1F);
        EXPECT_NEAR(feet.z, speed > 0 ? 9.F : -11.F, .3F);
    }

    auto excluded = level;
    excluded.navigation->exclusions.push_back({{-.5F, -1.F, -12.F}, {.75F, 2.F, -10.F}});
    EXPECT_FALSE(current_navigation(excluded, reopened.assets));
    auto const preview = bake_navigation(excluded, reopened.assets, *excluded.navigation);
    EXPECT_LT(preview.sample_count(), nav.sample_count());
    EXPECT_TRUE(preview.path(start, goal).empty());
    EXPECT_EQ(excluded.navigation->bake->source_key, key);

    auto reshaped = level;
    ASSERT_TRUE(edit_terrain_regions(reshaped, reopened.assets,
                                     {.operation = AssetOperation::SculptTerrain,
                                      .entity = sample.west,
                                      .terrain_brush = TerrainBrush{.mode = TerrainBrushMode::Raise},
                                      .terrain_stroke = {{15.F, -7.F}},
                                      .terrain_stroke_local = true})
                    .changed);
    EXPECT_FALSE(current_navigation(reshaped, reopened.assets));
    std::stop_source canceled;
    canceled.request_stop();
    EXPECT_THROW(static_cast<void>(ensure_navigation(reshaped, reopened.assets, canceled.get_token())), std::runtime_error);
    EXPECT_EQ(reshaped.navigation->bake->source_key, key);
    auto collision_edit = level;
    collision_edit.set<ColliderComponent>(sample.prop, {.kind = ColliderComponent::Kind::Box, .dimensions_m = {1.F, 2.F, 1.F}, .mesh = {}});
    EXPECT_FALSE(current_navigation(collision_edit, reopened.assets));
    reshaped.set<ColliderComponent>(sample.prop, {.kind = ColliderComponent::Kind::Box, .dimensions_m = {1.F, 2.F, 1.F}, .mesh = {}});
    static_cast<void>(ensure_navigation(reshaped, reopened.assets));
    EXPECT_NE(reshaped.navigation->bake->source_key, key);
    ASSERT_TRUE(current_navigation(reshaped, reopened.assets));
}
TEST(RendererOutdoorHardware, FoliageAndStreamedRegions) {
    test::TestDirectory evidence;
    Hillside            sample;
    auto                world = extract_render_world(sample.level, sample.db);
    graphics::Device    device(test::validation());
    auto                resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer  viewer(device, test::shader_assets(), resources);
    viewer.resize(640, 360);
    auto const cold = test::publish(viewer, world, true);
    ASSERT_GT(cold.mesh_uploads, 0U);
    EXPECT_EQ(cold.mesh_uploads, cold.meshes_in_use);
    auto const draw = [&](test::PrimaryCase const& provider) {
        renderer::FrameOptions frame{.output = renderer::Output::Lighting, .ambient_occlusion = false};
        provider.apply(frame);
        viewer.draw(world.camera, frame);
        EXPECT_TRUE(provider.matches(viewer.frame_plan()));
        auto const ids = viewer.capture_surface_ids();
        auto const colors = viewer.capture_linear();
        EXPECT_TRUE(std::ranges::all_of(colors.pixels, [](float v) { return std::isfinite(v); }));
        return ids.pixels;
    };
    std::unordered_set<EntityId> plants;
    for (auto const& instance : sample.level.foliage) {
        plants.insert(instance.id);
    }
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        auto const pixels = draw(provider);
        EXPECT_TRUE(std::ranges::contains(pixels, sample.west));
        EXPECT_TRUE(std::ranges::contains(pixels, sample.east));
        EXPECT_TRUE(std::ranges::any_of(pixels, [&](auto id) { return plants.contains(id); }));
        if (provider.primary_visibility == scene::PrimaryVisibility::Raster) {
            platform::write_png(evidence.path() / "approach.png", 640, 360, viewer.capture());
        }
    }
    auto const cells = index_world_cells(sample.level, sample.db);
    auto const budget = std::ranges::max(cells.cells, {}, &WorldCell::bytes).bytes;
    auto const both = world.resident_cell_bytes;
    EXPECT_GT(both, budget);
    auto const all_meshes = test::publish(viewer, world, true).meshes_in_use;
    // Keep the camera inside the clear trail so foliage cannot obscure the ground probe.
    for (auto x : {-1.25F, 1.25F, -1.25F}) {
        SCOPED_TRACE(x);
        world.camera.position.x = x;
        ASSERT_TRUE(stream_render_cells(world, world.camera.position, budget));
        EXPECT_LE(world.resident_cell_bytes, budget);
        EXPECT_GT(world.resident_cell_bytes, world.resident_terrain_bytes);
        EXPECT_EQ(world.resident_cell_count, 1U);
        // An indexed ray atlas can still own the previous terrain streams.
        // Count distinct missing sources before publication, including on return.
        std::unordered_set<MeshAsset const*> missing;
        for (auto const& section : world.sections) {
            if (!resources->find_mesh(*section.mesh))
                missing.insert(section.mesh.get());
        }
        auto const uploads = test::publish(viewer, world, true);
        EXPECT_LT(uploads.meshes_in_use, all_meshes);
        EXPECT_EQ(uploads.mesh_uploads, missing.size());
        EXPECT_LT(uploads.mesh_uploads, uploads.meshes_in_use);
        auto const absent = x < 0 ? sample.east : sample.west;
        for (auto const& instance : sample.level.foliage) {
            if (instance.terrain == absent) {
                EXPECT_FALSE(std::ranges::contains(world.sections, instance.id, &EvaluatedStaticMeshSection::id));
            }
        }
        auto const pixels = draw(test::software_primary);
        EXPECT_FALSE(std::ranges::contains(pixels, absent));
        EXPECT_TRUE(std::ranges::contains(pixels, x < 0 ? sample.west : sample.east));
    }
    device.wait_idle();
}
} // namespace
