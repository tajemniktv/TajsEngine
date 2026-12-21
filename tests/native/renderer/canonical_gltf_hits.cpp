#include "tests/support/canonical_gltf.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/native_import.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/animation.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <span>
#include <string_view>

namespace {
using namespace tajs;
using namespace tajs::renderer;

constexpr int   width = 225, height = 97;
constexpr float camera_z = -4.F, near_z = .5F, far_z = 8.F;

struct Probe {
    std::string_view name;
    int              x32, y32;
    unsigned         triangle;
    float            z;
    bool             covered;

    std::size_t pixel() const { return static_cast<std::size_t>((height / 2 - y32) * width + width / 2 + x32); }
};

// The native posed corners are A=(-.5,-1,-.5), B=(2.75,-1,0),
// C=(2,1,.5), D=(-1.25,1,0). Each probe is a pixel center 1/32 m apart.
// The interior barycentric weights on ABC or ACD below are specified in eighths.
constexpr std::array posed{
    Probe{"ABC (1,5,2), alpha .84375", 69, -16, 0, .0625F, true},
    Probe{"ACD (1,6,1), alpha .59375", 41, 24, 1, .3125F, true},
    Probe{"ABC (6,1,1), alpha .40625", 7, -24, 0, -.3125F, false},
    Probe{"ACD (5,1,2), alpha .25", -12, -8, 1, -.25F, false},
};
constexpr std::array rest{
    Probe{"ABC in the bind pose", 16, -16, 0, 0.F, true},
    Probe{"Beyond the bind pose", 69, -16, 0, 0.F, false},
};

scene::Camera probe_camera() {
    return {.position = {0, 0, camera_z},
            .near_distance_m = near_z,
            .far_distance_m = far_z,
            .projection_kind = scene::CameraProjection::Orthographic,
            .orthographic_width_m = width / 32.F,
            .orthographic_height_m = height / 32.F};
}

assets::AssetId import_chart(std::filesystem::path const& source, std::filesystem::path const& project_file) {
    test::write_canonical_gltf(source);
    scene::create_native_project(project_file, "Canonical geometry hits");
    scene::NativeProject project(project_file);
    auto                 db = project.asset_store().load_catalog();
    auto const           baseline = db;
    auto                 revisions = scene::project_asset_revisions(project);
    auto const           imported = assets::apply_native_import(db, assets::read_native_import(source, assets::AssetKind::Scene),
                                                                {.project_root = project_file.parent_path()});
    test::require(static_cast<bool>(imported.asset), "The fixture import must publish a Scene.");
    scene::write_project_changes(project, baseline, db, revisions);
    return imported.asset;
}

void check_draw(Renderer& view, scene::Camera const& camera, FrameOptions const& frame, test::PrimaryCase provider) {
    view.draw(camera, frame);
    auto const& plan = view.frame_plan();
    ASSERT_TRUE(plan.available());
    ASSERT_TRUE(provider.matches(plan));
    EXPECT_EQ(plan.executes(Stage::DepthPrepass), !frame.software_primary());
}

void check_hits(Renderer& view, scene::RenderWorldSnapshot const& world, scene::EntityId chart, assets::CanonicalMesh const& mesh,
                std::span<Probe const> probes, test::PrimaryCase provider, bool check_chart, bool open_mask = false) {
    auto frame = geometry_fixture_options(Output::TriangleIdentity);
    frame.gpu_frustum_culling = false;
    frame.static_mesh_lod_error_pixels = 0.F;
    provider.apply(frame);
    view.set_capture_world(world, {&frame, 1});
    ASSERT_NO_FATAL_FAILURE(check_draw(view, world.camera, frame, provider));
    auto const ids = view.capture_surface_ids();
    auto const raster_hits = frame.software_primary() ? std::vector<Renderer::SourceHit>{} : view.capture_source_hits();
    auto const triangles = view.capture_linear(Output::TriangleIdentity);
    auto const depth = view.capture_linear(Output::Depth);
    for (auto const& probe : probes) {
        SCOPED_TRACE(probe.name);
        auto const pixel = probe.pixel();
        bool const covered = open_mask || probe.covered;
        EXPECT_EQ(ids.pixels.at(pixel), covered ? chart : 0);
        if (!frame.software_primary()) {
            auto const& hit = raster_hits.at(pixel);
            EXPECT_EQ(hit.entity, covered ? chart : 0);
            EXPECT_EQ(hit.triangle, covered ? probe.triangle : ~0U);
        }
        EXPECT_NEAR(depth.pixels.at(4 * pixel), covered ? (probe.z - camera_z - near_z) / (far_z - near_z) : 1.F, .00002F);
        EXPECT_EQ(triangles.pixels.at(4 * pixel), covered ? 1.F : 0.F);
        if (covered) {
            auto const triangle = triangles.pixels.at(4 * pixel + 1);
            ASSERT_EQ(triangle, static_cast<float>(probe.triangle));
            EXPECT_EQ(triangles.pixels.at(4 * pixel + 2), 0.F);
            auto const face = assets::canonical_triangle(mesh, 0, static_cast<unsigned>(triangle));
            EXPECT_EQ(face.face, probe.triangle);
            EXPECT_EQ(face.corners, (std::array{probe.triangle * 3U, probe.triangle * 3U + 2U, probe.triangle * 3U + 1U}));
        }
    }
    if (!check_chart) {
        return;
    }

    frame.output = Output::Tangent;
    ASSERT_NO_FATAL_FAILURE(check_draw(view, world.camera, frame, provider));
    auto const tangents = view.capture_linear(Output::Tangent);
    // Native normals point toward -Z. ABC has tangent +X and bitangent +Y,
    // while ACD has tangent +Y and bitangent +X.
    EXPECT_NEAR(tangents.pixels.at(4 * posed[0].pixel() + 3), -1.F, .002F);
    EXPECT_NEAR(tangents.pixels.at(4 * posed[1].pixel() + 3), 1.F, .002F);
}
} // namespace

TEST(RendererCanonicalGltfGpu, PosedChartCoverageAndSourceHits) {
    test::TestDirectory temp;
    graphics::Device    device(test::validation());
    Renderer            view(device, test::shader_assets());
    view.resize(width, height);
    for (auto path : {"chart.gltf", "chart.glb"}) {
        SCOPED_TRACE(path);
        auto const root = temp.path() / path;
        auto const source = root / "Source" / path;
        auto const project_file = root / "Project/Geometry.tproject";
        auto const scene_id = import_chart(source, project_file);
        std::filesystem::rename(source.parent_path(), root / "Source offline");
        ASSERT_FALSE(std::filesystem::exists(source));
        scene::NativeProject reopened(project_file);
        auto const           database = reopened.asset_store().load_catalog();
        auto const*          scene_record = database.find(scene_id);
        ASSERT_NE(scene_record, nullptr);
        auto const* scene_asset = scene_record->get<assets::SceneAsset>();
        ASSERT_NE(scene_asset, nullptr);
        auto const& graph = scene_asset->graph;
        auto const  chart = std::ranges::find_if(
            graph.entities(), [&](scene::EntityId entity) { return graph.get<scene::NameComponent>(entity).value == "Chart"; });
        ASSERT_NE(chart, graph.entities().end());
        auto const* mesh_record = database.find(graph.get<scene::StaticMeshComponent>(*chart).mesh);
        ASSERT_NE(mesh_record, nullptr);
        auto const* mesh = mesh_record->get<assets::StaticMeshAsset>();
        ASSERT_NE(mesh, nullptr);
        ASSERT_TRUE(mesh->canonical);

        scene::AnimationSystem animation;
        auto                   bind_world = scene::extract_render_world(graph, database, &animation);
        auto const             players = animation.playback();
        ASSERT_EQ(players.size(), 1U);
        animation.seek(players.front().entity, 1.F);
        auto posed_world = scene::extract_render_world(graph, database, &animation);
        bind_world.camera = posed_world.camera = probe_camera();
        ASSERT_EQ(posed_world.sections.size(), 1U);
        ASSERT_EQ(posed_world.sections.front().id, *chart);
        ASSERT_TRUE(posed_world.sections.front().mesh->deformation_active);
        ASSERT_EQ(posed_world.sections.front().material.alpha_cutoff, .5F);

        // Removing the cutoff proves the misses sample behind the mask and
        // inside the exact posed triangles, rather than outside their outline.
        auto opened = posed_world;
        opened.sections.front().material.alpha_cutoff = 0.F;
        for (auto provider : test::primary_cases) {
            SCOPED_TRACE(provider.label);
            ASSERT_NO_FATAL_FAILURE(check_hits(view, bind_world, *chart, *mesh->canonical, rest, provider, false));
            ASSERT_NO_FATAL_FAILURE(check_hits(view, posed_world, *chart, *mesh->canonical, posed, provider, true));
            ASSERT_NO_FATAL_FAILURE(check_hits(view, opened, *chart, *mesh->canonical, posed, provider, false, true));
        }
    }
}
