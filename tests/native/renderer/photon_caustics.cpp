#include "tests/support/environment.h"
#include "engine/renderer/transport/photon_caustics.h"
#include "engine/scene/world_cells.h"

namespace {
using namespace tajs;
using namespace DirectX;

constexpr renderer::CausticSettings settings{.width = 9, .height = 9, .photons_per_axis = 128, .radius_m = .25F};

scene::EvaluatedStaticMeshSection quad(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c, XMFLOAT3 d, bool mirror = false) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {{.position = a}, {.position = b}, {.position = c}, {.position = d}};
    mesh->indices = {0, 1, 2, 0, 2, 3};
    scene::EvaluatedStaticMeshSection row;
    row.mesh = mesh;
    XMStoreFloat4x4(&row.transform, XMMatrixIdentity());
    row.material.base_color = {1, 1, 1};
    if (mirror) {
        row.material.roughness = 0;
        row.material.metallic = 1;
    }
    return row;
}

scene::RenderWorldSnapshot lit_world() {
    scene::RenderWorldSnapshot world;
    scene::EvaluatedLight      light;
    light.kind = scene::LightKind::Directional;
    light.properties.direction = {0, 0, -1};
    light.properties.intensity = XM_PI;
    light.entity = 8;
    world.lights.push_back(light);
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 3.6F;
    world.camera.orthographic_height_m = 3.6F;
    return world;
}

scene::RenderWorldSnapshot mirror_world() {
    auto world = lit_world();
    world.camera.position = {1.5F, 0, 0};
    world.camera.yaw = XM_PIDIV2;
    world.sections.push_back(quad({2, -2, -2}, {2, -2, 2}, {2, 2, 2}, {2, 2, -2}));
    world.sections.push_back(quad({-1, -1, -1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, -1}, true));
    return world;
}

TEST(RendererPhotonCaustics, InactiveLayerAllowsCaptureButAnEvictedRegionDoesNot) {
    using namespace scene;
    assets::AssetDatabase database;
    SceneDocument         level;
    auto const            sun = create_entity(level, database, EntityTemplate::DirectionalLight, {});
    auto const            west = create_entity(level, database, EntityTemplate::Terrain, {});
    add_terrain_region(level, database, west, 1, 0);
    auto const box = create_entity(level, database, EntityTemplate::Box, {});
    edit_entity_component(level, box, ComponentOperation::Attach, "data-layer");
    ASSERT_TRUE(set_layer_active(level, box, false));
    auto world = extract_render_world(level, database);
    ASSERT_EQ(world.resident_cell_count, 2U);
    constexpr renderer::CausticSettings tiny{.width = 2, .height = 2, .photons_per_axis = 2};
    auto const                          inactive = renderer::capture_photon_caustics(world, tiny);
    EXPECT_EQ(inactive.light, sun);
    remove_entity(level, box);
    auto const absent = renderer::capture_photon_caustics(extract_render_world(level, database), tiny);
    EXPECT_EQ(inactive.receiver_sections + inactive.unsupported_sections + inactive.specular_sections, world.sections.size());
    EXPECT_EQ(inactive.receiver_sections, absent.receiver_sections);
    ASSERT_TRUE(stream_render_cells(world, {}, world.resident_cell_bytes / 2));
    ASSERT_EQ(world.resident_cell_count, 1U);
    EXPECT_THROW(static_cast<void>(renderer::capture_photon_caustics(world, tiny)), std::invalid_argument);
}

TEST(RendererPhotonCaustics, MirrorConservesProjectedFluxAndDoesNotLeakAcrossTheReceiver) {
    auto world = mirror_world();
    world.sections[1].material.base_color = {1, .5F, .25F};
    world.sections[0].material.base_color = {.5F, .5F, 1};
    auto const result = renderer::capture_photon_caustics(world, settings);
    EXPECT_EQ(result.light, 8U);
    EXPECT_EQ(result.launched, 128U * 128U);
    EXPECT_EQ(result.deposited, result.launched);
    EXPECT_EQ(result.unsupported_sections, 0U);
    EXPECT_NEAR(result.launched_flux[0], 4 * XM_PI, .0001);
    EXPECT_NEAR(result.deposited_flux[0], 4 * XM_PI, .0001);
    EXPECT_NEAR(result.deposited_flux[1], 2 * XM_PI, .0001);
    EXPECT_NEAR(result.deposited_flux[2], XM_PI, .0001);
    // The 45-degree mirror maps (x,y) to (z,y) with unit Jacobian.
    constexpr std::size_t center = 4U * (4U * 9U + 4U);
    EXPECT_NEAR(result.image.pixels.at(center), .5F, .025F);
    EXPECT_NEAR(result.image.pixels.at(center + 1), .25F, .0125F);
    EXPECT_NEAR(result.image.pixels.at(center + 2), .25F, .0125F);
    EXPECT_EQ(result.image.pixels.at(4U * (4U * 9U)), 0.F);
    world.camera.position.x = 2.5F;
    world.camera.yaw = -XM_PIDIV2;
    auto const reverse = renderer::capture_photon_caustics(world, settings);
    EXPECT_EQ(reverse.image.pixels.at(center), 0.F);
}

TEST(RendererPhotonCaustics, TwoFacetsConcentrateTheSameFluxIntoANarrowerStrip) {
    auto world = mirror_world();
    // Slopes .5 and 2 give reflected dz/dx of -.75 and +.75.
    // Both unit-width incident strips cover z in [-.625, .625] at x = 2.
    world.sections[1] = quad({-1, -1, 1.625F}, {0, -1, 2.125F}, {0, 1, 2.125F}, {-1, 1, 1.625F}, true);
    world.sections.push_back(quad({0, -1, -2.125F}, {1, -1, -.125F}, {1, 1, -.125F}, {0, 1, -2.125F}, true));
    for (unsigned const seed : {1U, 17U, 83U, 241U}) {
        auto sample = settings;
        sample.seed = seed;
        auto const result = renderer::capture_photon_caustics(world, sample);
        EXPECT_EQ(result.deposited, result.launched);
        EXPECT_NEAR(result.deposited_flux[0], 4 * XM_PI, .0001);
        EXPECT_NEAR(result.image.pixels.at(4U * (4U * 9U + 4U)), 2.F / 1.25F, .08F);
    }
}

TEST(RendererPhotonCaustics, ClosedGlassSlabAgreesWithNormalIncidenceFresnel) {
    auto world = lit_world();
    auto box = std::make_shared<assets::MeshAsset>();
    box->vertices = {{{-1, -1, 0}}, {{1, -1, 0}}, {{1, 1, 0}}, {{-1, 1, 0}}, {{-1, -1, 1}}, {{1, -1, 1}}, {{1, 1, 1}}, {{-1, 1, 1}}};
    box->indices = {0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
    scene::EvaluatedStaticMeshSection glass;
    glass.mesh = box;
    XMStoreFloat4x4(&glass.transform, XMMatrixIdentity());
    glass.material.base_color = {1, 1, 1};
    glass.material.roughness = 0;
    glass.material.thickness_m = 1;
    glass.material.transmission = 1;
    glass.material.index_of_refraction = 1.5F;
    world.sections.push_back(glass);
    world.sections.push_back(quad({-2, -2, 2}, {-2, 2, 2}, {2, 2, 2}, {2, -2, 2}));
    world.camera.position = {0, 0, 1.5F};
    auto const result = renderer::capture_photon_caustics(world, settings);
    ASSERT_GT(result.launched, 0U);
    // Exact flux, including all internal reflections: (1 - R)^2 / (1 - R^2).
    constexpr double reflectance = .04;
    constexpr double transmittance = (1 - reflectance) / (1 + reflectance);
    EXPECT_NEAR(result.deposited_flux[0] / result.launched_flux[0], transmittance, .01);
    EXPECT_NEAR(result.image.pixels.at(4U * (4U * 9U + 4U)), transmittance, .05);
    EXPECT_EQ(result.image.pixels, renderer::capture_photon_caustics(world, settings).image.pixels);
    auto short_path = settings;
    short_path.max_specular_events = 1;
    auto const bounded = renderer::capture_photon_caustics(world, short_path);
    EXPECT_EQ(bounded.deposited, 0U);
    EXPECT_GT(bounded.truncated, 0U);
}

TEST(RendererPhotonCaustics, BlocksUnknownSurfacesAndExcludesDirectLight) {
    auto world = mirror_world();
    auto blocker = quad({-2, -2, -2}, {2, -2, -2}, {2, 2, -2}, {-2, 2, -2});
    blocker.material.alpha_blend = true;
    world.sections.push_back(blocker);
    auto const blocked = renderer::capture_photon_caustics(world, settings);
    EXPECT_EQ(blocked.unsupported_sections, 1U);
    EXPECT_EQ(blocked.unsupported_paths, blocked.launched);
    EXPECT_EQ(blocked.deposited, 0U);
    world.sections.back().material.alpha_blend = false;
    auto const direct = renderer::capture_photon_caustics(world, settings);
    EXPECT_EQ(direct.unsupported_paths, 0U);
    EXPECT_GT(direct.launched, 0U);
    EXPECT_EQ(direct.deposited, 0U);
    world.sections.erase(world.sections.begin() + 1);
    EXPECT_EQ(renderer::capture_photon_caustics(world, settings).launched, 0U);
    EXPECT_THROW(renderer::capture_photon_caustics(world, {.photons_per_axis = 513}), std::invalid_argument);
    world.lights.clear();
    EXPECT_THROW(renderer::capture_photon_caustics(world, settings), std::invalid_argument);
}
} // namespace
