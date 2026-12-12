#include "tests/support/environment.h"
#include "engine/platform/heightmap_image.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/hdr_image.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/procedural_authoring.h"
#include "engine/scene/render_world.h"
#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace assets;
using namespace scene;

using tajs::test::require;

std::vector<std::uint8_t> pfm_samples() {
    std::string const         header = "Pf\n2 2\n-1\n";
    std::vector<std::uint8_t> result(header.begin(), header.end());
    // PFM is bottom-up; these samples encode top row [-.25, .5], bottom [0, 1].
    for (float value : {0.0F, 1.0F, -.25F, .5F}) {
        auto const bits = std::bit_cast<std::uint32_t>(value);
        for (unsigned byte = 0U; byte < 4U; ++byte) {
            result.push_back(static_cast<std::uint8_t>(bits >> (8U * byte)));
        }
    }
    return result;
}

void heightmap_precision() {
    // Independently encoded 2x2, 16-bit grayscale PNG: top [0, 1], bottom [32768, 65535].
    constexpr std::array<std::uint8_t, 75U> png{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44,
                                                0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x10, 0x00, 0x00, 0x00, 0x00, 0x07,
                                                0x4D, 0x8E, 0xBB, 0x00, 0x00, 0x00, 0x12, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60,
                                                0x60, 0x60, 0x60, 0x64, 0x68, 0x60, 0xF8, 0xFF, 0x1F, 0x00, 0x05, 0x0D, 0x02, 0x80, 0x01,
                                                0x70, 0xCA, 0x8C, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
    auto const                              image = platform::decode_heightmap_image(png);
    require(image.width == 2U && image.height == 2U && image.pixels[0] == 0.0F && image.pixels[12] == 1.0F &&
                std::abs(image.pixels[4] - 1.0F / 65535.0F) < 1e-10F && std::abs(image.pixels[8] - 32768.0F / 65535.0F) < 1e-7F,
            "PNG heightmap import must preserve 16-bit samples and top-to-bottom orientation without quantizing through RGBA8.");
    auto const pfm = platform::decode_heightmap_image(pfm_samples());
    require(pfm.width == 2U && pfm.height == 2U && pfm.pixels[0] == -.25F && pfm.pixels[4] == .5F && pfm.pixels[8] == 0.0F &&
                pfm.pixels[12] == 1.0F,
            "Float heightmap import must preserve signed elevations and PFM row orientation.");

    tajs::test::TestDirectory temp;
    AssetDatabase             database;
    auto const                asset = create_terrain_asset(database, "EXR height fixture");
    auto const                flat_path = temp.path() / L"Flat.exr";
    export_terrain_heightmap(database, asset, flat_path);
    auto const flat = platform::read_heightmap_image(flat_path);
    auto const flat_terrain = terrain_from_heightmap(*database.find(asset)->get<StaticMeshAsset>()->terrain, flat);
    require(std::ranges::all_of(flat_terrain.heights, [](float sample) { return sample == 0.F; }),
            "An implicit flat heightfield must export as complete zero-valued samples.");
    auto mesh = *database.find(asset)->get<StaticMeshAsset>();
    auto source = resize_terrain(*mesh.terrain, 15, 27);
    source.heights.resize(source.columns * source.rows);
    for (std::size_t sample = 0; sample < source.heights.size(); ++sample) {
        source.heights[sample] = (static_cast<float>(sample) - 200.F) / 63.F;
    }
    rebuild_terrain_geometry(mesh, source);
    database.replace(asset, std::move(mesh));
    auto const path = temp.path() / L"Signed-height.exr";
    export_terrain_heightmap(database, asset, path);
    auto blank = source;
    blank.heights.clear();
    require(terrain_from_heightmap(blank, platform::read_heightmap_image(path)) == source,
            "EXR export and import on matching grids must retain signed float32 samples, including values above one.");
}

bool same_vertices(MeshAsset const& a, MeshAsset const& b) {
    return a.indices == b.indices && std::ranges::equal(std::as_bytes(std::span(a.vertices)), std::as_bytes(std::span(b.vertices)));
}

void composition_sky() {
    AssetDatabase                 database;
    ProceduralSkyParameters const recipe{.width = 32U, .height = 16U};
    auto const                    sky =
        database.create("Composition sky", EnvironmentTextureAsset{.encoded = *procedural_sky_environment(recipe), .sky = recipe});
    EntityWorld graph;
    auto const  root = create_entity(graph, database, EntityTemplate::Group, {});
    auto const  environment = create_entity(graph, database, EntityTemplate::Environment, {});
    reparent(graph, environment, root);
    assign_entity_environment_texture(graph, database, environment, sky);
    apply_property_edit(graph, {environment, "environment.yaw", "37"});
    auto const sun_parent = create_entity(graph, database, EntityTemplate::Group, {});
    reparent(graph, sun_parent, root);
    auto const sun = create_entity(graph, database, EntityTemplate::DirectionalLight, {});
    reparent(graph, sun, sun_parent);
    apply_property_edit(graph, {sun, "light.intensity", "9"});
    apply_property_edit(graph, {sun_parent, "transform.rotation.x", "23"});
    auto const alternate = create_entity(graph, database, EntityTemplate::DirectionalLight, {});
    reparent(graph, alternate, root);
    apply_property_edit(graph, {alternate, "light.intensity", "5"});
    auto const    source = database.create("Daylight fixture", SceneAsset{.graph = scene::SceneDocument{graph}});
    SceneDocument placed;
    auto const    placement = place_scene_instance(placed, database, source);

    auto const verify = [&](EntityId selected_sun, std::size_t light_count, float intensity, bool lit) {
        replace_scene_graph(database, source, graph);
        auto const projection = resolve_scene_instances(placed, database);
        auto const select = [&](EntityId id) {
            auto const path = std::vector{SceneEntityKey{source, id}};
            auto const found = std::ranges::find_if(
                projection.origins, [&](auto const& origin) { return origin.instance == placement && origin.path == path; });
            return found == projection.origins.end() ? EntityId{0} : found->entity;
        };
        placed.active_environment = select(environment);
        placed.active_sun = select(selected_sun);
        auto const    world = extract_render_world(placed, database);
        auto const    preview = extract_render_world(graph, database);
        SceneDocument level;
        static_cast<EntityWorld&>(level) = graph;
        level.active_environment = environment;
        level.active_sun = selected_sun;
        auto const reference = extract_render_world(level, database);
        require(world.environment.encoded && preview.environment.encoded && reference.environment.encoded &&
                    *world.environment.encoded == *reference.environment.encoded &&
                    *preview.environment.encoded == *reference.environment.encoded,
                "Linked Composition and source-preview skies must agree with the same authored sun in a Level.");
        require(world.lights.size() == light_count && preview.lights.size() == light_count && reference.lights.size() == light_count,
                "Selecting an atmosphere source must not duplicate or remove direct lights.");
        float total = 0.0F;
        for (auto const& light : world.lights) {
            require(light.kind == LightKind::Directional, "The Composition fixture must publish its directional lights unchanged.");
            total += light.properties.intensity;
        }
        require(total == intensity, "Atmospheric source selection must preserve the direct-light intensity exactly once.");
        for (std::size_t i = 0; i < reference.lights.size(); ++i) {
            require(reference.lights[i].entity == preview.lights[i].entity &&
                        reference.lights[i].properties.intensity == preview.lights[i].properties.intensity,
                    "A Level atmosphere selection must preserve the identity, order, and intensity of its lights.");
        }
        auto const image = platform::decode_radiance_hdr(*world.environment.encoded);
        bool       any_light = false;
        for (std::size_t index = 0; index < image.pixels.size(); ++index) {
            if (index % 4U != 3U) {
                require(std::isfinite(image.pixels[index]) && image.pixels[index] >= 0.0F,
                        "Composition atmosphere radiance must remain finite and nonnegative.");
                any_light |= image.pixels[index] > 0.0F;
            }
        }
        require(any_light == lit, "The atmosphere must follow its visible selected source, including an explicitly disabled sun.");
    };

    verify(sun, 2U, 14.0F, true);
    {
        SceneDocument level;
        static_cast<EntityWorld&>(level) = graph;
        level.active_environment = environment;
        level.active_sun = sun;
        auto const first = extract_render_world(level, database);
        level.active_sun = alternate;
        auto const second = extract_render_world(level, database);
        require(first.environment.encoded && second.environment.encoded && *first.environment.encoded != *second.environment.encoded,
                "A different visible atmosphere sun must regenerate the Level's procedural sky.");
        require(first.lights.size() == 2U && second.lights.size() == 2U && first.lights[0].entity == second.lights[0].entity &&
                    first.lights[1].entity == second.lights[1].entity && second.lights[0].properties.intensity == 9.0F &&
                    second.lights[1].properties.intensity == 5.0F,
                "Switching the atmosphere sun must preserve both authored lights in stable order.");
    }
    auto const saved_sun = graph.get<LightComponent>(sun);
    graph.remove<LightComponent>(sun);
    graph.set(sun, saved_sun);
    verify(sun, 2U, 14.0F, true);
    apply_property_edit(graph, {sun_parent, "visibility.visible", "false"});
    verify(alternate, 1U, 5.0F, true);
    apply_property_edit(graph, {alternate, "visibility.visible", "false"});
    verify(0U, 0U, 0.0F, false);
    apply_property_edit(graph, {sun_parent, "visibility.visible", "true"});
    apply_property_edit(graph, {alternate, "visibility.visible", "true"});
    apply_property_edit(graph, {sun, "light.intensity", "0"});
    verify(sun, 2U, 5.0F, false);
    apply_property_edit(graph, {sun, "visibility.visible", "false"});
    verify(alternate, 1U, 5.0F, true);
}

void sky_recipe_compatibility(std::filesystem::path const& root) {
    auto const directory = std::filesystem::absolute(root) / ("sky-codec-" + asset_id_string(new_asset_id()));
    std::filesystem::create_directories(directory);
    AssetDatabase           database;
    ProceduralSkyParameters recipe{.width = 16U,
                                   .height = 8U,
                                   .ozone_density = 1.7F,
                                   .multiple_scattering = false,
                                   .cloud_coverage = 0.0F,
                                   .cloud_height_m = 2'200.0F,
                                   .cloud_drift_mps = 8.0F,
                                   .star_strength = 1.0F,
                                   .night_exposure_ev = 0.0F};
    auto const              id =
        database.create("Atmosphere recipe", EnvironmentTextureAsset{.encoded = *procedural_sky_environment(recipe), .sky = recipe});
    auto const encoded = encode_native_asset(*database.find(id), directory);
    auto const restored = decode_native_asset(encoded, directory);
    require(restored.get<EnvironmentTextureAsset>()->sky == recipe,
            "Version-two skies must retain their atmosphere and historical cloud and night defaults.");
    auto  legacy = nlohmann::json::parse(encoded);
    auto& legacy_recipe = legacy["payload"]["sky"];
    require(legacy_recipe["version"] == 2U && !legacy_recipe.contains("cloud_coverage") && !legacy_recipe.contains("star_strength"),
            "Historical cloud and night defaults must fit the version-two encoding.");
    legacy_recipe["version"] = 1U;
    legacy_recipe.erase("ozone_density");
    legacy_recipe.erase("multiple_scattering");
    auto const  old = decode_native_asset(legacy.dump(), directory);
    auto const& old_sky = *old.get<EnvironmentTextureAsset>();
    recipe.ozone_density = 0.F;
    recipe.multiple_scattering = false;
    require(old_sky.sky == recipe && old_sky.encoded == *procedural_sky_environment(recipe),
            "Version-one skies must retain their historical defaults for newer atmosphere, cloud and night fields.");
    auto const rejects = [](auto&& operation) {
        try {
            operation();
        } catch (std::exception const&) {
            return true;
        }
        return false;
    };
    auto malformed = nlohmann::json::parse(encoded);
    malformed["payload"]["sky"]["multiple_scattering"] = 1U;
    require(rejects([&] { static_cast<void>(decode_native_asset(malformed.dump(), directory)); }),
            "A malformed numeric sky toggle must not be accepted as a native boolean.");
    malformed = nlohmann::json::parse(encoded);
    malformed["payload"]["sky"]["ozone_density"] = -1.F;
    require(rejects([&] { static_cast<void>(decode_native_asset(malformed.dump(), directory)); }),
            "Native sky load must validate ozone density before generating a product.");
    auto const original = database.find(id)->get<EnvironmentTextureAsset>()->sky;
    require(
        rejects([&] {
            static_cast<void>(apply_asset_edit(
                database, {.operation = AssetOperation::SetSkyParameter, .asset = id, .property = "multiple_scattering", .value = "yes"}));
        }) &&
            database.find(id)->get<EnvironmentTextureAsset>()->sky == original,
        "A rejected sky toggle edit must preserve the previous immutable recipe.");
    static_cast<void>(apply_asset_edit(
        database, {.operation = AssetOperation::SetSkyParameter, .asset = id, .property = "ozone_density", .value = "2.5"}));
    static_cast<void>(apply_asset_edit(
        database, {.operation = AssetOperation::SetSkyParameter, .asset = id, .property = "multiple_scattering", .value = "true"}));
    auto const edited = database.find(id)->get<EnvironmentTextureAsset>()->sky;
    require(edited && edited->ozone_density == 2.5F && edited->multiple_scattering,
            "The same sky authoring operations used by the editor must update both new native parameters.");
    auto const old_hdr = database.find(id)->get<EnvironmentTextureAsset>()->encoded;
    auto const star_edit = apply_asset_edit(
        database, {.operation = AssetOperation::SetSkyParameter, .asset = id, .property = "star_strength", .value = "2.25"});
    auto const& star_asset = *database.find(id)->get<EnvironmentTextureAsset>();
    auto const  star_recipe = nlohmann::json::parse(encode_native_asset(*database.find(id), directory))["payload"]["sky"];
    require(star_edit.changed && star_edit.affects_world && star_asset.sky->star_strength == 2.25F && star_asset.encoded == old_hdr &&
                star_recipe["version"] == 3U && star_recipe["star_strength"] == 2.25F,
            "A star-only edit needs the version-three recipe and a live world refresh while preserving the original HDR.");
    for (auto const& [property, value] : std::array{std::pair{"cloud_coverage", "0.47"}, std::pair{"cloud_height_m", "2.5 km"},
                                                    std::pair{"cloud_drift_mps", "-5"}, std::pair{"night_exposure_ev", "1.5"}}) {
        static_cast<void>(
            apply_asset_edit(database, {.operation = AssetOperation::SetSkyParameter, .asset = id, .property = property, .value = value}));
    }
    auto const& authored = *database.find(id)->get<EnvironmentTextureAsset>();
    auto const  reopened = decode_native_asset(encode_native_asset(*database.find(id), directory), directory);
    auto const& saved = *reopened.get<EnvironmentTextureAsset>();
    require(saved.sky == authored.sky && saved.encoded == authored.encoded && saved.sky->cloud_coverage == .47F &&
                saved.sky->cloud_height_m == 2'500.F && saved.sky->cloud_drift_mps == -5.F && saved.sky->star_strength == 2.25F &&
                saved.sky->night_exposure_ev == 1.5F,
            "The native sky recipe must reopen with the authored clouds, stars and identical HDR.");
}

void history_and_reopen(std::filesystem::path const& root) {
    auto const    directory = std::filesystem::absolute(root) / asset_id_string(new_asset_id());
    auto const    path = directory / "Procedural.tproject";
    AssetDatabase startup_catalog;
    auto const    startup = startup_catalog.create("Main", SceneAsset{create_default_scene({.position = {8, 13, -20}, .pitch = -.38F})});
    create_native_project(path, "Terrain and sky authoring", startup_catalog, startup);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(path));
    auto const level = session.open_scene(session.project()->startup_scene());
    auto       document = *session.find_scene(level)->document;
    auto       catalog = std::make_shared<AssetDatabase>(*session.database());
    auto const initial_entities = document.size();
    auto const initial_assets = catalog->records().size();
    auto const terrain_id = create_terrain_asset(*catalog, "Shared terrain");
    auto const entity = place_asset(document, *catalog, terrain_id);
    auto const second = place_asset(document, *catalog, terrain_id, {16, 0, 0});
    for (auto const& [property, value] :
         std::array{std::pair{"columns", "17"}, std::pair{"rows", "17"}, std::pair{"width_m", "16 m"}, std::pair{"depth_m", "16 m"}}) {
        static_cast<void>(apply_asset_edit(
            *catalog, {.operation = AssetOperation::SetTerrainParameter, .asset = terrain_id, .property = property, .value = value}));
    }
    auto const heightmap = directory / "Source.pfm";
    {
        auto const    bytes = pfm_samples();
        std::ofstream output(heightmap, std::ios::binary);
        output.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        require(static_cast<bool>(output), "The isolated source heightmap must be written.");
    }
    auto const source_path = heightmap.generic_u8string();
    static_cast<void>(apply_asset_edit(*catalog, {.operation = AssetOperation::ImportTerrainHeightmap,
                                                  .asset = terrain_id,
                                                  .value = std::string(source_path.begin(), source_path.end())}));
    auto const sky_id =
        apply_asset_edit(
            *catalog, {.operation = AssetOperation::Create, .kind = AssetKind::EnvironmentTexture, .property = "sky", .value = "Day sky"})
            .selected;
    for (auto const& [property, value] : std::array{std::pair{"width", "64"}, std::pair{"height", "32"}}) {
        static_cast<void>(apply_asset_edit(
            *catalog, {.operation = AssetOperation::SetSkyParameter, .asset = sky_id, .property = property, .value = value}));
    }
    set_scene_environment(document, *catalog, {.texture = sky_id});
    auto const authored_count = document.size();
    session.commit({.scene = level, .document = std::move(document), .database = std::move(catalog)});
    session.restore(HistoryDirection::Undo);
    require(session.find_scene(level)->document->size() == initial_entities && session.database()->records().size() == initial_assets,
            "Undo must restore the Level and newly created terrain, sky and default material dependencies in one transaction.");
    session.restore(HistoryDirection::Redo);
    require(session.find_scene(level)->document->size() == authored_count && session.database()->find(terrain_id) &&
                session.database()->find(sky_id),
            "Redo must restore procedural asset and placement identities.");

    auto const before = *session.database()->find(terrain_id)->get<StaticMeshAsset>();
    auto const old_mesh = before.primitives.front().mesh;
    auto const center = 8U * before.terrain->columns + 8U;
    catalog = std::make_shared<AssetDatabase>(*session.database());
    static_cast<void>(apply_asset_edit(*catalog, {.operation = AssetOperation::SculptTerrain,
                                                  .asset = terrain_id,
                                                  .terrain_brush = TerrainBrush{.radius_m = 4.0F, .strength_m = .5F}}));
    session.commit({.database = std::move(catalog)});
    auto const sculpted = *session.database()->find(terrain_id)->get<StaticMeshAsset>();
    require(sculpted.primitives.front().mesh != old_mesh && std::abs(sculpted.primitives.front().mesh->vertices[center].position.y -
                                                                     old_mesh->vertices[center].position.y - .5F) < 1e-6F,
            "A brush must publish a new immutable mesh while old views retain their previous heightfield.");
    auto const first_world = extract_render_world(*session.find_scene(level)->document, *session.database());
    auto const repeat_world = extract_render_world(*session.find_scene(level)->document, *session.database());
    require(first_world.sections.size() == 2U && first_world.sections[0].mesh == first_world.sections[1].mesh &&
                first_world.sections[0].mesh == sculpted.primitives.front().mesh && first_world.environment.encoded &&
                first_world.environment.encoded == repeat_world.environment.encoded,
            "Shared terrain placements and repeated sky publication must reuse one generated product per unchanged source.");
    session.restore(HistoryDirection::Undo);
    require(*session.database()->find(terrain_id)->get<StaticMeshAsset>()->terrain == *before.terrain,
            "Undo must restore both editable terrain samples and their generated mesh.");
    session.restore(HistoryDirection::Redo);

    document = *session.find_scene(level)->document;
    apply_property_edit(document, {.entity = document.active_sun, .property = "light.intensity", .value = "9"});
    session.commit({.scene = level, .document = std::move(document)});
    auto const bright_world = extract_render_world(*session.find_scene(level)->document, *session.database());
    require(bright_world.environment.encoded != first_world.environment.encoded &&
                *bright_world.environment.encoded != *first_world.environment.encoded,
            "Editing the active directional sun must regenerate the environment rather than retain a stale sky preview.");
    auto const radiance = platform::decode_radiance_hdr(*bright_world.environment.encoded);
    require(std::ranges::all_of(radiance.pixels, [](float value) { return std::isfinite(value) && value >= 0.0F; }),
            "Published sky radiance must remain valid for both raster and path transport.");
    session.save_all();
    require(std::filesystem::remove(heightmap), "The import source must be removed before the native reopen check.");
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(path));
    auto const  reopened_level = reopened.open_scene(reopened.project()->startup_scene());
    auto const& restored = *reopened.database()->find(terrain_id)->get<StaticMeshAsset>();
    auto const& restored_sky = *reopened.database()->find(sky_id)->get<EnvironmentTextureAsset>();
    require(
        restored.terrain == sculpted.terrain && same_vertices(*restored.primitives.front().mesh, *sculpted.primitives.front().mesh) &&
            restored.collision == SharedCollision::MeshTriangles && restored.slots.front().material == sculpted.slots.front().material,
        "Native terrain save/reopen must preserve the source, regenerated mesh, shared material and collision independently of the import file.");
    require(restored_sky.sky == session.database()->find(sky_id)->get<EnvironmentTextureAsset>()->sky && !restored_sky.encoded.empty(),
            "Native sky save/reopen must preserve its editable recipe and default preview product.");
    auto const world = extract_render_world(*reopened.find_scene(reopened_level)->document, *reopened.database());
    require(world.sections.size() == 2U && world.sections[0].id == entity && world.sections[1].id == second &&
                *world.environment.encoded == *bright_world.environment.encoded,
            "Reopened ECS publication must reproduce every terrain placement and the saved active-sun sky.");
    std::cout << "Procedural authoring fixture: " << directory.string() << '\n';
}
TEST(AssetsProceduralAuthoring, LinkedSkySelectionSurvivesNewSourceTexture) {
    AssetDatabase database;
    EntityWorld   source;
    auto const    sky = create_entity(source, database, EntityTemplate::Environment, {});
    auto const    asset = database.create("Sky", SceneAsset{.graph = scene::SceneDocument{source}});
    EntityWorld   placed;
    auto const    solid = place_scene_instance(placed, database, asset);
    auto const    disabled = place_scene_instance(placed, database, asset);
    auto const    sky_member = [](ResolvedSceneGraph const& projection, EntityId placement) {
        auto const found = std::ranges::find(projection.origins, placement, &SceneEntityOrigin::instance);
        require(found != projection.origins.end(), "A linked sky should have an inherited environment.");
        return found->entity;
    };
    auto const before = resolve_scene_instances(placed, database);
    auto       edited = before.graph;
    apply_property_edit(edited, {sky_member(before, solid), "environment.source", "solid_color"});
    apply_property_edit(edited, {sky_member(before, disabled), "environment.source", "none"});
    ASSERT_TRUE(store_scene_edits(placed, before, edited));
    auto const texture = create_sky_asset(database, "Shared sky");
    assign_entity_environment_texture(source, database, sky, texture);
    replace_scene_graph(database, asset, source);
    auto const inherited = place_scene_instance(placed, database, asset);
    auto const resolved = resolve_scene_instances(placed, database);
    EXPECT_EQ(resolved.graph.get<Environment>(sky_member(resolved, solid)).sky_source(), EnvironmentSource::SolidColor);
    EXPECT_EQ(resolved.graph.get<Environment>(sky_member(resolved, disabled)).sky_source(), EnvironmentSource::None);
    EXPECT_EQ(resolved.graph.get<Environment>(sky_member(resolved, inherited)).texture, texture);
}

} // namespace

TEST(AssetsProceduralAuthoring, HeightmapPrecision) { heightmap_precision(); }

TEST(AssetsProceduralAuthoring, CompositionSky) { composition_sky(); }

TEST(AssetsProceduralAuthoring, SkyRecipeCompatibility) {
    tajs::test::TestDirectory temp;
    sky_recipe_compatibility(temp.path());
}

TEST(AssetsProceduralAuthoring, HistoryAndReopen) {
    tajs::test::TestDirectory temp;
    history_and_reopen(temp.path());
}
