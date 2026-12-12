#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/renderer/geometry/mesh_lod.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <set>

namespace {
using namespace tajs;
using test::require;

std::shared_ptr<assets::MeshAsset const> grid() {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-8, -8, 0};
    mesh->max = {8, 8, .25F};
    mesh->texcoord_mask = 3;
    mesh->tangent_texcoord = 1;
    mesh->source_mesh_name = "Two UV grid";
    mesh->source_primitive_index = 7;
    constexpr unsigned n = 32;
    for (unsigned y = 0; y <= n; ++y) {
        for (unsigned x = 0; x <= n; ++x) {
            float const u = float(x) / n;
            float const v = float(y) / n;
            mesh->vertices.push_back({.position = {16 * u - 8, 16 * v - 8, u * (1 - u)},
                                      .normal = {0, 0, -1},
                                      .uv = {u, v},
                                      .tangent = {1, 0, 0, -1},
                                      .uv1 = {u * 2, v * 3},
                                      .color = {u, 1, v, 1}});
            if (x != n && y != n) {
                unsigned const i = y * (n + 1) + x;
                mesh->indices.insert(mesh->indices.end(), {i, i + n + 1, i + 1, i + 1, i + n + 1, i + n + 2});
            }
        }
    }
    return mesh;
}

TEST(RendererMeshLod, PreservesVertexAttributesAndProjectedBudget) {
    auto       source = grid();
    auto const levels = assets::build_static_mesh_lods(source).levels;
    require(levels.size() > 1 && levels.front().mesh == source, "Expected a reducible grid with the authored source at level zero.");
    using Bits = std::array<unsigned, 18>;
    std::set<Bits> vertices;
    for (auto const& vertex : source->vertices) {
        vertices.insert(std::bit_cast<Bits>(vertex));
    }
    for (std::size_t i = 1; i < levels.size(); ++i) {
        auto const& level = levels[i];
        auto const& mesh = *level.mesh;
        require(mesh.indices.size() < levels[i - 1].mesh->indices.size() && level.error_m >= levels[i - 1].error_m &&
                    std::isfinite(level.error_m),
                "Simplification must report ordered errors and reduce triangle counts.");
        require(mesh.texcoord_mask == 3 && mesh.tangent_texcoord == 1 && mesh.source_mesh_name == source->source_mesh_name &&
                    mesh.source_primitive_index == 7,
                "LOD lost source primitive metadata.");
        for (auto const& vertex : mesh.vertices) {
            require(vertices.contains(std::bit_cast<Bits>(vertex)), "LOD changed source tangent, colour or UV data.");
        }
    }
    auto world = test::world();
    auto row = test::section(1);
    row.mesh = source;
    row.bounds = test::bounds(row);
    world.sections.push_back(row);
    row.id = 2;
    world.sections.push_back(row);
    renderer::MeshLodCache cache;
    renderer::FrameOptions options;
    options.static_mesh_lod_error_pixels = 2;
    world.camera.far_distance_m = 1000;
    world.camera.position = {0, 0, -500};
    auto selection = cache.select(world, world.camera, 640, 480, options);
    require(selection.status.coarsened_sections == 2 && selection.status.maximum_error_pixels <= 2 &&
                selection.choices[0].mesh == selection.choices[1].mesh && selection.status.derived_bytes > 0,
            "Far instances should share a reduced level within the display pixel budget.");
    auto published = world;
    renderer::apply_mesh_lods(published, selection.choices);
    require(published.sections[1].static_mesh_lod > 0 && published.sections[1].id == 2 && world.sections[1].mesh == source,
            "Publication must preserve section identities and leave the authored snapshot alone.");
    require(cache.select(world, world.camera, 640, 480, options, selection.choices).choices == selection.choices,
            "Stable views must preserve mesh identities across frames.");
    world.camera.position = {0, 0, 0};
    require(cache.select(world, world.camera, 640, 480, options).status.coarsened_sections == 0,
            "A near-plane crossing must keep the original mesh.");
    options.output = renderer::Output::PathReference;
    options.mesh_cluster_culling = true;
    world.camera.position = {0, 0, -500};
    require(cache.select(world, world.camera, 640, 480, options).choices.empty(), "Reference must retain full authored geometry.");
}

TEST(RendererMeshLod, ClusterCoverage) {
    auto const source = grid();
    auto const clustered = assets::build_mesh_clusters(source);
    require(clustered.clusters.size() > 1 && clustered.mesh->indices.size() == source->indices.size(),
            "Indexed clusters must cover the original mesh.");
    unsigned end = 0;
    for (auto const& cluster : clustered.clusters) {
        require(cluster.first_index == end && cluster.vertex_count <= 64 && cluster.index_count <= 124 * 3 && cluster.index_count % 3 == 0,
                "Invalid cluster range.");
        end += cluster.index_count;
        for (unsigned i = cluster.first_index; i < end; ++i) {
            auto const& p = clustered.mesh->vertices.at(clustered.mesh->indices.at(i)).position;
            require(p.x >= cluster.min.x && p.x <= cluster.max.x && p.y >= cluster.min.y && p.y <= cluster.max.y && p.z >= cluster.min.z &&
                        p.z <= cluster.max.z,
                    "Cluster bounds do not contain all indexed positions.");
        }
    }
    require(end == source->indices.size(), "Cluster coverage has holes.");
}

TEST(RendererMeshLod, BoundedSharedDetailPages) {
    auto world = test::world();
    auto row = test::section(1);
    auto mesh = std::make_shared<assets::MeshAsset>(*grid());
    for (auto& vertex : mesh->vertices) {
        vertex.position.z = .125F * (1 + std::sin(vertex.position.x * 2) * std::cos(vertex.position.y * 2));
    }
    row.mesh = mesh;
    row.bounds = test::bounds(row);
    world.sections = {row, row};
    world.sections.back().id = 2;
    world.camera.position = {0, 0, -25};
    renderer::MeshLodCache cache;
    renderer::FrameOptions options;
    options.static_mesh_lod_error_pixels = .001F;
    options.mesh_page_budget_kib = 32;
    auto        selection = cache.select(world, world.camera, 640, 480, options);
    auto const& pages = selection.status.paging;
    require(pages.pages > 1 && pages.requested > 1 && pages.resident > 0 && pages.resident_bytes <= 32 * 1024 && pages.over_budget > 0 &&
                pages.requested == pages.resident + pages.over_budget && pages.loads == pages.resident,
            "A small budget must select fine pages while keeping fallback geometry for denied requests.");
    require(selection.status.coarsened_sections == 2 && selection.choices[0].mesh == selection.choices[1].mesh &&
                selection.choices[0].mesh->indices.size() < mesh->indices.size(),
            "Instances must share one selected representation and report coarse geometry.");
    auto stable = cache.select(world, world.camera, 640, 480, options, selection.choices);
    require(stable.choices == selection.choices && stable.status.paging.loads == 0,
            "Identical views must not reload or republish stable pages.");
    options.mesh_page_budget_kib = 1024;
    auto full = cache.select(world, world.camera, 640, 480, options, stable.choices);
    require(full.status.paging.over_budget == 0 && full.status.paging.resident > pages.resident &&
                full.choices.front().mesh->indices.size() > selection.choices.front().mesh->indices.size(),
            "Increasing the page budget must resolve visible requests.");
    world.camera.position = {0, 0, 25};
    auto hidden = cache.select(world, world.camera, 640, 480, options, full.choices);
    require(hidden.status.paging.resident == 0 && hidden.choices.front().mesh && !hidden.choices.front().mesh->indices.empty(),
            "Off-screen geometry must retain its coarse fallback for shadows and rays.");
    options.output = renderer::Output::PathReference;
    require(cache.select(world, world.camera, 640, 480, options).choices.empty(), "Reference bypasses the residency budget.");
}

TEST(RendererMeshLodGpu, IndexedClustersPreserveIdentity) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(129, 97);
    auto world = test::world();
    world.camera.position = {0, 0, -3};
    auto row = test::section(12);
    row.mesh = grid();
    row.material.double_sided = true;
    world.sections = {row};
    static_cast<void>(test::publish(viewer, world, false));
    renderer::FrameOptions options;
    options.output = renderer::Output::SurfaceId;
    options.gpu_frustum_culling = false;
    viewer.draw(world.camera, options);
    auto const baseline = viewer.capture_surface_ids().pixels;
    require(std::ranges::find(baseline, 12U) != baseline.end(), "Missing grid coverage in direct draw.");
    options.gpu_frustum_culling = true;
    options.mesh_cluster_culling = true;
    options.wave_culling = false;
    viewer.draw(world.camera, options);
    EXPECT_TRUE(viewer.frame_plan().effective.mesh_cluster_culling);
    EXPECT_FALSE(viewer.frame_plan().effective.wave_culling);
    require(viewer.capture_surface_ids().pixels == baseline, "Cluster culling lost visible pixels or changed source identity.");
    auto const counts = viewer.capture_culling_counts();
    require(counts.size() > 1 && std::ranges::find(counts, 0U) != counts.end() && std::ranges::find(counts, 1U) != counts.end(),
            "The GPU must actually reject some clusters while retaining visible clusters.");
    options.wave_culling = true;
    viewer.draw(world.camera, options);
    EXPECT_TRUE(viewer.frame_plan().effective.mesh_cluster_culling);
    EXPECT_EQ(viewer.frame_plan().effective.wave_culling, device.capabilities().wave_operations);
    EXPECT_EQ(viewer.capture_culling_counts(), counts);
    EXPECT_EQ(viewer.capture_surface_ids().pixels, baseline);
    options.visibility_buffer = true;
    viewer.draw(world.camera, options);
    ASSERT_TRUE(viewer.frame_plan().effective.mesh_cluster_culling && viewer.frame_plan().effective.visibility_buffer);
    EXPECT_EQ(viewer.capture_culling_counts(), counts);
    EXPECT_EQ(viewer.capture_surface_ids().pixels, baseline);
    options.visibility_buffer = false;
    options.mesh_page_budget_kib = 1;
    viewer.draw(world.camera, options);
    require(viewer.mesh_lods().paging.pages > 0 && viewer.mesh_lods().paging.resident == 0 &&
                viewer.capture_surface_ids().pixels == baseline,
            "Mixed-resolution page boundaries must leave no visible holes.");
    device.wait_idle();
}
} // namespace
